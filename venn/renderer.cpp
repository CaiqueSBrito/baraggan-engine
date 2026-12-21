#include "renderer.hpp"
#include "pipeline.hpp"
#include <cmath>
#include <cstring>
#include <imgui.h>
#include <backends/imgui_impl_vulkan.h>
#include <array>
#include <cstdio>

namespace venn {
namespace {
using glm::vec3;
#include "../scene/daylight.glsl"
constexpr vk::ImageSubresourceRange colorRange{Aspect::eColor, 0, 1, 0, 1};
constexpr auto render = Stage::eColorAttachmentOutput;
constexpr auto write = Access::eColorAttachmentWrite;
constexpr auto sampled = Layout::eShaderReadOnlyOptimal;
constexpr uint32_t stamps = 5;

void readable(vk::CommandBuffer cmd, const Image& image, vk::PipelineStageFlags2 readers = Stage::eFragmentShader) {
    const bool depth = image.range.aspectMask == Aspect::eDepth;
    transition(cmd, image.handle, image.range,
               depth ? Layout::eDepthStencilAttachmentOptimal : Layout::eColorAttachmentOptimal,
               sampled, depth ? depthStages : render, depth ? Access::eDepthStencilAttachmentWrite : write,
               readers, Access::eShaderSampledRead);
}

vk::RenderingAttachmentInfo colorTarget(vk::CommandBuffer cmd, const Image& image, bool clear = false) {
    transition(cmd, image.handle, image.range, Layout::eUndefined, Layout::eColorAttachmentOptimal,
               Stage::eFragmentShader, Access::eShaderSampledRead, render, write);
    return {.imageView = *image.view, .imageLayout = Layout::eColorAttachmentOptimal,
            .loadOp = clear ? vk::AttachmentLoadOp::eClear : vk::AttachmentLoadOp::eDontCare,
            .storeOp = vk::AttachmentStoreOp::eStore};
}

struct Frame {
    vk::CommandBuffer cmd;
    vk::UniqueSemaphore acquired;
    vk::UniqueFence submitted;
    vk::UniqueQueryPool timestamps;
    Buffer uniforms;
    vk::DescriptorSet set;
    Image beam, depth, radiance, surfaces, pigments, lit, history;
    bool used = false, beamReady = false;
    glm::mat4 cachedBeam{0.f};
    double beamTime = -1;

    void resize(const GPU& gpu, vk::Extent2D extent) {
        constexpr auto usage = Usage::eColorAttachment | Usage::eSampled;
        depth.create(gpu, extent, depthFormat, Usage::eDepthStencilAttachment | Usage::eSampled);
        radiance.create(gpu, extent, hdrFormat, usage);
        surfaces.create(gpu, extent, materialFormat, usage);
        pigments.create(gpu, extent, materialFormat, usage);
        lit.create(gpu, extent, hdrFormat, usage);
        history.create(gpu, extent, historyFormat, usage);
    }

