#include "rays.hpp"
#include "../actors/actors.hpp"
#include "pipeline.hpp"
#include <algorithm>
#include <cstring>
#include <meshoptimizer.h>

namespace venn {
namespace {
using Build = vk::BuildAccelerationStructureFlagBitsKHR;
using Mode = vk::BuildAccelerationStructureModeKHR;
using Type = vk::AccelerationStructureTypeKHR;
constexpr auto building = Stage::eAccelerationStructureBuildKHR;
constexpr auto structureRead = Access::eAccelerationStructureReadKHR, structureWrite = Access::eAccelerationStructureWriteKHR;
constexpr auto reflectionFormat = Format::eR16G16B16A16Sfloat;
constexpr auto mappedWrite = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
constexpr float houseReach = 120, streetReach = 60, castReach = 40; // m até onde cada malha entra no reflexo
constexpr uint32_t blockTriangles = 500'000; // do exterior, construídos por quadro
constexpr uint32_t blockRest = 600;          // quadros que a estrutura de um bloco espera sem uso
constexpr uint32_t bodyRest = 48;            // atualizações de um corpo entre reconstruções
constexpr float slimError = .0015f;          // m que a malha do reflexo pode se afastar da inteira
constexpr std::array slimWeights{.004f,.004f,.004f,.02f,.02f}; // quanto a normal e a UV contam nesse desvio
constexpr uint32_t restStride = 52; // de Actors::vertices(); repetido em deform.comp.slang
constexpr vk::DeviceSize placeAlign = 256;

constexpr vk::DeviceSize aligned(vk::DeviceSize at, vk::DeviceSize step) { return (at+step-1)/step*step; }

// Pose de uma peça do veículo, em linhas.
vk::TransformMatrixKHR transform(const RigPose& pose) {
    const glm::mat3 r = glm::mat3_cast(glm::quat(pose.turn.w,pose.turn.x,pose.turn.y,pose.turn.z));
    vk::TransformMatrixKHR out;
    for (int row = 0; row < 3; ++row) {
        for (int column = 0; column < 3; ++column) out.matrix[row][column] = r[column][row];
        out.matrix[row][3] = pose.at[row];
    }
    return out;
}

vk::TransformMatrixKHR transform(glm::vec2 turn, glm::vec3 position, float scale = 1) {
    // A mesma conta de deformAt em wind.slang.
    vk::TransformMatrixKHR m{};
    m.matrix[0][0] = turn.x*scale; m.matrix[0][2] = -turn.y*scale; m.matrix[0][3] = position.x;
    m.matrix[1][1] = scale;                                        m.matrix[1][3] = position.y;
    m.matrix[2][0] = turn.y*scale; m.matrix[2][2] = turn.x*scale;  m.matrix[2][3] = position.z;
    return m;
}

void barrier(vk::CommandBuffer cmd, vk::PipelineStageFlags2 src, vk::AccessFlags2 written,
             vk::PipelineStageFlags2 dst, vk::AccessFlags2 next) {
    const vk::MemoryBarrier2 memory{.srcStageMask = src, .srcAccessMask = written, .dstStageMask = dst, .dstAccessMask = next};
    cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &memory});
}
}

