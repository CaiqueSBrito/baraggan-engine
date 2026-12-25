// Luz indireta na placa de vídeo, com consultas de raio do Vulkan. Mesmos dados e resultado de bake_daylight.
#define VULKAN_HPP_NO_STRUCT_CONSTRUCTORS
#include "daylight.hpp"
#include "daylight.comp.h"
#include <vulkan/vulkan.hpp>
#include <glm/glm.hpp>
#include <glm/packing.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <exception>
#include <memory>
#include <numeric>
#include <stdexcept>
#include <string_view>

namespace {
using glm::vec3;
using venn::Vertex;
using Usage = vk::BufferUsageFlagBits;
using Property = vk::MemoryPropertyFlagBits;

// Leiautes escalares de daylight.comp.slang.
struct Point {
    vec3 position;
    uint32_t reflectance;
    vec3 normal;
    uint32_t place;
};
static_assert(sizeof(Point) == 32);
struct Result {
    uint32_t day, dusk, night, lamp, open;
};
struct House {
    vec3 corner;
    uint32_t at, depth, firstPane, panes;
};
struct Work {
    uint32_t first, end;
    glm::uvec3 grid;
    uint32_t houses, indoorLamps, streetLamps;
    vec3 sun[3];
};
constexpr uint32_t group = 64, lightBytes = 24;
constexpr int samples = 64, rays = 256;

struct Device {
    vk::UniqueInstance instance;
    vk::PhysicalDevice physical;
    uint32_t family = 0;
    vk::UniqueDevice handle;
    vk::detail::DispatchLoaderDynamic call;
    vk::Queue queue;
    vk::UniqueCommandPool pool;
    vk::CommandBuffer cmd;
    vk::UniqueFence fence;

    Device() {
        vk::ApplicationInfo app{.apiVersion = VK_API_VERSION_1_3};
        instance = vk::createInstanceUnique({.pApplicationInfo = &app});
        const char* extensions[]{VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME,VK_KHR_RAY_QUERY_EXTENSION_NAME,
                                 VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME};
        for (auto candidate : instance->enumeratePhysicalDevices()) {
            const auto properties = candidate.getProperties();
            // Um Vulkan por software seria mais lento que o Embree.
            if (properties.apiVersion < VK_API_VERSION_1_3 || properties.deviceType == vk::PhysicalDeviceType::eCpu) continue;
            const auto offered = candidate.enumerateDeviceExtensionProperties();
            if (!std::ranges::all_of(extensions,[&](std::string_view name) {
                    return std::ranges::any_of(offered,[&](auto& e) { return name == e.extensionName.data(); }); })) continue;
            const auto features = candidate.getFeatures2<vk::PhysicalDeviceFeatures2,vk::PhysicalDeviceRayQueryFeaturesKHR,
                vk::PhysicalDeviceAccelerationStructureFeaturesKHR,vk::PhysicalDeviceVulkan12Features>();
            const auto& core = features.get<vk::PhysicalDeviceVulkan12Features>();
            if (!features.get<vk::PhysicalDeviceRayQueryFeaturesKHR>().rayQuery || !core.bufferDeviceAddress ||
                !core.scalarBlockLayout || !features.get<vk::PhysicalDeviceAccelerationStructureFeaturesKHR>().accelerationStructure)
                continue;
            physical = candidate;
            if (properties.deviceType == vk::PhysicalDeviceType::eDiscreteGpu) break;
        }
        if (!physical) throw std::runtime_error("nenhuma placa com consulta de raios");
        // Uma fila só de computação divide a placa com o editor sem segurar os quadros dele.
        const auto families = physical.getQueueFamilyProperties();
        int best = -1;
        for (uint32_t i = 0; i < families.size(); ++i) {
            if (!(families[i].queueFlags & vk::QueueFlagBits::eCompute)) continue;
            const int score = !(families[i].queueFlags & vk::QueueFlagBits::eGraphics);
            if (score > best) best = score, family = i;
        }
        const float priority = 0;
        vk::DeviceQueueCreateInfo queues{.queueFamilyIndex = family,.queueCount = 1,.pQueuePriorities = &priority};
        vk::PhysicalDeviceRayQueryFeaturesKHR query{.rayQuery = true};
        vk::PhysicalDeviceAccelerationStructureFeaturesKHR structures{.pNext = &query,.accelerationStructure = true};
        vk::PhysicalDeviceVulkan12Features core{.pNext = &structures,.scalarBlockLayout = true,.bufferDeviceAddress = true};
        handle = physical.createDeviceUnique({.pNext = &core,.queueCreateInfoCount = 1,.pQueueCreateInfos = &queues,
            .enabledExtensionCount = uint32_t(std::size(extensions)),.ppEnabledExtensionNames = extensions});
        call.init(*instance,vkGetInstanceProcAddr,*handle,vkGetDeviceProcAddr);
        queue = handle->getQueue(family,0);
        pool = handle->createCommandPoolUnique({.flags = vk::CommandPoolCreateFlagBits::eResetCommandBuffer,.queueFamilyIndex = family});
        cmd = handle->allocateCommandBuffers({.commandPool = *pool,.commandBufferCount = 1}).front();
        fence = handle->createFenceUnique({});
    }

