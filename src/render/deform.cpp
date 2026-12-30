#include "deform.hpp"
#include "../actors/actors.hpp"
#include <algorithm>
#include <bit>
#include <cstring>
#include <span>
#include <vector>

namespace venn {
namespace {
constexpr auto mappedWrite = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
constexpr uint32_t groupSize = 64;
constexpr size_t batch = 16; // Camadas por envio: limita a memória de passagem.
constexpr uint32_t step = 8; // As imagens crescem de tantas em tantas camadas.

void submit(const GPU& gpu, auto&& record) {
    auto cmd = gpu.allocate();
    cmd.begin({.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
    record(cmd);
    cmd.end();
    gpu.queue.submit(vk::SubmitInfo{.commandBufferCount = 1, .pCommandBuffers = &cmd});
    gpu.queue.waitIdle();
    gpu.device->freeCommandBuffers(*gpu.pool, cmd);
}
}

Deform::Deform(const GPU& gpu) {
    vk::DescriptorSetLayoutBinding bindings[3];
    for (uint32_t i = 0; i < 3; ++i)
        bindings[i] = {i, vk::DescriptorType::eStorageBuffer, 1, vk::ShaderStageFlagBits::eCompute};
    setLayout = gpu.device->createDescriptorSetLayoutUnique({.bindingCount = 3, .pBindings = bindings});
    vk::PushConstantRange push{vk::ShaderStageFlagBits::eCompute, 0, sizeof(Deformation)};
    layout = gpu.device->createPipelineLayoutUnique({.setLayoutCount = 1, .pSetLayouts = &*setLayout,
        .pushConstantRangeCount = 1, .pPushConstantRanges = &push});
    reload(gpu);
}

bool Deform::current(const Actors& actors) const { return seen == actors.residency(); }

void Deform::sync(const GPU& gpu, const Actors& actors) {
    const auto fresh = actors.freshLayers(seen);
    const size_t mesh = actors.meshBytes(), layer = Actors::layerBytes(); // Uma camada é um múltiplo de 16, como o BC7 pede.
    Buffer staging{MemoryKind::Upload};
    const size_t size = std::max(mesh, std::min(fresh.size(), batch)*layer);
    staging.create(gpu, size, vk::BufferUsageFlagBits::eTransferSrc, mappedWrite);
    auto* const mapped = static_cast<std::byte*>(staging.mapped);

    actors.readMeshes({mapped, mesh});
    check(vmaFlushAllocation(staging.allocator, staging.memory, 0, mesh));
    rest = std::make_unique<Buffer>(MemoryKind::CharacterGeometry);
    rest->create(gpu, mesh, vk::BufferUsageFlagBits::eStorageBuffer | vk::BufferUsageFlagBits::eTransferDst);
    submit(gpu, [&](vk::CommandBuffer cmd) {
        cmd.copyBuffer(staging.handle, rest->handle, vk::BufferCopy{0, 0, mesh});
        vk::MemoryBarrier2 ready{.srcStageMask = Stage::eTransfer, .srcAccessMask = Access::eTransferWrite,
            .dstStageMask = Stage::eComputeShader, .dstAccessMask = Access::eShaderStorageRead};
        cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &ready});
    });

