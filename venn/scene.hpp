#pragma once

#include "gpu.hpp"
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
    glm::vec3 eye, target, lamp, sun;
    float fov;
};
// Disposição std140 de light.glsl; cada quadro em voo possui sua cópia.
struct Uniforms {
    glm::mat4 viewProjection, inverseVP, previousVP, sunVP, flashVP;
    glm::vec4 eyeExposure, lamp, sun, beam;
    glm::vec4 effects, screen, projection, air;
};
static_assert(std::endian::native == std::endian::little);
static_assert(sizeof(Header) == 76 && sizeof(Uniforms) == 448);
enum class Pass { Shadows, Surfaces, Lighting, Dust, Resolve };
constexpr auto hdrFormat = Format::eB10G11R11UfloatPack32;
constexpr auto materialFormat = Format::eR8G8B8A8Unorm;
constexpr auto historyFormat = Format::eR16G16B16A16Sfloat;
constexpr uint32_t textureCount = 11;
constexpr vk::Extent2D lampSize{768, 768}, beamSize{1536, 1536};
constexpr vk::Extent2D shadowSize{2048, 2048};
constexpr auto stages = vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eFragment;
constexpr auto depthStages = Stage::eEarlyFragmentTests | Stage::eLateFragmentTests;

inline void viewport(vk::CommandBuffer cmd, vk::Extent2D extent) {
    cmd.setViewport(0, vk::Viewport{0, 0, float(extent.width), float(extent.height), 0, 1});
    cmd.setScissor(0, vk::Rect2D{{0, 0}, extent});
}

inline void uploadTexture(vk::CommandBuffer cmd, const Image& image, vk::Buffer staging,
                          uint64_t offset, uint32_t side) {
    const auto layers = image.range.layerCount;
    transition(cmd, image.handle, image.range, Layout::eUndefined, Layout::eTransferDstOptimal,
               Stage::eNone, {}, Stage::eTransfer, Access::eTransferWrite);
    vk::BufferImageCopy region{.bufferOffset = offset, .imageSubresource = {Aspect::eColor, 0, 0, layers},
                                .imageExtent = {side, side, 1}};
    cmd.copyBufferToImage(staging, image.handle, Layout::eTransferDstOptimal, region);
    int size = int(side);
    for (uint32_t i = 0; i < image.range.levelCount; ++i) {
        vk::ImageSubresourceRange mip{Aspect::eColor, i, 1, 0, layers};
        transition(cmd, image.handle, mip, Layout::eTransferDstOptimal, Layout::eTransferSrcOptimal,
                   Stage::eTransfer, Access::eTransferWrite, Stage::eTransfer, Access::eTransferRead);
        if (size > 1) {
            vk::ImageBlit blit{.srcSubresource = {Aspect::eColor, i, 0, layers},
                               .dstSubresource = {Aspect::eColor, i + 1, 0, layers}};
            blit.srcOffsets[1] = vk::Offset3D{size, size, 1};
            size /= 2;
            blit.dstOffsets[1] = vk::Offset3D{size, size, 1};
            cmd.blitImage(image.handle, Layout::eTransferSrcOptimal, image.handle,
                          Layout::eTransferDstOptimal, blit, vk::Filter::eLinear);
        }
    }
    transition(cmd, image.handle, image.range, Layout::eTransferSrcOptimal, Layout::eShaderReadOnlyOptimal,
               Stage::eTransfer, Access::eTransferRead | Access::eTransferWrite,
               Stage::eFragmentShader, Access::eShaderSampledRead);
}

struct Scene {
    Header header{};
    Buffer geometry;
    Image albedo, normals, shadow, lampShadow;
    std::array<vk::UniqueImageView, 6> lampFaces;
    glm::mat4 sunVP, lampProjection;
    float cachedBulb = 0;
    vk::UniqueSampler surfaceSampler, depthSampler, pointSampler, linearSampler;
    vk::UniqueDescriptorSetLayout sets;
    vk::UniqueDescriptorPool descriptors;
    vk::UniquePipelineLayout layout;
    vk::UniquePipeline shadows, surfaces, lighting, dust, resolve;
    fs::path base;

