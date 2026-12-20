#pragma once

#include "gpu.hpp"
#include <glm/glm.hpp>
#include <bit>
#include <filesystem>
#include <fstream>

namespace venn {
namespace fs = std::filesystem;

struct Header {
    char magic[4];
    uint32_t vertices, indices, layers, side;
    glm::vec3 eye, target, lamp, sun;
    float fov;
};
struct Vertex {
    glm::vec3 position, normal;
    glm::vec2 uv, material;
};
struct Push {
    glm::mat4 viewProjection;
    glm::vec4 eyeExposure, lamp, sun, beam;
};
static_assert(std::endian::native == std::endian::little);
static_assert(sizeof(Header) == 72 && sizeof(Vertex) == 40 && sizeof(Push) == 128);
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
    Image albedo, normals, shadow;
    vk::UniqueSampler surfaceSampler, depthSampler;
    vk::UniqueDescriptorSetLayout sets;
    vk::UniqueDescriptorPool descriptors;
    vk::DescriptorSet material;
    vk::UniquePipelineLayout layout;
    vk::UniquePipeline pipeline;
    fs::path base;

    void bind(vk::CommandBuffer cmd, vk::Pipeline pass, const Push& push) const {
        cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, pass);
        cmd.bindVertexBuffers(0, vk::Buffer(geometry.handle), vk::DeviceSize(0));
        cmd.bindIndexBuffer(geometry.handle, header.vertices * sizeof(Vertex), vk::IndexType::eUint32);
        cmd.pushConstants(*layout, stages, 0, sizeof(push), &push);
    }

    void load(const GPU& gpu, Format output);
    vk::UniquePipeline createPipeline(const GPU& gpu, Format output) const;
};

inline void Scene::load(const GPU& gpu, Format output) {
    base = SDL_GetBasePath();
    std::ifstream file(base / "sala.vig", std::ios::binary | std::ios::ate);
    auto bytes = file.tellg();
    file.seekg(0);
    if (!file.read(reinterpret_cast<char*>(&header), sizeof(header)) ||
        std::string_view(header.magic, 4) != "VIG1" || !header.vertices || !header.indices || header.indices % 3 ||
        header.layers < 2 || header.layers > 24 || !std::has_single_bit(header.side) || header.side > 2048 ||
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
    surfaceSampler = gpu.device->createSamplerUnique({.magFilter = vk::Filter::eLinear, .minFilter = vk::Filter::eLinear,
        .mipmapMode = vk::SamplerMipmapMode::eLinear, .anisotropyEnable = gpu.anisotropy,
        .maxAnisotropy = std::min(8.f, gpu.properties.limits.maxSamplerAnisotropy), .maxLod = float(levels)});
    constexpr auto clamp = vk::SamplerAddressMode::eClampToBorder;
    depthSampler = gpu.device->createSamplerUnique({.magFilter = vk::Filter::eLinear, .minFilter = vk::Filter::eLinear,
        .addressModeU = clamp, .addressModeV = clamp, .addressModeW = clamp,
        .compareEnable = true, .compareOp = vk::CompareOp::eLessOrEqual, .borderColor = vk::BorderColor::eFloatOpaqueWhite});
    constexpr auto type = vk::DescriptorType::eCombinedImageSampler;
    vk::DescriptorSetLayoutBinding bindings[3];
    for (uint32_t i = 0; i < 3; ++i)
        bindings[i] = vk::DescriptorSetLayoutBinding{i, type, 1, vk::ShaderStageFlagBits::eFragment};
    sets = gpu.device->createDescriptorSetLayoutUnique({.bindingCount = 3, .pBindings = bindings});
    vk::DescriptorPoolSize size{type, 3};
    descriptors = gpu.device->createDescriptorPoolUnique({.maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &size});
    material = gpu.device->allocateDescriptorSets({.descriptorPool = *descriptors, .descriptorSetCount = 1,
                                                   .pSetLayouts = &*sets}).front();
    vk::DescriptorImageInfo images[] = {{*surfaceSampler, *albedo.view, Layout::eShaderReadOnlyOptimal},
        {*surfaceSampler, *normals.view, Layout::eShaderReadOnlyOptimal}, {*depthSampler, *shadow.view, Layout::eShaderReadOnlyOptimal}};
    vk::WriteDescriptorSet write{.dstSet = material, .descriptorCount = 3, .descriptorType = type, .pImageInfo = images};
    gpu.device->updateDescriptorSets(write, {});
    vk::PushConstantRange constants{stages, 0, sizeof(Push)};
    layout = gpu.device->createPipelineLayoutUnique({.setLayoutCount = 1, .pSetLayouts = &*sets,
        .pushConstantRangeCount = 1, .pPushConstantRanges = &constants});
    pipeline = createPipeline(gpu, output);
    auto sunPass = createPipeline(gpu, Format::eUndefined);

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
    vk::RenderingAttachmentInfo depth{.imageView = *shadow.view, .imageLayout = Layout::eDepthStencilAttachmentOptimal,
        .loadOp = vk::AttachmentLoadOp::eClear, .storeOp = vk::AttachmentStoreOp::eStore,
        .clearValue = vk::ClearDepthStencilValue{1.f, 0}};
    cmd.beginRendering({.renderArea = {{0,0}, shadowSize}, .layerCount = 1, .pDepthAttachment = &depth});
    viewport(cmd, shadowSize);
    bind(cmd, *sunPass, Push{.sun = glm::vec4(glm::normalize(header.sun), 1)});
    cmd.drawIndexed(header.indices, 1, 0, 0, 0);
    cmd.endRendering();
    transition(cmd, shadow.handle, shadow.range, Layout::eDepthStencilAttachmentOptimal, Layout::eShaderReadOnlyOptimal,
               depthStages, Access::eDepthStencilAttachmentWrite, Stage::eFragmentShader, Access::eShaderSampledRead);
    cmd.end();
    gpu.queue.submit(vk::SubmitInfo{.commandBufferCount = 1, .pCommandBuffers = &cmd});
    gpu.queue.waitIdle();
    gpu.device->freeCommandBuffers(*gpu.pool, cmd);
}
}