    void describe(const GPU& gpu, const Scene& scene, const Image& previous) const {
        const vk::DescriptorImageInfo images[] = {
            {*scene.surfaceSampler, *scene.albedo.view, sampled},
            {*scene.surfaceSampler, *scene.normals.view, sampled},
            {*scene.depthSampler, *scene.shadow.view, sampled},
            {*scene.depthSampler, *scene.lampShadow.view, sampled},
            {*scene.depthSampler, *beam.view, sampled},
            {*scene.linearSampler, *radiance.view, sampled},
            {*scene.pointSampler, *surfaces.view, sampled},
            {*scene.pointSampler, *pigments.view, sampled},
            {*scene.pointSampler, *depth.view, sampled},
            {*scene.pointSampler, *lit.view, sampled},
            {*scene.linearSampler, *previous.view, sampled},
            {*scene.probeSampler, *scene.probe.view, sampled},
            {*scene.pointSampler, *scene.shadow.view, sampled},
            {*scene.pointSampler, *scene.lampShadow.view, sampled},
            {*scene.pointSampler, *beam.view, sampled}};
        static_assert(std::size(images) == textureCount);
        vk::DescriptorBufferInfo buffer{uniforms.handle, 0, sizeof(Uniforms)};
        vk::DescriptorBufferInfo exposure{scene.exposure.handle, 0, sizeof(float)};
        vk::DescriptorImageInfo irradiance{*scene.linearSampler, *scene.irradiance.view, sampled};
        vk::DescriptorImageInfo valley{*scene.surfaceSampler, *scene.valley.view, sampled};
        vk::DescriptorImageInfo smallColor{*scene.surfaceSampler, *scene.smallColor.view, sampled};
        vk::DescriptorImageInfo smallNormal{*scene.surfaceSampler, *scene.smallNormal.view, sampled};
        vk::WriteDescriptorSet writes[] = {
            {.dstSet = set, .descriptorCount = textureCount,
             .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = images},
            {.dstSet = set, .dstBinding = textureCount, .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eUniformBuffer, .pBufferInfo = &buffer},
            {.dstSet = set, .dstBinding = textureCount+1, .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eStorageBuffer, .pBufferInfo = &exposure},
            {.dstSet = set, .dstBinding = textureCount+2, .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = &irradiance},
            {.dstSet = set, .dstBinding = textureCount+3, .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = &valley},
            {.dstSet = set, .dstBinding = textureCount+4, .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = &smallColor},
            {.dstSet = set, .dstBinding = textureCount+5, .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = &smallNormal}};
        gpu.device->updateDescriptorSets(writes, {});
    }
};
struct Target {
    vk::Image image;
    vk::UniqueImageView view;
    // O semáforo de apresentação só retorna ao adquirir a mesma imagem.
    vk::UniqueSemaphore rendered;
};
}

struct Renderer::State {
    SDL_Window* window;
    GPU gpu;
    Scene scene;
    EditMesh* edit;
    std::array<Frame, 2> frames;
    vk::UniqueSwapchainKHR chain;
    std::vector<Target> targets;
    vk::SurfaceFormatKHR format;
    vk::PresentModeKHR mode = vk::PresentModeKHR::eFifo, unlocked = vk::PresentModeKHR::eFifo;
    vk::Extent2D extent{}, windowSize{};
    uint32_t serial = 0;
    bool readback, rebuild = true, gui = false;
    bool historyReady = false;
    uint64_t lastFrame = 0;
    View previous{};
    double probeTime = -1;

