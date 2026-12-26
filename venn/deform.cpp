#include "deform.hpp"
#include "actors.hpp"

namespace venn {
namespace {
constexpr auto mappedWrite = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
constexpr uint32_t groupSize = 64;
}

Deform::Deform(const GPU& gpu, const Actors& actors) {
    vk::DescriptorSetLayoutBinding bindings[3];
    for (uint32_t i = 0; i < 3; ++i)
        bindings[i] = {i, vk::DescriptorType::eStorageBuffer, 1, vk::ShaderStageFlagBits::eCompute};
    setLayout = gpu.device->createDescriptorSetLayoutUnique({.bindingCount = 3, .pBindings = bindings});
    vk::PushConstantRange push{vk::ShaderStageFlagBits::eCompute, 0, sizeof(Deformation)};
    layout = gpu.device->createPipelineLayoutUnique({.setLayoutCount = 1, .pSetLayouts = &*setLayout,
        .pushConstantRangeCount = 1, .pPushConstantRanges = &push});
    reload(gpu);

    const auto source = actors.meshes();
    const size_t blocks = (source.size_bytes() + 15) & ~size_t(15); // Os blocos BC7 pedem múltiplos de 16.
    const size_t textures = actors.textureBytes();
    Buffer staging{MemoryKind::Upload};
    staging.create(gpu, blocks + textures, vk::BufferUsageFlagBits::eTransferSrc, mappedWrite);
    std::memcpy(staging.mapped, source.data(), source.size_bytes());
    if (textures) actors.readTextures({static_cast<std::byte*>(staging.mapped) + blocks, textures});
    check(vmaFlushAllocation(staging.allocator, staging.memory, 0, blocks + textures));
    rest.create(gpu, source.size_bytes(),
                vk::BufferUsageFlagBits::eStorageBuffer | vk::BufferUsageFlagBits::eTransferDst);
    auto cmd = gpu.allocate();
    cmd.begin({.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
    cmd.copyBuffer(staging.handle, rest.handle, vk::BufferCopy{0, 0, source.size_bytes()});
    vk::MemoryBarrier2 ready{.srcStageMask = Stage::eTransfer, .srcAccessMask = Access::eTransferWrite,
        .dstStageMask = Stage::eComputeShader, .dstAccessMask = Access::eShaderStorageRead};
    cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &ready});
    if (const auto layers = actors.textureLayers()) {
        constexpr vk::Extent2D side{Actors::textureSide, Actors::textureSide};
        constexpr auto usage = Usage::eSampled | Usage::eTransferDst;
        const uint32_t mips = std::bit_width(Actors::textureSide);
        color.create(gpu, side, Format::eBc7SrgbBlock, usage, mips, layers, false, 1, true);
        normal.create(gpu, side, Format::eBc7UnormBlock, usage, mips, layers, false, 1, true);
        uploadBlocks(cmd, color, staging.handle, blocks, side, 0, layers);
        uploadBlocks(cmd, normal, staging.handle, blocks + textures/2, side, 0, layers);
    }
    cmd.end();
    gpu.queue.submit(vk::SubmitInfo{.commandBufferCount = 1, .pCommandBuffers = &cmd});
    gpu.queue.waitIdle();
    gpu.device->freeCommandBuffers(*gpu.pool, cmd);
}

void Deform::reload(const GPU& gpu) {
    auto shader = loadShader(gpu, "deform.comp.spv");
    vk::ComputePipelineCreateInfo info{.stage = {.stage = vk::ShaderStageFlagBits::eCompute,
        .module = *shader, .pName = "main"}, .layout = *layout};
    pipeline = gpu.device->createComputePipelineUnique({}, info).value;
}

void Deform::record(const GPU& gpu, vk::CommandBuffer cmd, const Actors& actors, Target& target) const {
    const auto bodies = actors.bodies();
    auto& mesh = target.mesh;
    mesh.parts.clear();
    target.bodies.clear();
    if (bodies.empty()) return;
    for (const auto& body : bodies) {
        mesh.parts.push_back({{}, body.bands, body.bounds, body.unseen});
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
        const vk::DescriptorBufferInfo buffers[] = {{rest.handle, 0, VK_WHOLE_SIZE},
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
        cmd.pushConstants(*layout, vk::ShaderStageFlagBits::eCompute, 0, sizeof(Deformation), &body.deformation);
        cmd.dispatch((body.deformation.count + groupSize - 1)/groupSize, 1, 1);
    }
    vk::MemoryBarrier2 ready{.srcStageMask = Stage::eComputeShader, .srcAccessMask = Access::eShaderStorageWrite,
        .dstStageMask = Stage::eVertexInput, .dstAccessMask = Access::eVertexAttributeRead};
    cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &ready});
}
}