    // Grava, envia e espera; o que veio antes fica visível.
    template<class Record> void run(Record&& record) {
        cmd.begin(vk::CommandBufferBeginInfo{.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
        vk::MemoryBarrier before{.srcAccessMask = vk::AccessFlagBits::eMemoryWrite,
                                 .dstAccessMask = vk::AccessFlagBits::eMemoryRead | vk::AccessFlagBits::eMemoryWrite};
        const auto all = vk::PipelineStageFlagBits::eAllCommands;
        cmd.pipelineBarrier(all,all,{},before,{},{});
        record(cmd);
        vk::MemoryBarrier after{.srcAccessMask = vk::AccessFlagBits::eMemoryWrite,.dstAccessMask = vk::AccessFlagBits::eHostRead};
        cmd.pipelineBarrier(all,vk::PipelineStageFlagBits::eHost,{},after,{},{});
        cmd.end();
        queue.submit(vk::SubmitInfo{.commandBufferCount = 1,.pCommandBuffers = &cmd},*fence);
        if (handle->waitForFences(*fence,true,~0ull) != vk::Result::eSuccess) throw std::runtime_error("a placa não respondeu");
        handle->resetFences(*fence);
    }
};

struct Buffer {
    vk::UniqueDeviceMemory memory; // Solta depois do buffer.
    vk::UniqueBuffer handle;
    vk::DeviceSize size = 0;
    void* mapped = nullptr;

    Buffer() = default;
    Buffer(const Device& device, vk::DeviceSize bytes, vk::BufferUsageFlags usage, vk::MemoryPropertyFlags wanted = Property::eDeviceLocal) {
        size = std::max<vk::DeviceSize>(bytes,16);
        handle = device.handle->createBufferUnique({.size = size,.usage = usage});
        const auto needs = device.handle->getBufferMemoryRequirements(*handle);
        const auto types = device.physical.getMemoryProperties();
        vk::MemoryAllocateFlagsInfo address{.flags = vk::MemoryAllocateFlagBits::eDeviceAddress};
        const auto reserve = [&](vk::MemoryPropertyFlags flags) {
            uint32_t type = 0;
            while (type < types.memoryTypeCount && !((needs.memoryTypeBits >> type & 1) &&
                   (types.memoryTypes[type].propertyFlags & flags) == flags)) ++type;
            if (type == types.memoryTypeCount) throw std::runtime_error("falta um tipo de memória na placa");
            memory = device.handle->allocateMemoryUnique({.pNext = usage & Usage::eShaderDeviceAddress ? &address : nullptr,
                                                          .allocationSize = needs.size,.memoryTypeIndex = type});
        };
        try {
            reserve(wanted);
        } catch (const vk::OutOfDeviceMemoryError&) {
            // Com a placa cheia, a RAM serve: é mais lenta para ela, mas ainda bem mais rápida que a CPU.
            if (wanted != Property::eDeviceLocal) throw;
            reserve(Property::eHostVisible);
        }
        device.handle->bindBufferMemory(*handle,*memory,0);
        if (wanted & Property::eHostVisible) mapped = device.handle->mapMemory(*memory,0,VK_WHOLE_SIZE);
    }
    vk::DeviceAddress address(const Device& device) const { return device.handle->getBufferAddress({.buffer = *handle}); }
};

// Passagem entre a RAM e a placa em blocos, para não duplicar centenas de megabytes na RAM.
struct Ferry {
    static constexpr size_t bytes = 64u << 20;
    Device& device;
    Buffer block;
    explicit Ferry(Device& device) : device(device),
        block(device,bytes,Usage::eTransferSrc | Usage::eTransferDst,
              Property::eHostVisible | Property::eHostCoherent | Property::eHostCached) {}

    // `fill(destino, primeiro, quantidade)` escreve um trecho.
    template<class T, class Fill> void send(const Buffer& to, size_t count, Fill&& fill) {
        constexpr size_t most = bytes/sizeof(T);
        for (size_t first = 0; first < count; first += most) {
            const size_t some = std::min(most,count-first);
            fill(static_cast<T*>(block.mapped),first,some);
            device.run([&](vk::CommandBuffer cmd) {
                cmd.copyBuffer(*block.handle,*to.handle,vk::BufferCopy{0,first*sizeof(T),some*sizeof(T)});
            });
        }
    }
    template<class T> void send(const Buffer& to, std::span<const T> data) {
        send<T>(to,data.size(),[&](T* at, size_t first, size_t some) { std::memcpy(at,data.data()+first,some*sizeof(T)); });
    }
    template<class T, class Take> void receive(const Buffer& from, size_t count, Take&& take) {
        constexpr size_t most = bytes/sizeof(T);
        for (size_t first = 0; first < count; first += most) {
            const size_t some = std::min(most,count-first);
            device.run([&](vk::CommandBuffer cmd) {
                cmd.copyBuffer(*from.handle,*block.handle,vk::BufferCopy{first*sizeof(T),0,some*sizeof(T)});
            });
            take(static_cast<const T*>(block.mapped),first,some);
        }
    }
};

struct Structure {
    Buffer storage;
    vk::UniqueHandle<vk::AccelerationStructureKHR,vk::detail::DispatchLoaderDynamic> handle;

    void build(Device& device, vk::AccelerationStructureTypeKHR type, const vk::AccelerationStructureGeometryKHR& geometry, uint32_t count) {
        vk::AccelerationStructureBuildGeometryInfoKHR info{.type = type,
            .flags = vk::BuildAccelerationStructureFlagBitsKHR::ePreferFastTrace |
                     vk::BuildAccelerationStructureFlagBitsKHR::eAllowCompaction,
            .mode = vk::BuildAccelerationStructureModeKHR::eBuild,.geometryCount = 1,.pGeometries = &geometry};
        const auto sizes = device.handle->getAccelerationStructureBuildSizesKHR(
            vk::AccelerationStructureBuildTypeKHR::eDevice,info,count,device.call);
        create(device,type,sizes.accelerationStructureSize);
        const auto limits = device.physical.getProperties2<vk::PhysicalDeviceProperties2,vk::PhysicalDeviceAccelerationStructurePropertiesKHR>()
            .get<vk::PhysicalDeviceAccelerationStructurePropertiesKHR>();
        const vk::DeviceSize align = limits.minAccelerationStructureScratchOffsetAlignment;
        const auto compact = vk::QueryType::eAccelerationStructureCompactedSizeKHR;
        const auto query = device.handle->createQueryPoolUnique({.queryType = compact,.queryCount = 1});
        {
            Buffer scratch(device,sizes.buildScratchSize+align,Usage::eStorageBuffer | Usage::eShaderDeviceAddress);
            info.dstAccelerationStructure = *handle;
            info.scratchData.deviceAddress = (scratch.address(device)+align-1)/align*align;
            const vk::AccelerationStructureBuildRangeInfoKHR range{.primitiveCount = count};
            device.run([&](vk::CommandBuffer cmd) {
                cmd.resetQueryPool(*query,0,1);
                cmd.buildAccelerationStructuresKHR(info,&range,device.call);
                const vk::MemoryBarrier built{.srcAccessMask = vk::AccessFlagBits::eAccelerationStructureWriteKHR,
                                              .dstAccessMask = vk::AccessFlagBits::eAccelerationStructureReadKHR};
                const auto stage = vk::PipelineStageFlagBits::eAccelerationStructureBuildKHR;
                cmd.pipelineBarrier(stage,stage,{},built,{},{});
                cmd.writeAccelerationStructuresPropertiesKHR(*handle,compact,*query,0,device.call);
            });
        }
        // A estrutura é a maior reserva do cálculo, e a placa costuma estar dividida com o editor.
        const auto tight = device.handle->getQueryPoolResult<vk::DeviceSize>(*query,0,1,sizeof(vk::DeviceSize),
            vk::QueryResultFlagBits::e64 | vk::QueryResultFlagBits::eWait).value;
        Structure whole = std::move(*this);
        create(device,type,tight);
        device.run([&](vk::CommandBuffer cmd) {
            cmd.copyAccelerationStructureKHR({.src = *whole.handle,.dst = *handle,.mode = vk::CopyAccelerationStructureModeKHR::eCompact},device.call);
        });
    }

    void create(Device& device, vk::AccelerationStructureTypeKHR type, vk::DeviceSize size) {
        storage = Buffer(device,size,Usage::eAccelerationStructureStorageKHR | Usage::eShaderDeviceAddress);
        handle = device.handle->createAccelerationStructureKHRUnique({.buffer = *storage.handle,.size = size,.type = type},nullptr,device.call);
    }
};

uint32_t packRoot(vec3 reflectance) {
    const glm::uvec3 q(glm::round(glm::sqrt(glm::clamp(reflectance,0.f,1.f))*1023.f));
    return q.x | q.y << 10 | q.z << 20;
}

void solve(Vertex* vertices, uint32_t count, uint32_t yard, const uint32_t* indices, uint32_t triangles,
           std::span<const Pane> windows, const vec3* towardSun, std::span<const Lamp> lamps, uint32_t posts,
           const vec3* reflectance, glm::uvec3 grid, uint32_t* field, std::span<const Volume> volumes,
           const uint8_t* vertexMask, const uint8_t* cellMask, void (*progress)(float)) {
    if (volumes.size() > 255) throw std::runtime_error("casas demais para um cálculo só");
    Device device;
    Ferry ferry(device);
    const auto store = Usage::eStorageBuffer | Usage::eTransferDst;
    const auto input = store | Usage::eShaderDeviceAddress | Usage::eAccelerationStructureBuildInputReadOnlyKHR;

    Buffer points(device,size_t(count)*sizeof(Point),input);
    ferry.send<Point>(points,count,[&](Point* to, size_t first, size_t some) {
        #pragma omp parallel for schedule(static)
        for (size_t k = 0; k < some; ++k) {
            const auto& v = vertices[first+k];
            const auto home = std::ranges::find_if(volumes,[&](const Volume& at) { return at.holds(v.position); });
            to[k] = {v.position,packRoot(reflectance[first+k]),v.normal,
                     (home == volumes.end() ? 0u : uint32_t(home-volumes.begin())+1) | (v.layer == 1) << 8 | (first+k >= yard) << 9};
        }
    });
    Buffer faces(device,size_t(triangles)*3*sizeof(uint32_t),input);
    ferry.send(faces,std::span(indices,size_t(triangles)*3));

    std::vector<House> houses;
    std::vector<Pane> panes;
    const auto glass = glassOf(volumes,windows);
    for (size_t i = 0; i < volumes.size(); ++i) {
        const auto& at = volumes[i];
        houses.push_back({{at.left,0.f,at.front},at.at,at.depth,uint32_t(panes.size()),uint32_t(glass[i].size())});
        panes.insert(panes.end(),glass[i].begin(),glass[i].end());
    }
    std::vector<vec3> directions;
    for (int i = 0; i < samples; ++i) directions.push_back(hemisphere(i,samples));
    for (int i = 0; i < rays; ++i) directions.push_back(sphere(i,rays));
    const auto table = [&]<class T>(std::span<const T> data) {
        Buffer buffer(device,data.size_bytes(),store);
        ferry.send(buffer,data);
        return buffer;
    };
    const auto paneTable = table(std::span<const Pane>(panes)), lampTable = table(lamps);
    const auto houseTable = table(std::span<const House>(houses)), directionTable = table(std::span<const vec3>(directions));

    Structure bottom, top;
    {
        vk::AccelerationStructureGeometryKHR mesh{.geometryType = vk::GeometryTypeKHR::eTriangles,.flags = vk::GeometryFlagBitsKHR::eOpaque};
        mesh.geometry.triangles = vk::AccelerationStructureGeometryTrianglesDataKHR{.vertexFormat = vk::Format::eR32G32B32Sfloat,
            .vertexData = {points.address(device)},.vertexStride = sizeof(Point),.maxVertex = count-1,
            .indexType = vk::IndexType::eUint32,.indexData = {faces.address(device)}};
        bottom.build(device,vk::AccelerationStructureTypeKHR::eBottomLevel,mesh,triangles);
        vk::AccelerationStructureInstanceKHR place{.mask = 0xff};
        for (int i = 0; i < 3; ++i) place.transform.matrix[i][i] = 1.f;
        place.accelerationStructureReference = device.handle->getAccelerationStructureAddressKHR(
            {.accelerationStructure = *bottom.handle},device.call);
        Buffer instance(device,sizeof place,input);
        ferry.send(instance,std::span<const vk::AccelerationStructureInstanceKHR>(&place,1));
        vk::AccelerationStructureGeometryKHR whole{.geometryType = vk::GeometryTypeKHR::eInstances,.flags = vk::GeometryFlagBitsKHR::eOpaque};
        whole.geometry.instances = vk::AccelerationStructureGeometryInstancesDataKHR{.data = {instance.address(device)}};
        top.build(device,vk::AccelerationStructureTypeKHR::eTopLevel,whole,1);
    }

    const uint32_t cells = grid.x*grid.y*grid.z;
    const Buffer light[2]{{device,size_t(count)*lightBytes,Usage::eStorageBuffer},{device,size_t(count)*lightBytes,Usage::eStorageBuffer}};
    const auto output = Usage::eStorageBuffer | Usage::eTransferSrc;
    const Buffer results(device,size_t(count)*sizeof(Result),output), volume(device,size_t(cells)*24*sizeof(uint32_t),output);

    std::array<vk::DescriptorSetLayoutBinding,11> bindings;
    for (uint32_t i = 0; i < bindings.size(); ++i)
        bindings[i] = {.binding = i,.descriptorType = i ? vk::DescriptorType::eStorageBuffer : vk::DescriptorType::eAccelerationStructureKHR,
                       .descriptorCount = 1,.stageFlags = vk::ShaderStageFlagBits::eCompute};
    const auto setLayout = device.handle->createDescriptorSetLayoutUnique({.bindingCount = uint32_t(bindings.size()),.pBindings = bindings.data()});
    const vk::DescriptorPoolSize sizes[]{{vk::DescriptorType::eStorageBuffer,20},{vk::DescriptorType::eAccelerationStructureKHR,2}};
    const auto descriptors = device.handle->createDescriptorPoolUnique({.maxSets = 2,.poolSizeCount = 2,.pPoolSizes = sizes});
    const vk::DescriptorSetLayout twice[]{*setLayout,*setLayout};
    const auto sets = device.handle->allocateDescriptorSets({.descriptorPool = *descriptors,.descriptorSetCount = 2,.pSetLayouts = twice});
    for (int i = 0; i < 2; ++i) {
        const Buffer* bound[]{nullptr,&faces,&points,&light[1-i],&light[i],&results,&paneTable,&houseTable,&lampTable,&directionTable,&volume};
        std::array<vk::DescriptorBufferInfo,11> infos;
        std::array<vk::WriteDescriptorSet,11> writes;
        const vk::WriteDescriptorSetAccelerationStructureKHR structure{.accelerationStructureCount = 1,.pAccelerationStructures = &*top.handle};
        for (uint32_t b = 0; b < writes.size(); ++b) {
            writes[b] = {.dstSet = sets[i],.dstBinding = b,.descriptorCount = 1,.descriptorType = bindings[b].descriptorType};
            if (!b) writes[b].pNext = &structure;
            else {
                infos[b] = vk::DescriptorBufferInfo{.buffer = *bound[b]->handle,.range = VK_WHOLE_SIZE};
                writes[b].pBufferInfo = &infos[b];
            }
        }
        device.handle->updateDescriptorSets(writes,{});
    }
    const vk::PushConstantRange constants{vk::ShaderStageFlagBits::eCompute,0,sizeof(Work)};
    const auto layout = device.handle->createPipelineLayoutUnique({.setLayoutCount = 1,.pSetLayouts = &*setLayout,
                                                                   .pushConstantRangeCount = 1,.pPushConstantRanges = &constants});
    const auto code = device.handle->createShaderModuleUnique({.codeSize = sizeof daylightCode,.pCode = daylightCode});

    Work work{.grid = grid,.houses = uint32_t(houses.size()),.indoorLamps = uint32_t(lamps.size())-posts,.streetLamps = posts};
    for (int k = 0; k < 3; ++k) work.sun[k] = glm::normalize(towardSun[k]);
    // Lotes que se ajustam a uns 40 ms: nenhum prende a placa a ponto de travar a janela.
    float done = .05f;
    const auto pass = [&](const char* entry, int set, uint32_t total, float share) {
        const auto pipeline = device.handle->createComputePipelineUnique({},
            {.stage = {.stage = vk::ShaderStageFlagBits::eCompute,.module = *code,.pName = entry},.layout = *layout}).value;
        uint32_t some = 256*group;
        for (uint32_t first = 0; first < total; first = work.end) {
            work.first = first;
            work.end = std::min(total,first+some);
            const auto start = std::chrono::steady_clock::now();
            device.run([&](vk::CommandBuffer cmd) {
                cmd.bindPipeline(vk::PipelineBindPoint::eCompute,*pipeline);
                cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute,*layout,0,sets[set],{});
                cmd.pushConstants<Work>(*layout,vk::ShaderStageFlagBits::eCompute,0,work);
                cmd.dispatch((work.end-first+group-1)/group,1,1);
            });
            const std::chrono::duration<float> spent = std::chrono::steady_clock::now()-start;
            const float pace = std::clamp(.04f/std::max(spent.count(),1e-4f),.25f,2.f);
            some = std::clamp(uint32_t(float(some)*pace)/group,16u,65535u)*group;
            if (progress) progress(done+share*float(work.end)/float(total));
        }
        done += share;
    };
    pass("direct",0,count,.4f);
    pass("bounce",1,count,.13f);
    pass("bounce",0,count,.13f);
    pass("receive",1,count,.13f);
    pass("cell",1,cells,.1f);

    const auto buried = std::make_unique<uint8_t[]>(count);
    ferry.receive<Result>(results,count,[&](const Result* from, size_t first, size_t some) {
        #pragma omp parallel for schedule(static)
        for (size_t k = 0; k < some; ++k) {
            const size_t i = first+k;
            buried[i] = from[k].lamp >> 24 != 0;
            if (vertexMask && !vertexMask[i]) continue;
            auto& v = vertices[i];
            const auto open = glm::unpackHalf2x16(from[k].open);
            v.sky = open.x;
            v.occlusion *= open.y;
            v.day = from[k].day;
            v.dusk = from[k].dusk;
            v.night = from[k].night;
            v.lamp = from[k].lamp & 0xffffff;
        }
    });
    unbury(vertices,count,indices,triangles,buried.get(),vertexMask);
    ferry.receive<uint32_t>(volume,size_t(cells)*24,[&](const uint32_t* from, size_t first, size_t some) {
        for (size_t k = 0; k < some; ++k)
            if (!cellMask || cellMask[(first+k)%cells]) field[first+k] = from[k];
    });
    if (progress) progress(1.f);
}
}

// Assinatura de bake_daylight; aqui não há rodadas, e `group` não é usado. Devolve 1 se a placa não puder calcular.
// Nada é escrito antes do fim do cálculo, então quem chama ainda pode recorrer à CPU.
extern "C" int trace_daylight(Vertex* vertices, uint32_t count, uint32_t yard,
                              const uint8_t*, uint32_t, const uint32_t* indices, uint32_t triangles,
                              const Pane* windows, uint32_t panes, const vec3* towardSun,
                              const Lamp* lamp, uint32_t lamps, uint32_t posts, const vec3* reflectance,
                              const glm::uvec3* grid, uint32_t* field, const Volume* places, uint32_t placeCount,
                              const uint8_t* vertexMask, const uint8_t* cellMask, void (*progress)(float)) {
    try {
        solve(vertices,count,yard,indices,triangles,{windows,panes},towardSun,{lamp,lamps+posts},posts,reflectance,
              *grid,field,{places,placeCount},vertexMask,cellMask,progress);
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr,"Luz na placa de vídeo: %s. O cálculo segue na CPU.\n",error.what());
        return 1;
    }
}