    State(SDL_Window* win, bool validation, bool capture, EditMesh* editor)
        : window(win), gpu(win, validation), edit(editor), readback(capture) {
        auto formats = gpu.physical.getSurfaceFormatsKHR(*gpu.surface);
        auto found = std::ranges::find_if(formats, [](auto f) {
            return (f.format == Format::eB8G8R8A8Unorm || f.format == Format::eR8G8B8A8Unorm) &&
                   f.colorSpace == vk::ColorSpaceKHR::eSrgbNonlinear;
        });
        if (found == formats.end()) throw std::runtime_error("Superfície sem formato RGBA/BGRA UNORM");
        format = *found;
        const auto modes = gpu.physical.getSurfacePresentModesKHR(*gpu.surface);
        for (auto m : {vk::PresentModeKHR::eImmediate, vk::PresentModeKHR::eMailbox}) {
            if (std::ranges::find(modes, m) != modes.end()) { mode = unlocked = m; break; }
        }
        scene.load(gpu, format.format, edit);
        for (auto& f : frames) {
            f.cmd = gpu.allocate();
            f.acquired = gpu.device->createSemaphoreUnique({});
            f.submitted = gpu.device->createFenceUnique({});
            f.timestamps = gpu.device->createQueryPoolUnique({.queryType = vk::QueryType::eTimestamp, .queryCount = stamps});
            f.uniforms.create(gpu, sizeof(Uniforms), vk::BufferUsageFlagBits::eUniformBuffer,
                VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);
            f.set = gpu.device->allocateDescriptorSets({.descriptorPool = *scene.descriptors,
                .descriptorSetCount = 1, .pSetLayouts = &*scene.sets}).front();
            f.beam.create(gpu, beamSize, depthFormat, Usage::eDepthStencilAttachment | Usage::eSampled);
        }
        resize(pixelSize());
    }
    ~State() {
        vkDeviceWaitIdle(*gpu.device);
        if (gui) ImGui_ImplVulkan_Shutdown();
    }
    vk::Extent2D pixelSize() const;
    bool resize(vk::Extent2D size);
    Uniforms camera(const View& view, float dt) const;
    void uploadEdits(vk::CommandBuffer cmd);
    void encode(Frame& frame, const Target& target, const View& view, bool panel, Buffer* capture);
};

vk::Extent2D Renderer::State::pixelSize() const {
    int w, h;
    if (!SDL_GetWindowSizeInPixels(window, &w, &h)) throw std::runtime_error(SDL_GetError());
    return {uint32_t(w), uint32_t(h)};
}

bool Renderer::State::resize(vk::Extent2D size) {
    auto caps = gpu.physical.getSurfaceCapabilitiesKHR(*gpu.surface);
    if (!size.width || !size.height || !caps.currentExtent.width || !caps.currentExtent.height) return false;
    const auto oldExtent = extent;
    const auto oldCount = targets.size();
    windowSize = size;
    extent = caps.currentExtent;
    if (extent.width == UINT32_MAX) {
        extent.width = std::clamp(size.width, caps.minImageExtent.width, caps.maxImageExtent.width);
        extent.height = std::clamp(size.height, caps.minImageExtent.height, caps.maxImageExtent.height);
    }
    gpu.device->waitIdle();
    // Reter duas imagens em voo mesmo quando o compositor segura a atual e a próxima.
    auto count = std::max(caps.minImageCount, mode == vk::PresentModeKHR::eFifo ? 3u : 5u);
    if (caps.maxImageCount) count = std::min(count, caps.maxImageCount);
    vk::ImageUsageFlags usage = Usage::eColorAttachment;
    if (readback) usage |= Usage::eTransferSrc;
    if ((caps.supportedUsageFlags & usage) != usage) throw std::runtime_error("Superfície sem suporte à captura");
    auto next = gpu.device->createSwapchainKHRUnique({.surface = *gpu.surface, .minImageCount = count,
        .imageFormat = format.format, .imageColorSpace = format.colorSpace, .imageExtent = extent,
        .imageArrayLayers = 1, .imageUsage = usage, .preTransform = caps.currentTransform,
        .compositeAlpha = vk::CompositeAlphaFlagBitsKHR::eOpaque, .presentMode = mode,
        .clipped = true, .oldSwapchain = chain.get()});
    targets.clear();
    chain = std::move(next);
    for (const auto image : gpu.device->getSwapchainImagesKHR(*chain)) {
        auto view = gpu.device->createImageViewUnique({.image = image, .viewType = vk::ImageViewType::e2D,
                                                      .format = format.format, .subresourceRange = colorRange});
        targets.push_back({image, std::move(view), gpu.device->createSemaphoreUnique({})});
    }
    rebuild = false;
    std::printf("Vulkan | %ux%u | %s\n", extent.width, extent.height, vk::to_string(mode).c_str());
    // Mudar só a apresentação preserva os alvos da cena e o histórico do TAA.
    if (extent != oldExtent) {
        for (auto& frame : frames) frame.resize(gpu, extent);
        frames[0].describe(gpu, scene, frames[1].history);
        frames[1].describe(gpu, scene, frames[0].history);
        historyReady = false;
    }
    if (gui && targets.size() == oldCount) return true;
    if (gui) {
        ImGui_ImplVulkan_Shutdown();
        gui = false;
    }
    ImGui_ImplVulkan_InitInfo init{};
    init.ApiVersion = VK_API_VERSION_1_3;
    init.Instance = *gpu.instance;
    init.PhysicalDevice = gpu.physical;
    init.Device = *gpu.device;
    init.QueueFamily = gpu.family;
    init.Queue = gpu.queue;
    init.MinImageCount = count;
    init.ImageCount = uint32_t(targets.size());
    init.DescriptorPoolSize = IMGUI_IMPL_VULKAN_MINIMUM_IMAGE_SAMPLER_POOL_SIZE;
    init.UseDynamicRendering = true;
    VkFormat color = VkFormat(format.format);
    init.PipelineRenderingCreateInfo = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                                        .colorAttachmentCount = 1, .pColorAttachmentFormats = &color};
    init.CheckVkResultFn = check;
    gui = ImGui_ImplVulkan_Init(&init);
    if (!gui) throw std::runtime_error("Falha ao iniciar ImGui/Vulkan");
    return true;
}