Rays::Rays(const GPU& gpu, const Scene& scene) : gpu{gpu} {
    call.init(*gpu.instance,vkGetInstanceProcAddr,*gpu.device,vkGetDeviceProcAddr);
    scratchAlign = gpu.physical.getProperties2<vk::PhysicalDeviceProperties2,vk::PhysicalDeviceAccelerationStructurePropertiesKHR>()
        .get<vk::PhysicalDeviceAccelerationStructurePropertiesKHR>().minAccelerationStructureScratchOffsetAlignment;
    using Kind = vk::DescriptorType;
    constexpr auto compute = vk::ShaderStageFlagBits::eCompute;
    const vk::DescriptorSetLayoutBinding bindings[] = {
        {0, Kind::eAccelerationStructureKHR, 1, compute}, {1, Kind::eStorageBuffer, 1, compute},
        {2, Kind::eStorageImage, 1, compute}, {3, Kind::eCombinedImageSampler, 1, vk::ShaderStageFlagBits::eFragment}};
    sets = gpu.device->createDescriptorSetLayoutUnique({.bindingCount = uint32_t(std::size(bindings)), .pBindings = bindings});
    const auto count = uint32_t(targets.size());
    const vk::DescriptorPoolSize sizes[] = {{Kind::eAccelerationStructureKHR,count}, {Kind::eStorageBuffer,count},
                                            {Kind::eStorageImage,count}, {Kind::eCombinedImageSampler,count}};
    pool = gpu.device->createDescriptorPoolUnique({.maxSets = count, .poolSizeCount = uint32_t(std::size(sizes)), .pPoolSizes = sizes});
    for (auto& target : targets)
        target.set = gpu.device->allocateDescriptorSets({.descriptorPool = *pool, .descriptorSetCount = 1, .pSetLayouts = &*sets}).front();
    const vk::DescriptorSetLayout both[] = {*scene.sets,*sets};
    // Igual ao de Scene::layout: assim o conjunto 0 já preso continua valendo.
    const vk::PushConstantRange range{vk::ShaderStageFlagBits::eVertex, 0, sizeof(glm::mat4)+sizeof(Studio::Transform)};
    layout = gpu.device->createPipelineLayoutUnique({.setLayoutCount = 2, .pSetLayouts = both,
        .pushConstantRangeCount = 1, .pPushConstantRanges = &range});
    constexpr auto edge = vk::SamplerAddressMode::eClampToEdge;
    sampler = gpu.device->createSamplerUnique({.addressModeU = edge, .addressModeV = edge});
    reload(scene);

    geometry = address(scene.geometry.handle);
    house.resize(scene.batches.size());
    std::vector<Mesh> meshes;
    std::vector<Shape*> shapes;
    const auto indices = geometry+scene.header.vertices*sizeof(Vertex);
    for (size_t i = 0; i < house.size(); ++i) {
        if (scene.batches[i].glass()) continue;
        const auto& level = scene.levels[i][0];
        meshes.push_back({geometry,indices+level.first*sizeof(uint32_t),scene.header.vertices,level.count});
        shapes.push_back(&house[i]);
    }
    settle(meshes,shapes);
    models(scene);
}

void Rays::reload(const Scene& scene) {
    const auto shader = loadShader(gpu,"rays.comp.spv");
    const vk::ComputePipelineCreateInfo info{.stage = {.stage = vk::ShaderStageFlagBits::eCompute,
        .module = *shader, .pName = "main"}, .layout = *layout};
    trace = gpu.device->createComputePipelineUnique({},info).value;
    lighting = scene.createPipeline(gpu,Pass::LightingRays,Format::eUndefined,*layout);
}

void Rays::resize(vk::Extent2D size) {
    extent = size;
    image.create(gpu,size,reflectionFormat,Usage::eStorage | Usage::eSampled);
    fresh = true;
    for (auto& target : targets) target.described = false;
}

void Rays::models(const Scene& scene) {
    stock.clear();
    if (!scene.models) return;
    const auto base = address(scene.models->handle);
    const auto& studio = scene.studio;
    stock.resize(studio.levels.size());
    std::vector<Mesh> meshes;
    std::vector<Shape*> shapes;
    for (size_t i = 0; i < stock.size(); ++i) {
        const auto& level = studio.levels[i][0];
        meshes.push_back({base,base+studio.vertexBytes+level.first*sizeof(uint32_t),
                          uint32_t(studio.vertexBytes/sizeof(Vertex)),level.count,
                          !studio.glazed[i] && !studio.cutout[i]});
        shapes.push_back(&stock[i]);
    }
    settle(meshes,shapes);
}

Rays::Mesh Rays::blockMesh(const Sectors::Block& block, vk::DeviceAddress base) {
    const auto first = base+block.first*sizeof(Vertex);
    return {first,first+block.vertices*sizeof(Vertex),block.vertices,block.indices,false};
}

void Rays::surround(const Scene& scene, glm::vec3 eye) {
    around.clear();
    if (!scene.sectors.active()) return;
    scene.sectors.near(eye,streetReach,around);
    for (const auto& block : around)
        if (block.chunk >= blocks.size()) {
            blocks.resize(block.chunk+1);
            blockUsed.resize(blocks.size());
        }
}

void Rays::arrive(const Scene& scene, glm::vec3 eye) {
    surround(scene,eye);
    if (around.empty()) return;
    std::vector<Mesh> meshes;
    std::vector<Shape*> shapes;
    const auto base = address(scene.sectors.geometry());
    for (const auto& block : around) {
        if (blocks[block.chunk].address) continue;
        meshes.push_back(blockMesh(block,base));
        shapes.push_back(&blocks[block.chunk]);
        blockUsed[block.chunk] = serial;
    }
    settle(meshes,shapes);
}

void Rays::touch(uint32_t batch, uint32_t count) {
    for (uint32_t i = batch; i < batch+count; ++i)
        if (std::ranges::find(dirty,i) == dirty.end()) dirty.push_back(i);
}