    constexpr vk::Extent2D side{Actors::textureSide, Actors::textureSide};
    if (const uint32_t layers = actors.textureLayers(); layers > room) {
        const uint32_t next = (layers + step - 1)/step*step;
        const uint32_t mips = std::bit_width(Actors::textureSide);
        constexpr auto usage = Usage::eSampled | Usage::eTransferDst | Usage::eTransferSrc;
        // As camadas que já estavam na GPU passam para a imagem maior sem voltar ao disco.
        const auto grow = [&](std::unique_ptr<Image>& image, Format format) {
            auto larger = std::make_unique<Image>(MemoryKind::CharacterTextures);
            larger->create(gpu, side, format, usage, mips, next, false, 1, true);
            submit(gpu, [&](vk::CommandBuffer cmd) {
                transition(cmd, larger->handle, larger->range, Layout::eUndefined, Layout::eTransferDstOptimal,
                           Stage::eTransfer, {}, Stage::eTransfer, Access::eTransferWrite);
                if (image) {
                    transition(cmd, image->handle, image->range, Layout::eShaderReadOnlyOptimal, Layout::eTransferSrcOptimal,
                               Stage::eFragmentShader, Access::eShaderSampledRead, Stage::eTransfer, Access::eTransferRead);
                    std::vector<vk::ImageCopy> levels;
                    for (uint32_t i = 0; i < mips; ++i) {
                        const vk::ImageSubresourceLayers level{Aspect::eColor, i, 0, room};
                        levels.push_back({.srcSubresource = level, .dstSubresource = level,
                                          .extent = {std::max(side.width>>i,1u), std::max(side.height>>i,1u), 1}});
                    }
                    cmd.copyImage(image->handle, Layout::eTransferSrcOptimal, larger->handle, Layout::eTransferDstOptimal, levels);
                }
                transition(cmd, larger->handle, larger->range, Layout::eTransferDstOptimal, Layout::eShaderReadOnlyOptimal,
                           Stage::eTransfer, Access::eTransferWrite, Stage::eFragmentShader, Access::eShaderSampledRead);
            });
            image = std::move(larger);
        };
        grow(color, Format::eBc7SrgbBlock);
        grow(normal, Format::eBc7UnormBlock);
        room = next;
    }
    for (size_t first = 0; first < fresh.size(); first += batch) {
        const auto some = std::span{fresh}.subspan(first, std::min(batch, fresh.size() - first));
        for (size_t i = 0; i < some.size(); ++i) actors.readLayer(some[i], {mapped + i*layer, layer});
        check(vmaFlushAllocation(staging.allocator, staging.memory, 0, some.size()*layer));
        submit(gpu, [&](vk::CommandBuffer cmd) {
            for (size_t i = 0; i < some.size(); ++i) {
                uploadBlocks(cmd, *color, staging.handle, i*layer, side, some[i], 1);
                uploadBlocks(cmd, *normal, staging.handle, i*layer + layer/2, side, some[i], 1);
            }
        });
    }
    seen = actors.residency();
}

void Deform::reload(const GPU& gpu) {
    auto shader = loadShader(gpu, "deform.comp.spv");
    vk::ComputePipelineCreateInfo info{.stage = {.stage = vk::ShaderStageFlagBits::eCompute,
        .module = *shader, .pName = "main"}, .layout = *layout};
    pipeline = gpu.device->createComputePipelineUnique({}, info).value;
}

void Deform::record(const GPU& gpu, vk::CommandBuffer cmd, const Actors& actors, Target& target, glm::vec3 base) const {
    const auto bodies = actors.bodies();
    auto& mesh = target.mesh;
    mesh.parts.clear();
    target.bodies.clear();
    if (bodies.empty()) return;
    for (const auto& body : bodies) {
        mesh.parts.push_back({{}, body.bands, body.bounds, body.unseen, body.own});
        mesh.parts.back().bounds.center += base;
        target.bodies.push_back({body.id, body.deformation.source, body.deformation.count, body.deformation.target});
    }
    const auto indices = actors.indices();
    if (mesh.order() != indices.size()) throw std::runtime_error("Índices dos personagens incompatíveis");

    const auto palette = actors.palette();
    const bool grow = palette.size() > target.joints;
    if (!target.pool) {
        target.posed.create(gpu, actors.maxVertices()*sizeof(Vertex),
                            vk::BufferUsageFlagBits::eStorageBuffer | vk::BufferUsageFlagBits::eVertexBuffer);
        mesh.vertices = target.posed.handle;
        mesh.buffer.create(gpu, actors.maxIndices()*sizeof(uint32_t), vk::BufferUsageFlagBits::eIndexBuffer, mappedWrite);
        vk::DescriptorPoolSize size{vk::DescriptorType::eStorageBuffer, 3};
        target.pool = gpu.device->createDescriptorPoolUnique({.maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &size});
        target.set = gpu.device->allocateDescriptorSets({.descriptorPool = *target.pool,
            .descriptorSetCount = 1, .pSetLayouts = &*setLayout}).front();
    }
    if (grow) {
        target.joints = std::max(palette.size(), 2*target.joints);
        target.palette = std::make_unique<Buffer>(MemoryKind::CharacterGeometry);
        target.palette->create(gpu, target.joints*sizeof(palette[0]), vk::BufferUsageFlagBits::eStorageBuffer, mappedWrite);
        const vk::DescriptorBufferInfo buffers[] = {{rest->handle, 0, VK_WHOLE_SIZE},
            {target.palette->handle, 0, VK_WHOLE_SIZE}, {target.posed.handle, 0, VK_WHOLE_SIZE}};
        gpu.device->updateDescriptorSets(vk::WriteDescriptorSet{.dstSet = target.set, .dstBinding = 0,
            .descriptorCount = 3, .descriptorType = vk::DescriptorType::eStorageBuffer, .pBufferInfo = buffers}, {});
    }
    std::memcpy(target.palette->mapped, palette.data(), palette.size_bytes());
    check(vmaFlushAllocation(target.palette->allocator, target.palette->memory, 0, palette.size_bytes()));
    if (target.revision != actors.indexRevision()) {
        std::memcpy(mesh.buffer.mapped, indices.data(), indices.size_bytes());
        check(vmaFlushAllocation(mesh.buffer.allocator, mesh.buffer.memory, 0, indices.size_bytes()));
        target.revision = actors.indexRevision();
    }

    // O quadro seguinte a este alvo também o lê, para saber de onde cada corpo veio.
    vk::MemoryBarrier2 read{.srcStageMask = Stage::eVertexInput, .srcAccessMask = Access::eVertexAttributeRead,
        .dstStageMask = Stage::eComputeShader, .dstAccessMask = Access::eShaderStorageWrite};
    cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &read});
    cmd.bindPipeline(vk::PipelineBindPoint::eCompute, *pipeline);
    cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute, *layout, 0, target.set, {});
    for (const auto& body : bodies) {
        auto deformation = body.deformation;
        deformation.origin += base;
        cmd.pushConstants(*layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(Deformation), &deformation);
        cmd.dispatch((body.deformation.count + groupSize - 1)/groupSize, 1, 1);
    }
    vk::MemoryBarrier2 ready{.srcStageMask = Stage::eComputeShader, .srcAccessMask = Access::eShaderStorageWrite,
        .dstStageMask = Stage::eVertexInput, .dstAccessMask = Access::eVertexAttributeRead};
    cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &ready});
}
}