Uniforms Renderer::State::camera(const View& view, float dt) const {
    constexpr glm::vec3 up(0,1,0);
    // Halton (2,3) centrado no pixel.
    constexpr glm::vec2 jitter[] = {
        {0,-1.f/6}, {-.25f,1.f/6}, {.25f,-7.f/18}, {-.375f,-1.f/18},
        {.125f,5.f/18}, {-.125f,-5.f/18}, {.375f,1.f/18}, {-.4375f,7.f/18}};
    uint32_t phase = view.temporal ? serial % std::size(jitter) : 0;
    auto projection = glm::perspective(glm::radians(scene.header.fov), float(extent.width)/extent.height, .025f, 80.f);
    projection[0][0] *= view.zoom;
    projection[1][1] *= view.zoom;
    projection[1][1] *= -1;
    if (view.temporal) {
        projection[2][0] += 2.f * jitter[phase].x / extent.width;
        projection[2][1] += 2.f * jitter[phase].y / extent.height;
    }
    auto vp = projection * glm::lookAt(view.eye, view.eye + view.forward, up);
    bool reuse = historyReady && view.temporal && previous.temporal && view.lamp == previous.lamp &&
        view.flashlight == previous.flashlight && view.shadows == previous.shadows &&
        view.bulbOffset == previous.bulbOffset && view.indirect == previous.indirect && view.ao == previous.ao &&
        view.reflections == previous.reflections && view.atmosphere == previous.atmosphere &&
        view.zoom == previous.zoom && view.motion == previous.motion &&
        glm::distance(view.eye, previous.eye) < .45f && glm::dot(view.forward,previous.forward) > .95f;
    // O histórico acumula no centro do pixel. Usar a mesma fase nas duas
    // projeções remove o deslocamento subpixel do movimento da câmera.
    bool still = reuse && view.eye == previous.eye && view.forward == previous.forward;
    auto previousVP = reuse && !still
        ? projection * glm::lookAt(previous.eye, previous.eye + previous.forward, up) : glm::mat4(1.f);
    // Manter a mão dentro do raio de colisão, mesmo encostado à parede.
    auto right = glm::normalize(glm::cross(view.forward,up));
    glm::vec3 beam = view.eye + .16f * right - .18f * up;
    glm::mat4 flashVP(1.f);
    if (view.flashlight) {
        flashVP = glm::perspective(glm::radians(61.f), 1.f, .04f, 15.f) *
                  glm::lookAt(beam, view.eye + (3.f/view.zoom) * view.forward, up);
    }
    float t = float(view.time);
    float wind = (.16f + .84f*view.rain) * (.55f*std::sin(1.61f*t) +
        .29f*std::sin(2.73f*t + .7f) + .16f*std::sin(.59f*t - .42f));
    const auto* zone = scene.room.zone(view.eye);
    glm::vec3 center = view.eye, half(0);
    if (zone) {
        auto middle = (zone->low+zone->high)*.5f, size = (zone->high-zone->low)*.5f;
        center = {middle.x,zone->floor+1.42f,middle.y};
        half = {size.x,1.42f,size.y};
    }
    return {vp, glm::inverse(vp), previousVP, scene.sunVP, flashVP,
        {view.eye, view.exposure}, {scene.header.lamp + view.bulbOffset * up, float(view.lamp)},
        {scene.sunDirection, float(view.shadows)}, {beam, float(view.flashlight)},
        {view.indirect, view.ao, view.reflections, view.atmosphere},
        {extent.width, extent.height, phase, still ? 2.f : float(reuse)},
        {-projection[2][2], projection[3][2], -scene.lampProjection[2][2], scene.lampProjection[3][2]},
        {t, projection[0][0], -projection[1][1], wind},
        {dt, view.autoExposure, !historyReady || !previous.autoExposure, view.temporal}, {center, 0.f},
        {view.daylight, view.lightning},
        {view.rain, view.wetness, float(view.time != previous.time), std::abs(view.lightning - previous.lightning)},
        view.motion, scene.sunScale, {half,0.f}, {scene.header.origin.x,0,scene.header.origin.y,0}};
}

void Renderer::State::uploadEdits(vk::CommandBuffer cmd) {
    vk::MemoryBarrier2 wait{.srcStageMask = Stage::eVertexInput, .srcAccessMask = Access::eVertexAttributeRead,
        .dstStageMask = Stage::eTransfer, .dstAccessMask = Access::eTransferWrite};
    cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &wait});
    for (auto range : edit->uploads) {
        auto offset = range.vertex * sizeof(Vertex);
        auto bytes = range.vertices * sizeof(Vertex);
        auto* data = reinterpret_cast<const std::byte*>(edit->vertices.data()+range.vertex);
        // vkCmdUpdateBuffer copia no máximo 64 KiB por chamada, em múltiplos de quatro.
        for (size_t i = 0; i < bytes; i += 65536)
            cmd.updateBuffer(scene.geometry.handle, offset+i, std::min<size_t>(bytes-i,65536), data+i);
        for (uint32_t i = range.batch; i < range.batch + range.count; ++i) {
            auto& b = scene.batches[i];
            scene.bounds[i] = {b.center,b.half};
        }
    }
    edit->uploads.clear();
    scene.header.lamp = edit->lamp;
    vk::MemoryBarrier2 ready{.srcStageMask = Stage::eTransfer, .srcAccessMask = Access::eTransferWrite,
        .dstStageMask = Stage::eVertexInput, .dstAccessMask = Access::eVertexAttributeRead};
    cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &ready});
    scene.sunDirection = {};
    scene.lampTime = probeTime = -1;
    for (auto& f : frames) f.beamTime = -1;
    previous.temporal = false;
}

