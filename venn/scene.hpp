#pragma once

#include "gpu.hpp"
#include "exploration.hpp"
#include "visibility.hpp"
#include "../scene/vertex.hpp"
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <array>
#include <bit>
#include <filesystem>
#include <fstream>

namespace venn {
namespace fs = std::filesystem;

struct Header {
    char magic[4];
    uint32_t vertices, indices, opaqueIndices, layers, side;
    glm::vec3 eye, target, lamp;
    std::array<glm::vec3,3> sun;
    float fov;
    uint32_t bodies, batches;
    glm::uvec3 grid;
};
// Disposição std140 de light.glsl; cada quadro em voo possui sua cópia.
struct Uniforms {
    glm::mat4 viewProjection, inverseVP, previousVP, sunVP, flashVP;
    glm::vec4 eyeExposure, lamp, sun, beam;
    glm::vec4 effects, screen, projection, air, meter, probeCenter, daylight, weather;
    std::array<glm::vec4,Room::Rug> motion;
    glm::vec4 sunScale;
};
static_assert(std::endian::native == std::endian::little);
static_assert(sizeof(Header) == 120 && sizeof(Uniforms) == 592);
enum class Pass { Shadows, Surfaces, Probe, Lighting, Dust, Meter, Resolve };
constexpr auto hdrFormat = Format::eB10G11R11UfloatPack32;
constexpr auto materialFormat = Format::eR8G8B8A8Unorm;
constexpr auto historyFormat = Format::eR16G16B16A16Sfloat;
constexpr uint32_t textureCount = 15;
constexpr vk::Extent2D probeSize{256,256};
constexpr vk::Extent2D valleySize{4096,1536};
constexpr glm::vec3 roomCenter{0,1.42f,2.66f};
constexpr glm::vec3 cubeDirections[] = {{1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1}};
constexpr glm::vec3 cubeUp[] = {{0,-1,0},{0,-1,0},{0,0,1},{0,0,-1},{0,-1,0},{0,-1,0}};
constexpr vk::Extent2D lampSize{768, 768}, beamSize{1536, 1536};
constexpr vk::Extent2D shadowSize{2048, 2048};
constexpr auto pixelStages = vk::ShaderStageFlagBits::eFragment | vk::ShaderStageFlagBits::eCompute;
constexpr auto depthStages = Stage::eEarlyFragmentTests | Stage::eLateFragmentTests;

inline void viewport(vk::CommandBuffer cmd, vk::Extent2D extent) {
    cmd.setViewport(0, vk::Viewport{0, 0, float(extent.width), float(extent.height), 0, 1});
    cmd.setScissor(0, vk::Rect2D{{0, 0}, extent});
}

inline void mipmaps(vk::CommandBuffer cmd, const Image& image, vk::Extent2D extent, bool rendered = false) {
    const auto layers = image.range.layerCount;
    vk::Offset3D size{int(extent.width), int(extent.height), 1};
    for (uint32_t i = 0; i < image.range.levelCount; ++i) {
        vk::ImageSubresourceRange mip{Aspect::eColor, i, 1, 0, layers};
        if (rendered && !i)
            transition(cmd, image.handle, mip, Layout::eColorAttachmentOptimal, Layout::eTransferSrcOptimal,
                       Stage::eColorAttachmentOutput, Access::eColorAttachmentWrite, Stage::eTransfer, Access::eTransferRead);
        else
            transition(cmd, image.handle, mip, Layout::eTransferDstOptimal, Layout::eTransferSrcOptimal,
                       Stage::eTransfer, Access::eTransferWrite, Stage::eTransfer, Access::eTransferRead);
        if (i+1 < image.range.levelCount) {
            vk::ImageBlit blit{.srcSubresource = {Aspect::eColor, i, 0, layers},
                               .dstSubresource = {Aspect::eColor, i + 1, 0, layers}};
            blit.srcOffsets[1] = size;
            size.x = std::max(size.x/2, 1);
            size.y = std::max(size.y/2, 1);
            blit.dstOffsets[1] = size;
            cmd.blitImage(image.handle, Layout::eTransferSrcOptimal, image.handle,
                          Layout::eTransferDstOptimal, blit, vk::Filter::eLinear);
        }
    }
    transition(cmd, image.handle, image.range, Layout::eTransferSrcOptimal, Layout::eShaderReadOnlyOptimal,
               Stage::eTransfer, Access::eTransferRead | Access::eTransferWrite,
               Stage::eFragmentShader, Access::eShaderSampledRead);
}

inline void uploadTexture(vk::CommandBuffer cmd, const Image& image, vk::Buffer staging,
                          uint64_t offset, vk::Extent2D extent) {
    transition(cmd, image.handle, image.range, Layout::eUndefined, Layout::eTransferDstOptimal,
               Stage::eNone, {}, Stage::eTransfer, Access::eTransferWrite);
    vk::BufferImageCopy region{.bufferOffset = offset,
        .imageSubresource = {Aspect::eColor, 0, 0, image.range.layerCount}, .imageExtent = {extent.width, extent.height, 1}};
    cmd.copyBufferToImage(staging, image.handle, Layout::eTransferDstOptimal, region);
    mipmaps(cmd, image, extent);
}

struct Scene {
    Header header{};
    Room room;
    std::vector<Batch> batches;
    std::vector<Bounds> bounds;
    std::array<bool,6> lampWind{};
    std::array<bool,6> lampDirty{};
    Buffer geometry;
    Buffer exposure;
    Image albedo, normals, shadow, lampShadow, probe, probeDepth, irradiance, valley;
    std::array<vk::UniqueImageView, 6> lampFaces, probeFaces;
    glm::mat4 sunVP{}, lampProjection;
    glm::vec3 sunDirection{};
    glm::vec4 sunScale{};
    double sunTime = -1, lampTime = -1;
    float cachedBulb = 0;
    vk::UniqueSampler surfaceSampler, depthSampler, pointSampler, linearSampler, probeSampler;
    vk::UniqueDescriptorSetLayout sets;
    vk::UniqueDescriptorPool descriptors;
    vk::UniquePipelineLayout layout;
    vk::UniquePipeline shadows, surfaces, captureProbe, lighting, dust, meter, resolve;
    fs::path base;

