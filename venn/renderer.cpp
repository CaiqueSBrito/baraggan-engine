#include "renderer.hpp"
#include "pipeline.hpp"
#include <glm/gtc/matrix_transform.hpp>
#include <imgui.h>
#include <backends/imgui_impl_vulkan.h>
#include <array>
#include <cstdio>

namespace venn {
namespace {
constexpr vk::ImageSubresourceRange colorRange{Aspect::eColor, 0, 1, 0, 1};
struct Frame {
    vk::CommandBuffer cmd;
    vk::UniqueSemaphore acquired;
    vk::UniqueFence submitted;
    vk::UniqueQueryPool timestamps;
    Image depth;
    bool used = false;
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
    std::array<Frame, 2> frames;
    vk::UniqueSwapchainKHR chain;
    std::vector<Target> targets;
    vk::SurfaceFormatKHR format;
    vk::PresentModeKHR mode = vk::PresentModeKHR::eFifo;
    vk::Extent2D extent;
    uint32_t serial = 0;
    bool readback, rebuild = true, gui = false;

    State(SDL_Window* win, bool validation, bool uncapped, bool capture)
        : window(win), gpu(win, validation), readback(capture) {
        auto formats = gpu.physical.getSurfaceFormatsKHR(*gpu.surface);
        auto found = std::ranges::find_if(formats, [](auto f) {
            return (f.format == Format::eB8G8R8A8Unorm || f.format == Format::eR8G8B8A8Unorm) &&
                   f.colorSpace == vk::ColorSpaceKHR::eSrgbNonlinear;
        });
        if (found == formats.end()) throw std::runtime_error("Superfície sem formato RGBA/BGRA UNORM");
        format = *found;
        if (uncapped) {
            const auto modes = gpu.physical.getSurfacePresentModesKHR(*gpu.surface);
            for (auto m : {vk::PresentModeKHR::eImmediate, vk::PresentModeKHR::eMailbox}) {
                if (std::ranges::find(modes, m) != modes.end()) { mode = m; break; }
            }
        }
        for (auto& f : frames) {
            f.cmd = gpu.allocate();
            f.acquired = gpu.device->createSemaphoreUnique({});
            f.submitted = gpu.device->createFenceUnique({});
            f.timestamps = gpu.device->createQueryPoolUnique({.queryType = vk::QueryType::eTimestamp, .queryCount = 2});
        }
        scene.load(gpu, format.format);
        resize();
    }
    ~State() {
        vkDeviceWaitIdle(*gpu.device);
        if (gui) ImGui_ImplVulkan_Shutdown();
    }
    bool resize();
    void encode(Frame& frame, const Target& target, const View& view, bool panel, Buffer* capture);
};

bool Renderer::State::resize() {
    int w, h;
    if (!SDL_GetWindowSizeInPixels(window, &w, &h)) throw std::runtime_error(SDL_GetError());
    auto caps = gpu.physical.getSurfaceCapabilitiesKHR(*gpu.surface);
    if (w <= 0 || h <= 0 || !caps.currentExtent.width || !caps.currentExtent.height) return false;
    extent = caps.currentExtent;
    if (extent.width == UINT32_MAX) {
        extent.width = std::clamp(uint32_t(w), caps.minImageExtent.width, caps.maxImageExtent.width);
        extent.height = std::clamp(uint32_t(h), caps.minImageExtent.height, caps.maxImageExtent.height);
    }
    gpu.device->waitIdle();
    auto count = std::max(caps.minImageCount, 3u);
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
    for (auto& frame : frames) frame.depth.create(gpu, extent, depthFormat, Usage::eDepthStencilAttachment);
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
    rebuild = false;
    std::printf("Vulkan | %ux%u | %s\n", extent.width, extent.height, vk::to_string(mode).c_str());
    return true;
}

void Renderer::State::encode(Frame& frame, const Target& target, const View& view, bool panel, Buffer* capture) {
    auto cmd = frame.cmd;
    cmd.reset();
    cmd.begin({.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
    cmd.resetQueryPool(*frame.timestamps, 0, 2);
    cmd.writeTimestamp2(Stage::eTopOfPipe, *frame.timestamps, 0);
    constexpr auto render = Stage::eColorAttachmentOutput;
    constexpr auto write = Access::eColorAttachmentWrite;
    transition(cmd, target.image, colorRange, Layout::eUndefined, Layout::eColorAttachmentOptimal,
               render, {}, render, write);
    transition(cmd, frame.depth.handle, frame.depth.range, Layout::eUndefined, Layout::eDepthStencilAttachmentOptimal,
               Stage::eNone, {}, depthStages, Access::eDepthStencilAttachmentWrite);
    vk::RenderingAttachmentInfo color{.imageView = *target.view, .imageLayout = Layout::eColorAttachmentOptimal,
        .loadOp = vk::AttachmentLoadOp::eClear, .storeOp = vk::AttachmentStoreOp::eStore,
        .clearValue = vk::ClearColorValue(std::array{.055f,.063f,.074f,1.f})};
    vk::RenderingAttachmentInfo depth{.imageView = *frame.depth.view, .imageLayout = Layout::eDepthStencilAttachmentOptimal,
        .loadOp = vk::AttachmentLoadOp::eClear, .storeOp = vk::AttachmentStoreOp::eDontCare,
        .clearValue = vk::ClearDepthStencilValue{1.f,0}};
    vk::RenderingInfo info{.renderArea = {{0,0}, extent}, .layerCount = 1,
        .colorAttachmentCount = 1, .pColorAttachments = &color, .pDepthAttachment = &depth};
    cmd.beginRendering(info);
    viewport(cmd, extent);
    const auto& data = scene.header;
    auto projection = glm::perspective(glm::radians(data.fov), float(extent.width)/extent.height, .025f, 80.f);
    projection[1][1] *= -1;
    Push push{projection * glm::lookAt(view.eye, view.eye + view.forward, glm::vec3(0,1,0)),
        {view.eye, view.exposure}, {data.lamp, float(view.lamp)}, {data.sun, float(view.shadows)},
        {view.forward, float(view.flashlight)}};
    scene.bind(cmd, *scene.pipeline, push);
    cmd.bindDescriptorSets(vk::PipelineBindPoint::eGraphics, *scene.layout, 0, scene.material, {});
    cmd.drawIndexed(data.indices, 1, 0, 0, 0);
    cmd.endRendering();
    if (panel) {
        transition(cmd, target.image, colorRange, Layout::eColorAttachmentOptimal, Layout::eColorAttachmentOptimal,
                   render, write, render, write | Access::eColorAttachmentRead);
        color.loadOp = vk::AttachmentLoadOp::eLoad;
        info.pDepthAttachment = nullptr;
        cmd.beginRendering(info);
        ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), cmd);
        cmd.endRendering();
    }
    cmd.writeTimestamp2(Stage::eBottomOfPipe, *frame.timestamps, 1);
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

Renderer::Renderer(SDL_Window* window, bool validation, bool uncapped, bool capture)
    : state(std::make_unique<State>(window, validation, uncapped, capture)) {
    auto& data = state->scene.header;
    data.sun = glm::normalize(data.sun);
    initial = {data.eye, glm::normalize(data.target - data.eye)};
    metrics.adapter = state->gpu.properties.deviceName.data();
    metrics.triangles = data.indices / 3;
    metrics.width = state->extent.width;
    metrics.height = state->extent.height;
    refreshMemory();
}
Renderer::~Renderer() = default;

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
    if (s.rebuild) {
        if (!s.resize()) return false;
        metrics.width = s.extent.width;
        metrics.height = s.extent.height;
        return false;
    }
    auto& frame = s.frames[s.serial % s.frames.size()];
    auto wait = [&] {
        if (gpu.device->waitForFences(*frame.submitted, true, UINT64_MAX) != vk::Result::eSuccess)
            throw std::runtime_error("Falha aguardando a GPU");
    };
    if (frame.used) {
        wait();
        uint64_t ticks[2];
        check(vkGetQueryPoolResults(*gpu.device, *frame.timestamps, 0, 2, sizeof(ticks), ticks, sizeof(uint64_t),
                                    VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT));
        auto mask = UINT64_MAX >> (64 - gpu.timestampBits);
        metrics.gpuMs = double((ticks[1] - ticks[0]) & mask) * gpu.properties.limits.timestampPeriod * 1e-6;
    }
    uint32_t index;
    auto acquired = vkAcquireNextImageKHR(*gpu.device, *s.chain, UINT64_MAX, *frame.acquired, nullptr, &index);
    if (acquired == VK_ERROR_OUT_OF_DATE_KHR) { s.rebuild = true; return false; }
    if (acquired != VK_SUBOPTIMAL_KHR) check(acquired);
    auto& target = s.targets[index];
    Buffer capture;
    if (capturePath) capture.create(gpu, size_t(s.extent.width) * s.extent.height * 4,
        vk::BufferUsageFlagBits::eTransferDst, VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);
    const auto start = SDL_GetTicksNS();
    s.encode(frame, target, view, panel, capturePath ? &capture : nullptr);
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
    auto result = vkQueuePresentKHR(gpu.queue, &static_cast<const VkPresentInfoKHR&>(present));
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