void Renderer::State::encode(Frame& frame, const Target& target, const View& view, bool panel, Buffer* capture) {
    auto cmd = frame.cmd;
    cmd.reset();
    cmd.begin({.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
    cmd.resetQueryPool(*frame.timestamps, 0, stamps);
    cmd.writeTimestamp2(Stage::eBottomOfPipe, *frame.timestamps, 0);
    if (edit && !edit->uploads.empty()) uploadEdits(cmd);
    if (!historyReady) {
        auto& previousImage = frames[(serial + 1) % 2].history;
        transition(cmd, previousImage.handle, previousImage.range, Layout::eUndefined, sampled,
                   Stage::eNone, {}, Stage::eFragmentShader, Access::eShaderSampledRead);
    }
    cmd.bindDescriptorSets(vk::PipelineBindPoint::eGraphics, *scene.layout, 0, frame.set, {});
    // A direção da fonte acompanha o período a cada quadro. Para o movimento
    // pequeno do linho, limitar o custo dos mapas, em especial das seis faces.
    auto stale = [&](double time, double hz) { return view.time < time || view.time - time >= 1. / hz; };
    bool moving = view.motion != previous.motion;
    if (moving) {
        scene.place(view.motion,previous.motion);
        for (auto& f : frames) f.beamTime = -1;
    }
    auto weights = view.daylight;
    auto direction = glm::normalize(weights.x*scene.header.sun[0] + weights.y*scene.header.sun[1] +
                                    weights.z*scene.header.sun[2]);
    if (direction != scene.sunDirection || (view.shadows && (moving || !previous.shadows || stale(scene.sunTime,60))))
        scene.castSun(cmd, direction, view.time);
    const auto now = SDL_GetTicksNS();
    float dt = std::min(.1f, float((now - lastFrame)*1e-9));
    lastFrame = now;
    auto data = camera(view, dt);
    scene.camera.select(scene.batches,scene.bounds,data.viewProjection,view.eye);
    scene.stream.update(cmd,data,scene.batches,scene.bounds,scene.camera,scene.albedo,scene.normals);
    std::memcpy(frame.uniforms.mapped, &data, sizeof(data));
    check(vmaFlushAllocation(frame.uniforms.allocator, frame.uniforms.memory, 0, sizeof(data)));
    if (scene.lampTime < 0 || (view.lamp && view.shadows &&
        (moving || view.bulbOffset != scene.cachedBulb || stale(scene.lampTime,30))))
        scene.castLamp(cmd, view.bulbOffset, view.time);
    if (view.flashlight && view.shadows && (frame.cachedBeam != data.flashVP || stale(frame.beamTime,60))) {
        frame.cachedBeam = data.flashVP;
        frame.beamTime = view.time;
        transition(cmd, frame.beam.handle, frame.beam.range, Layout::eUndefined, Layout::eDepthStencilAttachmentOptimal,
                   Stage::eNone, {}, depthStages, Access::eDepthStencilAttachmentWrite);
        scene.cast(cmd, *frame.beam.view, beamSize, data.flashVP);
        readable(cmd, frame.beam);
    } else if (!frame.beamReady) {
        transition(cmd, frame.beam.handle, frame.beam.range, Layout::eUndefined, sampled,
                   Stage::eNone, {}, Stage::eFragmentShader, Access::eShaderSampledRead);
    }
    frame.beamReady = true;
    // A sonda não inclui a lanterna. Amostrar vento e transições a 8 Hz,
    // sem atrasar as trocas de efeitos nem o ataque de um relâmpago.
    bool flash = view.lightning != previous.lightning;
    bool changedRoom = glm::vec3(data.probeExtent) != glm::vec3(0) ?
        glm::vec3(data.probeCenter) != scene.probeCenter : glm::distance(view.eye,scene.probeCenter) > 1.f;
    if (probeTime < 0 || (view.reflections && (changedRoom || !previous.reflections || view.lamp != previous.lamp ||
        view.shadows != previous.shadows || view.indirect != previous.indirect || view.ao != previous.ao ||
        (view.lamp && view.bulbOffset != previous.bulbOffset) || stale(probeTime,moving ? 16 : 8) ||
        (flash && (view.lightning == 0 || stale(probeTime,30)))))) {
        probeTime = view.time;
        scene.probeCenter = glm::vec3(data.probeCenter);
        auto sky = weights.x*skyColor(0) + weights.y*skyColor(1) + weights.z*skyColor(2);
        scene.reflectRoom(cmd,sky * glm::mix(vec3(1),vec3(.46,.56,.68),view.rain)
                          + view.lightning * vec3(2.15,3.25,5.1));
    }
    cmd.writeTimestamp2(Stage::eBottomOfPipe, *frame.timestamps, 1);

    transition(cmd, frame.depth.handle, frame.depth.range, Layout::eUndefined, Layout::eDepthStencilAttachmentOptimal,
               Stage::eNone, {}, depthStages, Access::eDepthStencilAttachmentWrite);
    vk::RenderingAttachmentInfo buffers[] = {colorTarget(cmd,frame.radiance,true),
        colorTarget(cmd,frame.surfaces,true), colorTarget(cmd,frame.pigments,true)};
    vk::RenderingAttachmentInfo depth{.imageView = *frame.depth.view, .imageLayout = Layout::eDepthStencilAttachmentOptimal,
        .loadOp = vk::AttachmentLoadOp::eClear, .storeOp = vk::AttachmentStoreOp::eStore,
        .clearValue = vk::ClearDepthStencilValue{1.f,0}};
    vk::RenderingInfo info{.renderArea = {{0,0}, extent}, .layerCount = 1,
        .colorAttachmentCount = 3, .pColorAttachments = buffers, .pDepthAttachment = &depth};
    cmd.beginRendering(info);
    viewport(cmd, extent);
    cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, *scene.surfaces);
    scene.bindGeometry(cmd);
    scene.drawVisible(cmd, data.viewProjection, true);
    cmd.endRendering();
    // O vidro altera a profundidade e o material, preservando a radiância do fundo.
    if (scene.header.indices > scene.header.opaqueIndices) {
        vk::MemoryBarrier2 keep{.srcStageMask = depthStages | render,
            .srcAccessMask = Access::eDepthStencilAttachmentWrite | write,
            .dstStageMask = depthStages | render,
            .dstAccessMask = Access::eDepthStencilAttachmentRead | Access::eDepthStencilAttachmentWrite |
                             Access::eColorAttachmentRead | write};
        cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &keep});
        depth.loadOp = buffers[1].loadOp = buffers[2].loadOp = vk::AttachmentLoadOp::eLoad;
        info.colorAttachmentCount = 2;
        info.pColorAttachments = buffers+1;
        cmd.beginRendering(info);
        cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, *scene.glass);
        cmd.drawIndexed(scene.header.indices-scene.header.opaqueIndices,1,scene.header.opaqueIndices,0,0);
        cmd.endRendering();
    }
    readable(cmd, frame.depth);
    readable(cmd, frame.radiance);
    readable(cmd, frame.surfaces);
    readable(cmd, frame.pigments);
    cmd.writeTimestamp2(Stage::eBottomOfPipe, *frame.timestamps, 2);

    auto lit = colorTarget(cmd, frame.lit);
    info.pDepthAttachment = nullptr;
    info.colorAttachmentCount = 1;
    info.pColorAttachments = &lit;
    cmd.beginRendering(info);
    cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, *scene.lighting);
    cmd.draw(3,1,0,0);
    if (view.atmosphere) {
        cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, *scene.dust);
        cmd.draw(6,3072,0,0);
    }
    cmd.endRendering();
    readable(cmd, frame.lit, Stage::eFragmentShader | Stage::eComputeShader);
    cmd.writeTimestamp2(Stage::eBottomOfPipe, *frame.timestamps, 3);

    if (view.autoExposure) {
        // O estado de adaptação é único para os dois quadros em voo.
        vk::MemoryBarrier2 adapt{.srcStageMask = Stage::eFragmentShader | Stage::eComputeShader,
            .srcAccessMask = Access::eShaderStorageRead | Access::eShaderStorageWrite,
            .dstStageMask = Stage::eComputeShader,
            .dstAccessMask = Access::eShaderStorageRead | Access::eShaderStorageWrite};
        cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &adapt});
        cmd.bindPipeline(vk::PipelineBindPoint::eCompute, *scene.meter);
        cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute, *scene.layout, 0, frame.set, {});
        cmd.dispatch(1,1,1);
        vk::MemoryBarrier2 expose{.srcStageMask = Stage::eComputeShader, .srcAccessMask = Access::eShaderStorageWrite,
            .dstStageMask = Stage::eFragmentShader, .dstAccessMask = Access::eShaderStorageRead};
        cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &expose});
    }

    transition(cmd, target.image, colorRange, Layout::eUndefined, Layout::eColorAttachmentOptimal,
               render, {}, render, write);
    vk::RenderingAttachmentInfo outputs[] = {
        {.imageView = *target.view, .imageLayout = Layout::eColorAttachmentOptimal,
         .loadOp = vk::AttachmentLoadOp::eDontCare, .storeOp = vk::AttachmentStoreOp::eStore},
        colorTarget(cmd, frame.history)};
    info.pColorAttachments = outputs;
    info.colorAttachmentCount = 2;
    cmd.beginRendering(info);
    cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, *scene.resolve);
    cmd.draw(3,1,0,0);
    cmd.endRendering();
    readable(cmd, frame.history);
    previous = view;
    historyReady = true;
    if (panel) {
        transition(cmd, target.image, colorRange, Layout::eColorAttachmentOptimal, Layout::eColorAttachmentOptimal,
                   render, write, render, write | Access::eColorAttachmentRead);
        outputs[0].loadOp = vk::AttachmentLoadOp::eLoad;
        info.colorAttachmentCount = 1;
        cmd.beginRendering(info);
        ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), cmd);
        cmd.endRendering();
    }
    cmd.writeTimestamp2(Stage::eBottomOfPipe, *frame.timestamps, 4);
    if (capture) {
        transition(cmd, target.image, colorRange, Layout::eColorAttachmentOptimal, Layout::eTransferSrcOptimal,
                   render, write, Stage::eTransfer, Access::eTransferRead);
        vk::BufferImageCopy region{.imageSubresource = {Aspect::eColor,0,0,1}, .imageExtent = {extent.width,extent.height,1}};
        cmd.copyImageToBuffer(target.image, Layout::eTransferSrcOptimal, capture->handle, region);
        vk::MemoryBarrier2 host{.srcStageMask = Stage::eTransfer, .srcAccessMask = Access::eTransferWrite,
            .dstStageMask = Stage::eHost, .dstAccessMask = Access::eHostRead};
        cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &host});
        transition(cmd, target.image, colorRange, Layout::eTransferSrcOptimal, Layout::ePresentSrcKHR,
                   Stage::eTransfer, Access::eTransferRead, Stage::eNone, {});
    } else {
        transition(cmd, target.image, colorRange, Layout::eColorAttachmentOptimal, Layout::ePresentSrcKHR,
                   render, write, Stage::eNone, {});
    }
    cmd.end();
}