    void bindGeometry(vk::CommandBuffer cmd) const {
        cmd.bindVertexBuffers(0, vk::Buffer(geometry.handle), vk::DeviceSize(0));
        cmd.bindIndexBuffer(geometry.handle, header.vertices * sizeof(Vertex), vk::IndexType::eUint32);
    }

    void place(const std::array<glm::vec4,Room::Rug>& motion) {
        for (size_t i = 0; i < batches.size(); ++i) {
            const auto& b = batches[i];
            if (!b.motion || b.motion > Room::Rug) continue;
            Bounds old = bounds[i];
            bounds[i].place(b, motion[b.motion-1]);
            if (lampTime < 0) continue;
            auto center = header.lamp + glm::vec3(0,cachedBulb,0);
            for (size_t face = 0; face < lampFaces.size(); ++face) {
                if (lampDirty[face]) continue;
                Frustum f(lampProjection * glm::lookAt(center, center + cubeDirections[face], cubeUp[face]));
                lampDirty[face] = f.sees(old) || f.sees(bounds[i]);
            }
        }
    }

    // Unir vizinhos visíveis sem criar uma lista de comandos por câmera.
    // O vidro fica no fim do índice, separado dos oclusores.
    bool drawVisible(vk::CommandBuffer cmd, const glm::mat4& vp, bool glass) const {
        Frustum frustum(vp);
        uint32_t start = 0, end = 0;
        bool wind = false;
        for (size_t i = 0; i < batches.size(); ++i) {
            if (!frustum.sees(bounds[i])) {
                if (end > start) cmd.drawIndexed(end-start, 1, start, 0, 0);
                start = batches[i].end;
            } else if (batches[i].motion == Room::Rug + 1) wind = true;
            end = batches[i].end;
        }
        if (glass) end = header.indices;
        if (end > start) cmd.drawIndexed(end-start, 1, start, 0, 0);
        return wind;
    }

    bool cast(vk::CommandBuffer cmd, vk::ImageView face, vk::Extent2D size, const glm::mat4& vp) const {
        vk::RenderingAttachmentInfo depth{.imageView = face, .imageLayout = Layout::eDepthStencilAttachmentOptimal,
            .loadOp = vk::AttachmentLoadOp::eClear, .storeOp = vk::AttachmentStoreOp::eStore,
            .clearValue = vk::ClearDepthStencilValue{1.f, 0}};
        cmd.beginRendering({.renderArea = {{0,0}, size}, .layerCount = 1, .pDepthAttachment = &depth});
        viewport(cmd, size);
        cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, *shadows);
        bindGeometry(cmd);
        cmd.pushConstants(*layout, vk::ShaderStageFlagBits::eVertex, 0, sizeof(vp), &vp);
        bool wind = drawVisible(cmd, vp, false);
        cmd.endRendering();
        return wind;
    }