void Rays::renumber(std::span<const int32_t> to) {
    std::vector<Shape> kept;
    std::vector<uint32_t> used;
    for (size_t i = 0; i < blocks.size(); ++i) {
        const int32_t at = i < to.size() ? to[i] : -1;
        if (at < 0) {
            retire(std::move(blocks[i]));
            continue;
        }
        if (size_t(at) >= kept.size()) {
            kept.resize(size_t(at)+1);
            used.resize(kept.size());
        }
        kept[at] = std::move(blocks[i]);
        used[at] = blockUsed[i];
    }
    blocks = std::move(kept);
    blockUsed = std::move(used);
    around.clear();
}

vk::AccelerationStructureGeometryKHR Rays::geometryOf(const Mesh& mesh) {
    vk::AccelerationStructureGeometryKHR out{.geometryType = vk::GeometryTypeKHR::eTriangles,
        .flags = mesh.opaque ? vk::GeometryFlagsKHR(vk::GeometryFlagBitsKHR::eOpaque)
                             : vk::GeometryFlagsKHR(vk::GeometryFlagBitsKHR::eNoDuplicateAnyHitInvocation)};
    out.geometry.triangles = vk::AccelerationStructureGeometryTrianglesDataKHR{.vertexFormat = Format::eR32G32B32Sfloat,
        .vertexData = {mesh.vertices}, .vertexStride = sizeof(Vertex), .maxVertex = mesh.vertexCount-1,
        .indexType = vk::IndexType::eUint32, .indexData = {mesh.indices}};
    return out;
}

vk::AccelerationStructureBuildSizesInfoKHR Rays::sizesOf(const vk::AccelerationStructureBuildGeometryInfoKHR& info,
                                                         std::span<const uint32_t> triangles) const {
    vk::AccelerationStructureBuildSizesInfoKHR out;
    gpu.device->getAccelerationStructureBuildSizesKHR(vk::AccelerationStructureBuildTypeKHR::eDevice,&info,triangles.data(),&out,call);
    return out;
}

Rays::Structure Rays::place(const Buffer& storage, vk::DeviceSize offset, vk::DeviceSize size, Type type) const {
    return gpu.device->createAccelerationStructureKHRUnique({.buffer = storage.handle, .offset = offset, .size = size, .type = type},
                                                            nullptr,call);
}

namespace {
std::shared_ptr<Buffer> storageOf(const GPU& gpu, vk::DeviceSize bytes) {
    auto out = std::make_shared<Buffer>(MemoryKind::Rays);
    out->create(gpu,bytes,vk::BufferUsageFlagBits::eAccelerationStructureStorageKHR | vk::BufferUsageFlagBits::eShaderDeviceAddress);
    return out;
}
std::unique_ptr<Buffer> scratchOf(const GPU& gpu, vk::DeviceSize bytes) {
    auto out = std::make_unique<Buffer>(MemoryKind::Rays);
    out->create(gpu,bytes,vk::BufferUsageFlagBits::eStorageBuffer | vk::BufferUsageFlagBits::eShaderDeviceAddress);
    return out;
}
}