Renderer::Renderer(SDL_Window* window, bool validation, bool capture, EditMesh* edit)
    : state(std::make_unique<State>(window, validation, capture, edit)) {
    auto& data = state->scene.header;
    initial = {data.eye, glm::normalize(data.target - data.eye)};
    initial.motion.fill({1,0,0,0});
    metrics.adapter = state->gpu.properties.deviceName.data();
    metrics.triangles = data.indices / 3;
    metrics.width = state->extent.width;
    metrics.height = state->extent.height;
    refreshMemory();
}
Renderer::~Renderer() = default;

const Room& Renderer::room() const { return state->scene.room; }

bool Renderer::vsync() const { return state->mode == vk::PresentModeKHR::eFifo; }

void Renderer::setVSync(bool enabled) {
    const auto mode = enabled ? vk::PresentModeKHR::eFifo : state->unlocked;
    if (mode == state->mode) return;
    state->mode = mode;
    state->rebuild = true;
}

const char* Renderer::unlockedMode() const {
    switch (state->unlocked) {
    case vk::PresentModeKHR::eImmediate: return "Immediate";
    case vk::PresentModeKHR::eMailbox: return "Mailbox";
    default: return nullptr;
    }
}

void Renderer::refreshMemory() {
    auto& gpu = state->gpu;
    const auto memory = gpu.physical.getMemoryProperties();
    VmaBudget heaps[VK_MAX_MEMORY_HEAPS];
    vmaSetCurrentFrameIndex(gpu.allocator.get(), state->serial);
    vmaGetHeapBudgets(gpu.allocator.get(), heaps);
    metrics.localUsage = metrics.localBudget = metrics.allocated = 0;
    metrics.driverBudget = gpu.budget;
    for (uint32_t i = 0; i < memory.memoryHeapCount; ++i) {
        if (!(memory.memoryHeaps[i].flags & vk::MemoryHeapFlagBits::eDeviceLocal)) continue;
        metrics.allocated += heaps[i].statistics.allocationBytes;
        metrics.localUsage += heaps[i].usage;
        metrics.localBudget += heaps[i].budget;
    }
}