    void castSun(vk::CommandBuffer cmd, glm::vec3 direction, double time) {
        sunTime = time;
        if (direction != sunDirection) {
            sunDirection = direction;
            const auto view = glm::lookAt(roomCenter + direction*8.f, roomCenter, glm::vec3(0,1,0));
            // Projetar a planta, inclusive os patamares. O peitoril colide só
            // até a janela, mas o mapa precisa cobrir a parede até o teto.
            const glm::mat2 floorToLight{glm::vec2(view[0]), glm::vec2(view[2])};
            glm::vec2 low(0), high(0);
            for (size_t i = Room::FirstFixed; i < room.bodies.size(); ++i) {
                const auto& box = room.bodies[i];
                auto center = floorToLight * (box.center - glm::vec2(roomCenter.x,roomCenter.z));
                auto along = floorToLight * box.axis;
                auto across = floorToLight * glm::vec2(-box.axis.y,box.axis.x);
                auto half = glm::abs(along)*box.half.x + glm::abs(across)*box.half.y;
                low = glm::min(low, center-half);
                high = glm::max(high, center+half);
            }
            // Espessura de piso/teto, cantos externos e raio do filtro de penumbra.
            auto margin = glm::abs(glm::vec2(view[1]))*roomCenter.y + .20f;
            low -= margin;
            high += margin;
            constexpr float depth = 16.f;
            sunVP = glm::ortho(low.x,high.x,low.y,high.y,0.f,depth) * view;
            sunScale = {1.f/(high-low), depth, 0.f};
        }
        transition(cmd, shadow.handle, shadow.range, Layout::eUndefined, Layout::eDepthStencilAttachmentOptimal,
                   Stage::eFragmentShader, Access::eShaderSampledRead, depthStages, Access::eDepthStencilAttachmentWrite);
        cast(cmd, *shadow.view, shadowSize, sunVP);
        transition(cmd, shadow.handle, shadow.range, Layout::eDepthStencilAttachmentOptimal, Layout::eShaderReadOnlyOptimal,
                   depthStages, Access::eDepthStencilAttachmentWrite, Stage::eFragmentShader, Access::eShaderSampledRead);
    }

    // O cubo é compartilhado: esperar leituras do quadro anterior antes de mover a lâmpada.
    void castLamp(vk::CommandBuffer cmd, float offset, double time) {
        bool all = lampTime < 0 || cachedBulb != offset;
        lampTime = time;
        cachedBulb = offset;
        auto center = header.lamp + glm::vec3(0,offset,0);
        for (uint32_t i = 0; i < lampFaces.size(); ++i) {
            if (!all && !lampWind[i] && !lampDirty[i]) continue;
            lampDirty[i] = false;
            vk::ImageSubresourceRange face{Aspect::eDepth,0,1,i,1};
            transition(cmd, lampShadow.handle, face, Layout::eUndefined, Layout::eDepthStencilAttachmentOptimal,
                       Stage::eFragmentShader, Access::eShaderSampledRead, depthStages, Access::eDepthStencilAttachmentWrite);
            auto vp = lampProjection * glm::lookAt(center, center + cubeDirections[i], cubeUp[i]);
            lampWind[i] = cast(cmd, *lampFaces[i], lampSize, vp);
            transition(cmd, lampShadow.handle, face, Layout::eDepthStencilAttachmentOptimal, Layout::eShaderReadOnlyOptimal,
                       depthStages, Access::eDepthStencilAttachmentWrite, Stage::eFragmentShader, Access::eShaderSampledRead);
        }
    }