void Rays::settle(std::span<const Mesh> meshes, std::span<Shape*> shapes) {
    constexpr vk::DeviceSize scratchLimit = 32u << 20, roomLimit = 128u << 20;
    constexpr vk::BuildAccelerationStructureFlagsKHR flags = Build::ePreferFastTrace | Build::eAllowCompaction;
    constexpr auto compact = vk::QueryType::eAccelerationStructureCompactedSizeKHR;
    const auto run = [&](auto&& write) {
        auto cmd = gpu.allocate();
        cmd.begin({.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
        write(cmd);
        cmd.end();
        gpu.queue.submit(vk::SubmitInfo{.commandBufferCount = 1, .pCommandBuffers = &cmd});
        gpu.queue.waitIdle();
        gpu.device->freeCommandBuffers(*gpu.pool,cmd);
    };
    for (size_t first = 0; first < meshes.size();) {
        // Um grupo por vez, para o rascunho e as estruturas soltas não somarem centenas de megabytes.
        std::vector<vk::AccelerationStructureGeometryKHR> geometries;
        std::vector<vk::AccelerationStructureBuildGeometryInfoKHR> infos;
        std::vector<vk::AccelerationStructureBuildRangeInfoKHR> ranges;
        std::vector<vk::DeviceSize> places, scratches;
        std::vector<Shape*> chosen;
        vk::DeviceSize room = 0, scratch = 0;
        const size_t begin = first;
        geometries.reserve(meshes.size()-begin); // `infos` guarda ponteiros para dentro dele.
        for (; first < meshes.size(); ++first) {
            const auto& mesh = meshes[first];
            if (!mesh.indexCount) continue;
            geometries.push_back(geometryOf(mesh));
            vk::AccelerationStructureBuildGeometryInfoKHR info{.type = Type::eBottomLevel, .flags = flags, .mode = Mode::eBuild,
                                                               .geometryCount = 1, .pGeometries = &geometries.back()};
            const uint32_t triangles = mesh.indexCount/3;
            const auto sizes = sizesOf(info,{&triangles,1});
            if (!infos.empty() && (room+sizes.accelerationStructureSize > roomLimit || scratch+sizes.buildScratchSize > scratchLimit)) {
                geometries.pop_back();
                break;
            }
            places.push_back(room);
            scratches.push_back(scratch);
            room += aligned(sizes.accelerationStructureSize,placeAlign);
            scratch += aligned(sizes.buildScratchSize,scratchAlign);
            infos.push_back(info);
            ranges.push_back({.primitiveCount = triangles});
            chosen.push_back(shapes[first]);
        }
        if (infos.empty()) return;
        const auto loose = storageOf(gpu,room);
        const auto work = scratchOf(gpu,scratch+scratchAlign);
        const auto origin = aligned(address(work->handle),scratchAlign);
        const auto count = uint32_t(infos.size());
        std::vector<Structure> whole;
        std::vector<vk::AccelerationStructureKHR> handles;
        std::vector<const vk::AccelerationStructureBuildRangeInfoKHR*> pointers;
        for (uint32_t i = 0; i < count; ++i) {
            whole.push_back(place(*loose,places[i],(i+1 < count ? places[i+1] : room)-places[i],Type::eBottomLevel));
            handles.push_back(*whole.back());
            infos[i].dstAccelerationStructure = handles.back();
            infos[i].scratchData.deviceAddress = origin+scratches[i];
            pointers.push_back(&ranges[i]);
        }
        const auto query = gpu.device->createQueryPoolUnique({.queryType = compact, .queryCount = count});
        run([&](vk::CommandBuffer cmd) {
            barrier(cmd,Stage::eTransfer,Access::eTransferWrite,building,Access::eShaderRead);
            cmd.resetQueryPool(*query,0,count);
            cmd.buildAccelerationStructuresKHR(infos,pointers,call);
            barrier(cmd,building,structureWrite,building,structureRead);
            cmd.writeAccelerationStructuresPropertiesKHR(handles,compact,*query,0,call);
        });
        const auto tight = gpu.device->getQueryPoolResults<vk::DeviceSize>(*query,0,count,count*sizeof(vk::DeviceSize),
            sizeof(vk::DeviceSize),vk::QueryResultFlagBits::e64 | vk::QueryResultFlagBits::eWait).value;
        vk::DeviceSize total = 0;
        for (const auto size : tight) total += aligned(size,placeAlign);
        const auto storage = storageOf(gpu,total);
        vk::DeviceSize at = 0;
        run([&](vk::CommandBuffer cmd) {
            for (uint32_t i = 0; i < count; ++i) {
                auto& shape = *chosen[i];
                shape.handle = place(*storage,at,tight[i],Type::eBottomLevel);
                shape.storage = storage;
                shape.size = tight[i];
                shape.address = gpu.device->getAccelerationStructureAddressKHR({.accelerationStructure = *shape.handle},call);
                at += aligned(tight[i],placeAlign);
                cmd.copyAccelerationStructureKHR({.src = handles[i], .dst = *shape.handle,
                                                  .mode = vk::CopyAccelerationStructureModeKHR::eCompact},call);
            }
            barrier(cmd,building,structureWrite,building | Stage::eComputeShader,structureRead);
        });
    }
}

void Rays::retire(Shape&& shape) {
    if (shape.storage) retired.emplace_back(serial,std::move(shape));
    shape = {};
}

void Rays::raise(Shape& shape, std::span<const Mesh> meshes, vk::BuildAccelerationStructureFlagsKHR flags, bool update) {
    auto& job = jobs.emplace_back();
    std::array<uint32_t,3> triangles{};
    const auto count = uint32_t(meshes.size());
    for (uint32_t i = 0; i < count; ++i) {
        job.geometry[i] = geometryOf(meshes[i]);
        triangles[i] = meshes[i].indexCount/3;
        job.ranges[i].primitiveCount = triangles[i];
    }
    // `build` aponta para a geometria quando `jobs` parar de crescer.
    job.info = {.type = Type::eBottomLevel, .flags = flags, .mode = update ? Mode::eUpdate : Mode::eBuild,
                .geometryCount = count, .pGeometries = job.geometry.data()};
    const auto sizes = sizesOf(job.info,{triangles.data(),count});
    if (shape.size < sizes.accelerationStructureSize) {
        retire(std::move(shape));
        shape.size = sizes.accelerationStructureSize;
        shape.storage = storageOf(gpu,shape.size);
        shape.handle = place(*shape.storage,0,shape.size,Type::eBottomLevel);
        shape.address = gpu.device->getAccelerationStructureAddressKHR({.accelerationStructure = *shape.handle},call);
    }
    job.info.dstAccelerationStructure = *shape.handle;
    if (update) job.info.srcAccelerationStructure = *shape.handle;
    job.scratch = update ? sizes.updateScratchSize : sizes.buildScratchSize;
}

void Rays::reserve(Target& target, uint32_t instances, uint32_t pieces) {
    // O quadro anterior deste alvo já terminou: os buffers dele podem ser trocados aqui.
    if (instances > target.instanceLimit) {
        target.instanceLimit = std::max(instances,2*target.instanceLimit);
        target.instances = std::make_unique<Buffer>(MemoryKind::Rays);
        target.instances->create(gpu,target.instanceLimit*sizeof(vk::AccelerationStructureInstanceKHR),
            vk::BufferUsageFlagBits::eAccelerationStructureBuildInputReadOnlyKHR | vk::BufferUsageFlagBits::eShaderDeviceAddress,mappedWrite);
    }
    if (pieces > target.pieceLimit) {
        target.pieceLimit = std::max(pieces,2*target.pieceLimit);
        target.pieces = std::make_unique<Buffer>(MemoryKind::Rays);
        target.pieces->create(gpu,target.pieceLimit*sizeof(Piece),vk::BufferUsageFlagBits::eStorageBuffer,mappedWrite);
        target.described = false;
    }
}

void Rays::put(Target& target, const Shape& shape, const vk::TransformMatrixKHR& place, std::span<const Piece> parts) {
    vk::AccelerationStructureInstanceKHR instance{.transform = place};
    instance.instanceCustomIndex = pieceCount;
    instance.mask = 0xff;
    instance.setFlags(vk::GeometryInstanceFlagBitsKHR::eTriangleFacingCullDisable);
    instance.accelerationStructureReference = shape.address;
    std::memcpy(static_cast<vk::AccelerationStructureInstanceKHR*>(target.instances->mapped)+instanceCount++,&instance,sizeof(instance));
    std::memcpy(static_cast<Piece*>(target.pieces->mapped)+pieceCount,parts.data(),parts.size_bytes());
    pieceCount += uint32_t(parts.size());
}

void Rays::describe(Target& target) const {
    if (target.described) return;
    target.described = true;
    const vk::WriteDescriptorSetAccelerationStructureKHR structure{.accelerationStructureCount = 1, .pAccelerationStructures = &*top.handle};
    const vk::DescriptorBufferInfo pieces{target.pieces->handle,0,VK_WHOLE_SIZE};
    const vk::DescriptorImageInfo picture{*sampler,*image.view,Layout::eGeneral};
    using Kind = vk::DescriptorType;
    const vk::WriteDescriptorSet writes[] = {
        {.pNext = &structure, .dstSet = target.set, .dstBinding = 0, .descriptorCount = 1, .descriptorType = Kind::eAccelerationStructureKHR},
        {.dstSet = target.set, .dstBinding = 1, .descriptorCount = 1, .descriptorType = Kind::eStorageBuffer, .pBufferInfo = &pieces},
        {.dstSet = target.set, .dstBinding = 2, .descriptorCount = 1, .descriptorType = Kind::eStorageImage, .pImageInfo = &picture},
        {.dstSet = target.set, .dstBinding = 3, .descriptorCount = 1, .descriptorType = Kind::eCombinedImageSampler, .pImageInfo = &picture}};
    gpu.device->updateDescriptorSets(writes,{});
}

// Todas as malhas do quadro numa chamada e, depois delas, o topo.
void Rays::build(vk::CommandBuffer cmd, Target& target) {
    vk::AccelerationStructureGeometryKHR instances{.geometryType = vk::GeometryTypeKHR::eInstances};
    instances.geometry.instances = vk::AccelerationStructureGeometryInstancesDataKHR{.data = {address(target.instances->handle)}};
    vk::AccelerationStructureBuildGeometryInfoKHR whole{.type = Type::eTopLevel, .flags = Build::ePreferFastTrace, .mode = Mode::eBuild,
                                                        .geometryCount = 1, .pGeometries = &instances};
    const auto sizes = sizesOf(whole,{&target.instanceLimit,1});
    if (top.size < sizes.accelerationStructureSize) {
        retire(std::move(top));
        top.size = sizes.accelerationStructureSize;
        top.storage = storageOf(gpu,top.size);
        top.handle = place(*top.storage,0,top.size,Type::eTopLevel);
        for (auto& each : targets) each.described = false;
    }
    vk::DeviceSize needed = 0;
    for (const auto& job : jobs) needed += aligned(job.scratch,scratchAlign);
    // O topo só começa depois das malhas: os dois podem usar o mesmo rascunho.
    needed = std::max(needed,sizes.buildScratchSize)+scratchAlign;
    if (scratchSize < needed) {
        if (scratch) {
            Shape spent;
            spent.storage = std::move(scratch);
            retire(std::move(spent));
        }
        scratchSize = needed;
        scratch = scratchOf(gpu,needed);
    }
    const auto origin = aligned(address(scratch->handle),scratchAlign);
    // Vértices deste quadro prontos, e o quadro anterior já sem ler nem escrever as estruturas.
    barrier(cmd,Stage::eTransfer | Stage::eComputeShader | building,
            Access::eTransferWrite | Access::eShaderStorageWrite | structureWrite,
            building | Stage::eComputeShader,Access::eShaderRead | structureRead | structureWrite);
    if (!jobs.empty()) {
        infos.clear();
        pointers.clear();
        auto at = origin;
        for (auto& job : jobs) {
            job.info.pGeometries = job.geometry.data();
            job.info.scratchData.deviceAddress = at;
            at += aligned(job.scratch,scratchAlign);
            infos.push_back(job.info);
            pointers.push_back(job.ranges.data());
        }
        cmd.buildAccelerationStructuresKHR(infos,pointers,call);
        barrier(cmd,building,structureRead | structureWrite,building,structureRead | structureWrite);
    }
    whole.dstAccelerationStructure = *top.handle;
    whole.scratchData.deviceAddress = origin;
    const vk::AccelerationStructureBuildRangeInfoKHR range{.primitiveCount = instanceCount};
    cmd.buildAccelerationStructuresKHR(whole,&range,call);
}

// Reconhece os índices de um corpo e pede a versão leve deles.
Rays::Slim& Rays::slimmed(const Actors& actors, const Deform::Target& posed, size_t i) {
    const auto& body = posed.bodies[i];
    const auto& part = posed.mesh.parts[i];
    const auto all = actors.indices();
    uint64_t print = 0xcbf29ce484222325u;
    for (size_t band = 0; band < WorldMesh::Bands; ++band) {
        print = (print ^ part.count[band])*0x100000001b3u;
        for (const auto index : all.subspan(part.first[band],part.count[band])) print = (print ^ (index-body.target))*0x100000001b3u;
    }
    const auto known = std::ranges::find_if(slims,[&](const auto& s) {
        return s->source == body.source && s->count == body.count && s->print == print; });
    if (known != slims.end()) return **known;
    auto& slim = *slims.emplace_back(std::make_unique<Slim>());
    slim.source = body.source;
    slim.count = body.count;
    slim.print = print;
    std::array<std::vector<uint32_t>,WorldMesh::Bands> whole;
    for (size_t band = 0; band < WorldMesh::Bands; ++band) {
        const auto from = all.subspan(part.first[band],part.count[band]);
        whole[band].resize(from.size());
        std::ranges::transform(from,whole[band].begin(),[&](uint32_t index) { return index-body.target; });
    }
    const auto* from = actors.vertices(body.source);
    std::vector<float> rest(size_t(restStride)/sizeof(float)*body.count); // Posição, normal e UV no começo de cada vértice.
    std::memcpy(rest.data(),from,rest.size()*sizeof(float));
    slim.work = std::jthread([&slim,whole = std::move(whole),rest = std::move(rest)] {
        for (size_t band = 0; band < WorldMesh::Bands; ++band) {
            if (whole[band].empty()) continue;
            const size_t at = slim.indices.size();
            slim.indices.resize(at+whole[band].size());
            const size_t count = meshopt_simplifyWithAttributes(slim.indices.data()+at,whole[band].data(),whole[band].size(),
                rest.data(),slim.count,restStride,rest.data()+3,restStride,slimWeights.data(),slimWeights.size(),nullptr,0,
                slimError,meshopt_SimplifyErrorAbsolute | meshopt_SimplifyPrune,nullptr);
            slim.indices.resize(at+count);
            slim.bands[band] = uint32_t(count);
        }
        slim.ready = true;
    });
    return slim;
}

void Rays::raiseCast(Target& target, const Actors& actors, const Deform::Target& posed, glm::vec3 eye) {
    const auto& mesh = posed.mesh;
    const auto vertices = address(mesh.vertices);
    if (castRevision != posed.revision || worn.size() != posed.bodies.size()) {
        castRevision = posed.revision;
        worn.clear();
        for (size_t i = 0; i < posed.bodies.size(); ++i) worn.push_back(&slimmed(actors,posed,i));
    }
    for (size_t i = 0; i < posed.bodies.size(); ++i) {
        const auto& body = posed.bodies[i];
        const auto& part = mesh.parts[i];
        auto& slim = *worn[i];
        slim.used = serial;
        if (!slim.ready || part.own || part.bounds.distance(eye) > castReach) continue;
        if (!slim.buffer) {
            slim.buffer = std::make_unique<Buffer>(MemoryKind::Rays);
            slim.buffer->create(gpu,std::max<size_t>(slim.indices.size(),1)*sizeof(uint32_t),vk::BufferUsageFlagBits::eIndexBuffer,mappedWrite);
            std::memcpy(slim.buffer->mapped,slim.indices.data(),slim.indices.size()*sizeof(uint32_t));
            check(vmaFlushAllocation(slim.buffer->allocator,slim.buffer->memory,0,VK_WHOLE_SIZE));
            slim.indices = {};
        }
        const auto base = vertices+body.target*sizeof(Vertex);
        auto indices = address(slim.buffer->handle);
        std::array<Mesh,WorldMesh::Bands> meshes;
        std::array<Piece,WorldMesh::Bands> parts;
        size_t count = 0;
        for (size_t band = 0; band < WorldMesh::Bands; ++band) {
            if (!slim.bands[band]) continue;
            meshes[count] = {base,indices,body.count,slim.bands[band],band == WorldMesh::Opaque};
            parts[count++] = {base,indices,Kind::Cast,0};
            indices += slim.bands[band]*sizeof(uint32_t);
        }
        if (!count) continue;
        auto found = std::ranges::find(cast,body.id,&Body::id);
        if (found == cast.end()) found = cast.emplace(cast.end());
        auto& mine = *found;
        // Só a posição mudou: ajustar custa menos do que reconstruir, mas a estrutura piora aos poucos.
        const bool update = mine.slim == &slim && mine.age < bodyRest;
        mine.age = update ? mine.age+1 : uint32_t(i*7%bodyRest);
        mine.id = body.id;
        mine.slim = &slim;
        mine.used = serial;
        raise(mine.shape,{meshes.data(),count},Build::ePreferFastTrace | Build::eAllowUpdate,update);
        put(target,mine.shape,transform({1,0},{}),{parts.data(),count});
    }
}

void Rays::record(vk::CommandBuffer cmd, const Scene& scene, const View& view, const Actors* actors, const Deform::Target* posed,
                  vk::DescriptorSet materials, uint32_t now) {
    serial = now;
    std::erase_if(retired,[&](const auto& item) { return serial-item.first >= targets.size(); });
    auto& target = targets[serial%targets.size()];
    jobs.clear();
    instanceCount = pieceCount = 0;
    const auto indices = geometry+scene.header.vertices*sizeof(Vertex);
    const auto meshOf = [&](size_t batch) {
        const auto& level = scene.levels[batch][0];
        return Mesh{geometry,indices+level.first*sizeof(uint32_t),scene.header.vertices,level.count};
    };
    for (const auto i : dirty) {
        const auto mesh = meshOf(i);
        if (!scene.batches[i].glass() && mesh.indexCount) raise(house[i],{&mesh,1},Build::ePreferFastBuild);
    }
    dirty.clear();

    surround(scene,view.eye);
    vk::DeviceAddress street = 0;
    if (scene.sectors.active()) {
        street = address(scene.sectors.geometry());
        uint32_t budget = blockTriangles;
        for (const auto& block : around) {
            blockUsed[block.chunk] = serial;
            if (blocks[block.chunk].address || block.indices/3 > budget) continue;
            budget -= block.indices/3;
            const auto mesh = blockMesh(block,street);
            raise(blocks[block.chunk],{&mesh,1},Build::ePreferFastTrace);
        }
        if (serial%64 == 0)
            for (size_t i = 0; i < blocks.size(); ++i)
                if (blocks[i].address && serial-blockUsed[i] > blockRest) retire(std::move(blocks[i]));
    }

    if (serial%64 == 0) {
        for (auto& body : cast) if (serial-body.used > bodyRest) retire(std::move(body.shape));
        std::erase_if(cast,[&](const auto& body) { return serial-body.used > bodyRest; });
        // Quem saiu de cena há muito: nenhum quadro em voo ainda lê os índices.
        std::erase_if(slims,[&](const auto& slim) { return slim->ready && serial-slim->used > blockRest; });
    }
    const size_t bodies = actors && posed ? posed->bodies.size() : 0;
    reserve(target,uint32_t(scene.batches.size()+scene.studio.instances.size()+around.size()+bodies+2),
            uint32_t(scene.batches.size()+scene.studio.instances.size()+around.size()+3*bodies+2));
    const auto still = transform({1,0},{});
    for (size_t i = 0; i < scene.batches.size(); ++i) {
        const auto& batch = scene.batches[i];
        if (batch.skipped() || !house[i].address || scene.bounds[i].distance(view.eye) > houseReach) continue;
        const auto mesh = meshOf(i);
        const Piece piece{mesh.vertices,mesh.indices,Kind::House,0};
        // Além das portas e dos dois móveis, `motion` marca o tecido, que entra em repouso.
        const bool moves = batch.motion && batch.motion <= scene.header.doors+2;
        const auto pose = moves ? view.motion[batch.motion-1] : glm::vec4(1,0,0,0);
        put(target,house[i],batch.rigged() ? transform(scene.rig[batch.motion-rigSlot]) :
            moves ? transform({pose.x,pose.y},{pose.z,0,pose.w}) : still,{&piece,1});
    }
    if (scene.models && !stock.empty()) {
        const auto base = address(scene.models->handle);
        for (const auto& item : scene.studio.instances) {
            if (item.hidden || item.transform.positionScale.w <= 0 || !stock[item.model].address ||
                item.bounds.distance(view.eye) > houseReach) continue;
            const Piece piece{base,base+scene.studio.vertexBytes+scene.studio.levels[item.model][0].first*sizeof(uint32_t),Kind::Model,0};
            put(target,stock[item.model],transform(item.transform.rotation,item.transform.positionScale,item.transform.positionScale.w),{&piece,1});
        }
    }
    for (const auto& block : around) {
        if (!blocks[block.chunk].address) continue;
        const auto mesh = blockMesh(block,street);
        const Piece piece{mesh.vertices,mesh.indices,Kind::Street,0};
        put(target,blocks[block.chunk],still,{&piece,1});
    }
    if (bodies) raiseCast(target,*actors,*posed,view.eye);
    const auto loose = [&](Shape& shape, const WorldMesh* mesh, bool again) {
        if (!mesh || mesh->parts.empty()) return;
        uint32_t count = 0;
        for (const auto n : mesh->parts.front().count) count += n;
        if (!count) return;
        const auto base = address(mesh->vertices);
        const Mesh all{base,address(mesh->buffer.handle)+mesh->offset,uint32_t(mesh->offset/sizeof(Vertex)),count};
        if (again) raise(shape,{&all,1},Build::ePreferFastBuild);
        const Piece piece{all.vertices,all.indices,Kind::Loose,0};
        put(target,shape,still,{&piece,1});
    };
    loose(debris,scene.worldMeshes[1],true);
    loose(remnants,scene.worldMeshes[2],broken);
    broken = false;

    for (const auto* buffer : {target.instances.get(),target.pieces.get()})
        check(vmaFlushAllocation(buffer->allocator,buffer->memory,0,VK_WHOLE_SIZE));
    build(cmd,target);
    describe(target);
    if (fresh) {
        fresh = false;
        transition(cmd,image.handle,image.range,Layout::eUndefined,Layout::eGeneral,Stage::eNone,{},
                   Stage::eComputeShader,Access::eShaderStorageWrite);
    }
    // O G-buffer, as sombras e a sonda saem dos passes delas para o fragmento; daqui seguem para a computação.
    barrier(cmd,building | depthStages | Stage::eColorAttachmentOutput | Stage::eFragmentShader | Stage::eTransfer | Stage::eComputeShader,
            structureWrite | Access::eDepthStencilAttachmentWrite | Access::eColorAttachmentWrite | Access::eTransferWrite |
            Access::eShaderStorageWrite,
            Stage::eComputeShader,structureRead | Access::eShaderSampledRead | Access::eShaderStorageRead | Access::eShaderStorageWrite);
    cmd.bindPipeline(vk::PipelineBindPoint::eCompute,*trace);
    cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute,*layout,0,{materials,target.set},{});
    cmd.dispatch((extent.width+7)/8,(extent.height+7)/8,1);
    barrier(cmd,Stage::eComputeShader,Access::eShaderStorageWrite,Stage::eFragmentShader,Access::eShaderSampledRead);
}

void Rays::light(vk::CommandBuffer cmd, uint32_t now) const {
    cmd.bindPipeline(vk::PipelineBindPoint::eGraphics,*lighting);
    cmd.bindDescriptorSets(vk::PipelineBindPoint::eGraphics,*layout,1,targets[now%targets.size()].set,{});
}
}