    void bindGeometry(vk::CommandBuffer cmd) const {
        cmd.bindVertexBuffers(0, vk::Buffer(geometry.handle), vk::DeviceSize(0));
        cmd.bindIndexBuffer(geometry.handle, header.vertices * sizeof(Vertex), vk::IndexType::eUint32);
    }

    void cast(vk::CommandBuffer cmd, vk::ImageView face, vk::Extent2D size, const glm::mat4& vp) const {
        vk::RenderingAttachmentInfo depth{.imageView = face, .imageLayout = Layout::eDepthStencilAttachmentOptimal,
            .loadOp = vk::AttachmentLoadOp::eClear, .storeOp = vk::AttachmentStoreOp::eStore,
            .clearValue = vk::ClearDepthStencilValue{1.f, 0}};
        cmd.beginRendering({.renderArea = {{0,0}, size}, .layerCount = 1, .pDepthAttachment = &depth});
        viewport(cmd, size);
        cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, *shadows);
        bindGeometry(cmd);
        cmd.pushConstants(*layout, vk::ShaderStageFlagBits::eVertex, 0, sizeof(vp), &vp);
        cmd.drawIndexed(header.opaqueIndices, 1, 0, 0, 0);
        cmd.endRendering();
    }

    // O cubo é compartilhado: esperar leituras do quadro anterior antes de mover a lâmpada.
    void castLamp(vk::CommandBuffer cmd, float offset) {
        constexpr glm::vec3 directions[] = {{1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1}};
        constexpr glm::vec3 up[] = {{0,-1,0},{0,-1,0},{0,0,1},{0,0,-1},{0,-1,0},{0,-1,0}};
        cachedBulb = offset;
        auto center = header.lamp + glm::vec3(0,offset,0);
        transition(cmd, lampShadow.handle, lampShadow.range, Layout::eUndefined, Layout::eDepthStencilAttachmentOptimal,
                   Stage::eFragmentShader, Access::eShaderSampledRead, depthStages, Access::eDepthStencilAttachmentWrite);
        for (size_t i = 0; i < lampFaces.size(); ++i)
            cast(cmd, *lampFaces[i], lampSize, lampProjection * glm::lookAt(center, center + directions[i], up[i]));
        transition(cmd, lampShadow.handle, lampShadow.range, Layout::eDepthStencilAttachmentOptimal,
                   Layout::eShaderReadOnlyOptimal, depthStages, Access::eDepthStencilAttachmentWrite,
                   Stage::eFragmentShader, Access::eShaderSampledRead);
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
        std::string_view(header.magic, 4) != "VIG2" || !header.vertices || !header.indices || header.indices % 3 ||
        !header.opaqueIndices || header.opaqueIndices > header.indices || header.opaqueIndices % 3 ||
        header.layers < 2 || header.layers > 32 || !std::has_single_bit(header.side) || header.side > 2048 ||
        !(header.fov > 0 && header.fov < 180))
        throw std::runtime_error("Cabeçalho de sala.vig ausente ou inválido");
    const size_t mesh = header.vertices * sizeof(Vertex) + header.indices * sizeof(uint32_t);
    const size_t pixels = size_t(header.side) * header.side * header.layers * 4;
    const size_t total = mesh + 2 * pixels;
    if (bytes != std::streamoff(sizeof(header) + total)) throw std::runtime_error("Tamanho inválido de sala.vig");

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
    shadow.create(gpu, shadowSize, depthFormat, Usage::eDepthStencilAttachment | Usage::eSampled);
    lampShadow.create(gpu, lampSize, depthFormat, Usage::eDepthStencilAttachment | Usage::eSampled, 1, 6, true);
    for (uint32_t i = 0; i < lampFaces.size(); ++i)
        lampFaces[i] = gpu.device->createImageViewUnique({.image = lampShadow.handle,
            .viewType = vk::ImageViewType::e2D, .format = depthFormat, .subresourceRange = {Aspect::eDepth,0,1,i,1}});
    // A cúpula de tecido (raio 37,4 cm) transmite luz; não é um oclusor opaco.
    lampProjection = glm::perspective(glm::radians(90.f), 1.f, .42f, 12.f);
    header.sun = glm::normalize(header.sun);
    const auto center = glm::vec3(0,1.42f,2.66f);
    sunVP = glm::ortho(-4.25f,4.25f,-3.f,3.f,0.f,16.f) *
            glm::lookAt(center + header.sun * 8.f, center, glm::vec3(0,1,0));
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
    constexpr auto type = vk::DescriptorType::eCombinedImageSampler;
    constexpr auto uniform = vk::DescriptorType::eUniformBuffer;
    vk::DescriptorSetLayoutBinding bindings[textureCount + 1];
    for (uint32_t i = 0; i < textureCount; ++i)
        bindings[i] = vk::DescriptorSetLayoutBinding{i, type, 1, vk::ShaderStageFlagBits::eFragment};
    bindings[textureCount] = {textureCount, uniform, 1, stages};
    sets = gpu.device->createDescriptorSetLayoutUnique({.bindingCount = textureCount + 1, .pBindings = bindings});
    vk::DescriptorPoolSize sizes[] = {{type, 2 * textureCount}, {uniform, 2}};
    descriptors = gpu.device->createDescriptorPoolUnique({.maxSets = 2, .poolSizeCount = 2, .pPoolSizes = sizes});
    vk::PushConstantRange constants{vk::ShaderStageFlagBits::eVertex, 0, sizeof(glm::mat4)};
    layout = gpu.device->createPipelineLayoutUnique({.setLayoutCount = 1, .pSetLayouts = &*sets,
        .pushConstantRangeCount = 1, .pPushConstantRanges = &constants});
    shadows = createPipeline(gpu, Pass::Shadows);
    surfaces = createPipeline(gpu, Pass::Surfaces);
    lighting = createPipeline(gpu, Pass::Lighting);
    dust = createPipeline(gpu, Pass::Dust);
    resolve = createPipeline(gpu, Pass::Resolve, output);

    auto cmd = gpu.allocate();
    cmd.begin({.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
    cmd.copyBuffer(staging.handle, geometry.handle, vk::BufferCopy{0, 0, mesh});
    uploadTexture(cmd, albedo, staging.handle, mesh, header.side);
    uploadTexture(cmd, normals, staging.handle, mesh + pixels, header.side);
    vk::MemoryBarrier2 vertices{.srcStageMask = Stage::eTransfer, .srcAccessMask = Access::eTransferWrite,
        .dstStageMask = Stage::eVertexInput, .dstAccessMask = Access::eIndexRead | Access::eVertexAttributeRead};
    cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &vertices});
    // A sala e o sol são fixos: gerar a sombra só ao carregar, nunca por quadro.
    transition(cmd, shadow.handle, shadow.range, Layout::eUndefined, Layout::eDepthStencilAttachmentOptimal,
               Stage::eNone, {}, depthStages, Access::eDepthStencilAttachmentWrite);
    cast(cmd, *shadow.view, shadowSize, sunVP);
    transition(cmd, shadow.handle, shadow.range, Layout::eDepthStencilAttachmentOptimal, Layout::eShaderReadOnlyOptimal,
               depthStages, Access::eDepthStencilAttachmentWrite, Stage::eFragmentShader, Access::eShaderSampledRead);
    castLamp(cmd, 0);
    cmd.end();
    gpu.queue.submit(vk::SubmitInfo{.commandBufferCount = 1, .pCommandBuffers = &cmd});
    gpu.queue.waitIdle();
    gpu.device->freeCommandBuffers(*gpu.pool, cmd);
}
}