    void reflectRoom(vk::CommandBuffer cmd) const {
        vk::ImageSubresourceRange faces{Aspect::eColor,0,1,0,6};
        vk::ImageSubresourceRange levels{Aspect::eColor,1,probe.range.levelCount-1,0,6};
        transition(cmd, probe.handle, faces, Layout::eUndefined, Layout::eColorAttachmentOptimal,
                   Stage::eFragmentShader, Access::eShaderSampledRead, Stage::eColorAttachmentOutput,
                   Access::eColorAttachmentWrite);
        transition(cmd, probe.handle, levels, Layout::eUndefined, Layout::eTransferDstOptimal,
                   Stage::eFragmentShader, Access::eShaderSampledRead, Stage::eTransfer, Access::eTransferWrite);
        vk::RenderingAttachmentInfo depth{.imageView = *probeDepth.view, .imageLayout = Layout::eDepthStencilAttachmentOptimal,
            .loadOp = vk::AttachmentLoadOp::eClear, .storeOp = vk::AttachmentStoreOp::eDontCare,
            .clearValue = vk::ClearDepthStencilValue{1.f,0}};
        const auto projection = glm::perspective(glm::radians(90.f), 1.f, .025f, 12.f);
        viewport(cmd, probeSize);
        cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, *captureProbe);
        bindGeometry(cmd);
        for (size_t i = 0; i < probeFaces.size(); ++i) {
            transition(cmd, probeDepth.handle, probeDepth.range, Layout::eUndefined, Layout::eDepthStencilAttachmentOptimal,
                       depthStages, Access::eDepthStencilAttachmentWrite, depthStages, Access::eDepthStencilAttachmentWrite);
            vk::RenderingAttachmentInfo color{.imageView = *probeFaces[i], .imageLayout = Layout::eColorAttachmentOptimal,
                .loadOp = vk::AttachmentLoadOp::eClear, .storeOp = vk::AttachmentStoreOp::eStore};
            cmd.beginRendering({.renderArea = {{0,0}, probeSize}, .layerCount = 1, .colorAttachmentCount = 1,
                                .pColorAttachments = &color, .pDepthAttachment = &depth});
            auto vp = projection * glm::lookAt(roomCenter, roomCenter + cubeDirections[i], cubeUp[i]);
            cmd.pushConstants(*layout, vk::ShaderStageFlagBits::eVertex, 0, sizeof(vp), &vp);
            drawVisible(cmd, vp, true);
            cmd.endRendering();
        }
        mipmaps(cmd, probe, probeSize, true);
    }
    void load(const GPU& gpu, Format output);
    vk::UniquePipeline createPipeline(const GPU& gpu, Pass pass, Format output = Format::eUndefined) const;
};