bool Renderer::draw(const View& view, bool panel, const char* capturePath) {
    auto& s = *state;
    auto& gpu = s.gpu;
    // No Wayland a superfície pode continuar válida mesmo depois de a janela mudar.
    auto size = s.pixelSize();
    if (s.rebuild || size != s.windowSize) {
        if (!s.resize(size)) return false;
        metrics.width = s.extent.width;
        metrics.height = s.extent.height;
        return false;
    }
    auto& frame = s.frames[s.serial % s.frames.size()];
    auto wait = [&] {
        if (gpu.device->waitForFences(*frame.submitted, true, UINT64_MAX) != vk::Result::eSuccess)
            throw std::runtime_error("Falha aguardando a GPU");
    };
    auto beforeWait = SDL_GetTicksNS();
    if (frame.used) {
        wait();
        uint64_t ticks[stamps];
        check(vkGetQueryPoolResults(*gpu.device, *frame.timestamps, 0, stamps, sizeof(ticks), ticks, sizeof(uint64_t),
                                    VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT));
        auto mask = UINT64_MAX >> (64 - gpu.timestampBits);
        const double ms = gpu.properties.limits.timestampPeriod * 1e-6;
        metrics.shadowsMs = double((ticks[1] - ticks[0]) & mask) * ms;
        metrics.surfacesMs = double((ticks[2] - ticks[1]) & mask) * ms;
        metrics.lightingMs = double((ticks[3] - ticks[2]) & mask) * ms;
        metrics.resolveMs = double((ticks[4] - ticks[3]) & mask) * ms;
        metrics.gpuMs = double((ticks[4] - ticks[0]) & mask) * ms;
    }
    auto beforeAcquire = SDL_GetTicksNS();
    metrics.fenceMs = (beforeAcquire-beforeWait)*1e-6;
    uint32_t index;
    auto acquired = vkAcquireNextImageKHR(*gpu.device, *s.chain, UINT64_MAX, *frame.acquired, nullptr, &index);
    metrics.acquireMs = (SDL_GetTicksNS()-beforeAcquire)*1e-6;
    if (acquired == VK_ERROR_OUT_OF_DATE_KHR) { s.rebuild = true; return false; }
    if (acquired != VK_SUBOPTIMAL_KHR) check(acquired);
    auto& target = s.targets[index];
    Buffer capture;
    if (capturePath) capture.create(gpu, size_t(s.extent.width) * s.extent.height * 4,
        vk::BufferUsageFlagBits::eTransferDst, VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);
    const auto start = SDL_GetTicksNS();
    s.encode(frame, target, view, panel, capturePath ? &capture : nullptr);
    metrics.visibleTriangles = s.scene.camera.triangles;
    metrics.occluded = s.scene.camera.hidden;
    metrics.uploads = s.scene.stream.uploads;
    metrics.evictions = s.scene.stream.evictions;
    gpu.device->resetFences(*frame.submitted);
    vk::PipelineStageFlags waitStage = vk::PipelineStageFlagBits::eColorAttachmentOutput;
    gpu.queue.submit(vk::SubmitInfo{.waitSemaphoreCount = 1, .pWaitSemaphores = &*frame.acquired,
        .pWaitDstStageMask = &waitStage, .commandBufferCount = 1, .pCommandBuffers = &frame.cmd,
        .signalSemaphoreCount = 1, .pSignalSemaphores = &*target.rendered}, *frame.submitted);
    metrics.cpuMs = double(SDL_GetTicksNS() - start) * 1e-6;
    frame.used = true;
    ++s.serial;
    vk::PresentInfoKHR present{.waitSemaphoreCount = 1, .pWaitSemaphores = &*target.rendered,
        .swapchainCount = 1, .pSwapchains = &*s.chain, .pImageIndices = &index};
    auto beforePresent = SDL_GetTicksNS();
    auto result = vkQueuePresentKHR(gpu.queue, &static_cast<const VkPresentInfoKHR&>(present));
    metrics.presentMs = (SDL_GetTicksNS()-beforePresent)*1e-6;
    if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR) s.rebuild = true;
    else check(result);
    if (capturePath) {
        wait();
        check(vmaInvalidateAllocation(capture.allocator, capture.memory, 0, VK_WHOLE_SIZE));
        auto format = s.format.format == Format::eB8G8R8A8Unorm ? SDL_PIXELFORMAT_BGRA32 : SDL_PIXELFORMAT_RGBA32;
        auto surface = SDL_CreateSurfaceFrom(s.extent.width, s.extent.height, format, capture.mapped, s.extent.width * 4);
        if (!surface) throw std::runtime_error(SDL_GetError());
        bool saved = SDL_SavePNG(surface, capturePath);
        SDL_DestroySurface(surface);
        if (!saved) throw std::runtime_error(SDL_GetError());
    }
    return !s.rebuild;
}
}