inline void Scene::load(const GPU& gpu, Format output) {
    base = SDL_GetBasePath();
    std::ifstream file(base / "sala.vig", std::ios::binary | std::ios::ate);
    auto bytes = file.tellg();
    file.seekg(0);
    if (!file.read(reinterpret_cast<char*>(&header), sizeof(header)) ||
        std::string_view(header.magic, 4) != "VIG6" || !header.vertices || !header.indices || header.indices % 3 ||
        !header.batches || header.batches > header.opaqueIndices/3 ||
        glm::any(glm::lessThan(header.grid, glm::uvec3(2))) || glm::any(glm::greaterThan(header.grid, glm::uvec3(64))) ||
        header.bodies <= Room::FirstFixed || header.bodies > 1024 ||
        !header.opaqueIndices || header.opaqueIndices > header.indices || header.opaqueIndices % 3 ||
        header.layers < 7 || header.layers > 32 || !std::has_single_bit(header.side) || header.side > 2048 ||
        !(header.fov > 0 && header.fov < 180))
        throw std::runtime_error("Cabeçalho de sala.vig ausente ou inválido");
    const size_t mesh = header.vertices * sizeof(Vertex) + header.indices * sizeof(uint32_t);
    const size_t pixels = size_t(header.side) * header.side * header.layers * 4;
    const auto grid = header.grid * glm::uvec3(1,1,24);
    const size_t panorama = mesh + 2*pixels + size_t(grid.x)*grid.y*grid.z*4;
    const size_t total = panorama + valleySize.width * valleySize.height * 3 * 4;
    const size_t collision = sizeof(room.clues) + header.bodies * sizeof(Body) + header.batches * sizeof(Batch);
    if (bytes != std::streamoff(sizeof(header) + collision + total)) throw std::runtime_error("Tamanho inválido de sala.vig");
    room.bodies.resize(header.bodies);
    batches.resize(header.batches);
    bounds.resize(header.batches);
    if (!file.read(reinterpret_cast<char*>(room.clues.data()), sizeof(room.clues)) ||
        !file.read(reinterpret_cast<char*>(room.bodies.data()), header.bodies * sizeof(Body)) ||
        !file.read(reinterpret_cast<char*>(batches.data()), header.batches * sizeof(Batch)))
        throw std::runtime_error("Falha lendo colisores da sala");
    uint32_t end = 0;
    for (size_t i = 0; i < batches.size(); ++i) {
        auto& b = batches[i];
        if (b.end <= end || b.end % 3 || b.motion > Room::Rug + 1) throw std::runtime_error("Lote inválido");
        end = b.end;
        bounds[i] = {b.center,b.half};
    }
    if (end != header.opaqueIndices) throw std::runtime_error("Lotes incompletos");

    Buffer staging;
    staging.create(gpu, total, vk::BufferUsageFlagBits::eTransferSrc,
                   VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);
    if (!file.read(static_cast<char*>(staging.mapped), total)) throw std::runtime_error("Falha lendo a sala");
    check(vmaFlushAllocation(staging.allocator, staging.memory, 0, total));
    geometry.create(gpu, mesh, vk::BufferUsageFlagBits::eTransferDst | vk::BufferUsageFlagBits::eVertexBuffer |
                                vk::BufferUsageFlagBits::eIndexBuffer);
    const vk::Extent2D tile{header.side, header.side};
    const auto usage = Usage::eSampled | Usage::eTransferDst | Usage::eTransferSrc;
    const uint32_t levels = std::bit_width(header.side);
    albedo.create(gpu, tile, Format::eR8G8B8A8Srgb, usage, levels, header.layers);
    normals.create(gpu, tile, Format::eR8G8B8A8Unorm, usage, levels, header.layers);
    valley.create(gpu, valleySize, Format::eR8G8B8A8Srgb, usage, std::bit_width(valleySize.width), 3);
    irradiance.create(gpu, {grid.x,grid.y}, Format::eR8G8B8A8Unorm, Usage::eSampled | Usage::eTransferDst,
                      1, 1, false, grid.z);
    shadow.create(gpu, shadowSize, depthFormat, Usage::eDepthStencilAttachment | Usage::eSampled);
    lampShadow.create(gpu, lampSize, depthFormat, Usage::eDepthStencilAttachment | Usage::eSampled, 1, 6, true);
    probe.create(gpu, probeSize, hdrFormat, usage | Usage::eColorAttachment, std::bit_width(probeSize.width), 6, true);
    probeDepth.create(gpu, probeSize, depthFormat, Usage::eDepthStencilAttachment);
    exposure.create(gpu, sizeof(float), vk::BufferUsageFlagBits::eStorageBuffer);
    for (uint32_t i = 0; i < lampFaces.size(); ++i) {
        lampFaces[i] = gpu.device->createImageViewUnique({.image = lampShadow.handle,
            .viewType = vk::ImageViewType::e2D, .format = depthFormat, .subresourceRange = {Aspect::eDepth,0,1,i,1}});
        probeFaces[i] = gpu.device->createImageViewUnique({.image = probe.handle,
            .viewType = vk::ImageViewType::e2D, .format = hdrFormat, .subresourceRange = {Aspect::eColor,0,1,i,1}});
    }
    // A cúpula de tecido (raio 37,4 cm) transmite luz; não é um oclusor opaco.
    lampProjection = glm::perspective(glm::radians(90.f), 1.f, .42f, 12.f);
    for (auto& direction : header.sun) direction = glm::normalize(direction);
    surfaceSampler = gpu.device->createSamplerUnique({.magFilter = vk::Filter::eLinear, .minFilter = vk::Filter::eLinear,
        .mipmapMode = vk::SamplerMipmapMode::eLinear, .anisotropyEnable = gpu.anisotropy,
        .maxAnisotropy = std::min(8.f, gpu.properties.limits.maxSamplerAnisotropy), .maxLod = float(levels)});
    constexpr auto clamp = vk::SamplerAddressMode::eClampToBorder;
    depthSampler = gpu.device->createSamplerUnique({.magFilter = vk::Filter::eLinear, .minFilter = vk::Filter::eLinear,
        .addressModeU = clamp, .addressModeV = clamp, .addressModeW = clamp,
        .compareEnable = true, .compareOp = vk::CompareOp::eLessOrEqual, .borderColor = vk::BorderColor::eFloatOpaqueWhite});
    constexpr auto edge = vk::SamplerAddressMode::eClampToEdge;
    pointSampler = gpu.device->createSamplerUnique({.addressModeU = edge, .addressModeV = edge});
    linearSampler = gpu.device->createSamplerUnique({.magFilter = vk::Filter::eLinear, .minFilter = vk::Filter::eLinear,
        .addressModeU = edge, .addressModeV = edge});
    probeSampler = gpu.device->createSamplerUnique({.magFilter = vk::Filter::eLinear, .minFilter = vk::Filter::eLinear,
        .mipmapMode = vk::SamplerMipmapMode::eLinear, .addressModeU = edge, .addressModeV = edge, .addressModeW = edge,
        .maxLod = float(probe.range.levelCount - 1)});
    constexpr auto type = vk::DescriptorType::eCombinedImageSampler;
    constexpr auto uniform = vk::DescriptorType::eUniformBuffer;
    constexpr auto storage = vk::DescriptorType::eStorageBuffer;
    vk::DescriptorSetLayoutBinding bindings[textureCount + 4];
    for (uint32_t i = 0; i < textureCount; ++i)
        bindings[i] = vk::DescriptorSetLayoutBinding{i, type, 1, pixelStages};
    bindings[textureCount] = {textureCount, uniform, 1, pixelStages | vk::ShaderStageFlagBits::eVertex};
    bindings[textureCount + 1] = {textureCount + 1, storage, 1, pixelStages};
    bindings[textureCount + 2] = {textureCount + 2, type, 1, vk::ShaderStageFlagBits::eVertex};
    bindings[textureCount + 3] = {textureCount + 3, type, 1, vk::ShaderStageFlagBits::eFragment};
    sets = gpu.device->createDescriptorSetLayoutUnique({.bindingCount = uint32_t(std::size(bindings)), .pBindings = bindings});
    vk::DescriptorPoolSize sizes[] = {{type, 2 * (textureCount + 2)}, {uniform, 2}, {storage, 2}};
    descriptors = gpu.device->createDescriptorPoolUnique({.maxSets = 2, .poolSizeCount = 3, .pPoolSizes = sizes});
    vk::PushConstantRange constants{vk::ShaderStageFlagBits::eVertex, 0, sizeof(glm::mat4)};
    layout = gpu.device->createPipelineLayoutUnique({.setLayoutCount = 1, .pSetLayouts = &*sets,
        .pushConstantRangeCount = 1, .pPushConstantRanges = &constants});
    shadows = createPipeline(gpu, Pass::Shadows);
    surfaces = createPipeline(gpu, Pass::Surfaces);
    captureProbe = createPipeline(gpu, Pass::Probe);
    meter = createPipeline(gpu, Pass::Meter);
    lighting = createPipeline(gpu, Pass::Lighting);
    dust = createPipeline(gpu, Pass::Dust);
    resolve = createPipeline(gpu, Pass::Resolve, output);

    auto cmd = gpu.allocate();
    cmd.begin({.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
    cmd.copyBuffer(staging.handle, geometry.handle, vk::BufferCopy{0, 0, mesh});
    uploadTexture(cmd, albedo, staging.handle, mesh, tile);
    uploadTexture(cmd, normals, staging.handle, mesh + pixels, tile);
    uploadTexture(cmd, valley, staging.handle, panorama, valleySize);
    transition(cmd, irradiance.handle, irradiance.range, Layout::eUndefined, Layout::eTransferDstOptimal,
               Stage::eNone, {}, Stage::eTransfer, Access::eTransferWrite);
    vk::BufferImageCopy volume{.bufferOffset = mesh + 2*pixels, .imageSubresource = {Aspect::eColor,0,0,1},
                               .imageExtent = {grid.x,grid.y,grid.z}};
    cmd.copyBufferToImage(staging.handle, irradiance.handle, Layout::eTransferDstOptimal, volume);
    transition(cmd, irradiance.handle, irradiance.range, Layout::eTransferDstOptimal, Layout::eShaderReadOnlyOptimal,
               Stage::eTransfer, Access::eTransferWrite, Stage::eVertexShader, Access::eShaderSampledRead);
    vk::MemoryBarrier2 vertices{.srcStageMask = Stage::eTransfer, .srcAccessMask = Access::eTransferWrite,
        .dstStageMask = Stage::eVertexInput, .dstAccessMask = Access::eIndexRead | Access::eVertexAttributeRead};
    cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &vertices});
    cmd.end();
    gpu.queue.submit(vk::SubmitInfo{.commandBufferCount = 1, .pCommandBuffers = &cmd});
    gpu.queue.waitIdle();
    gpu.device->freeCommandBuffers(*gpu.pool, cmd);
}
}
