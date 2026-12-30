#pragma once

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <vulkan/vulkan.hpp>
#include <vk_mem_alloc.h>
#include "memory.hpp"
#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace venn {
// Extensões pedidas pela reconstrução opcional; vazias quando ela não existe nesta máquina.
std::vector<std::string> upscaleInstanceExtensions();
std::vector<std::string> upscaleDeviceExtensions(vk::Instance instance, vk::PhysicalDevice physical);
inline void check(VkResult result) {
    if (result != VK_SUCCESS)
        throw std::runtime_error("Vulkan: " + vk::to_string(vk::Result(result)));
}

struct GPU {
    vk::UniqueInstance instance;
    vk::UniqueSurfaceKHR surface; // Nula sem tela: janela criada sem SDL_WINDOW_VULKAN.
    vk::PhysicalDevice physical;
    vk::PhysicalDeviceProperties properties;
    uint32_t family{}, timestampBits{};
    bool budget{}, anisotropy{}, upscaling{}, rays{}; // rays: consulta de raios (VK_KHR_ray_query) utilizável.
    vk::UniqueDevice device;
    vk::Queue queue;
    mutable MemoryLedger memory; // Precisa sobreviver ao alocador, que ainda avisa ao soltar blocos.
    std::unique_ptr<VmaAllocator_T, decltype(&vmaDestroyAllocator)> allocator{nullptr, vmaDestroyAllocator};
    vk::UniqueCommandPool pool;

    GPU(SDL_Window* window, bool validation) {
        const bool presents = SDL_GetWindowFlags(window) & SDL_WINDOW_VULKAN;
        uint32_t count = 0;
        const char* const* extensions = nullptr;
        if (presents && !(extensions = SDL_Vulkan_GetInstanceExtensions(&count)))
            throw std::runtime_error(SDL_GetError());
        const char* layer = "VK_LAYER_KHRONOS_validation";
        std::vector<const char*> wanted(extensions, extensions + count);
        const auto extra = upscaleInstanceExtensions();
        if (!extra.empty()) {
            const auto offered = vk::enumerateInstanceExtensionProperties();
            for (const auto& name : extra)
                if (std::ranges::any_of(offered, [&](auto& ext) { return name == ext.extensionName.data(); }) &&
                    std::ranges::none_of(wanted, [&](const char* used) { return name == used; }))
                    wanted.push_back(name.c_str());
        }
        vk::ApplicationInfo app{.pApplicationName = SDL_GetWindowTitle(window), .pEngineName = "Baraggan Engine",
                                .apiVersion = VK_API_VERSION_1_3};
        instance = vk::createInstanceUnique({.pApplicationInfo = &app,
            .enabledLayerCount = validation ? 1u : 0u, .ppEnabledLayerNames = &layer,
            .enabledExtensionCount = uint32_t(wanted.size()), .ppEnabledExtensionNames = wanted.data()});
        if (presents) {
            VkSurfaceKHR raw;
            if (!SDL_Vulkan_CreateSurface(window, *instance, nullptr, &raw))
                throw std::runtime_error(SDL_GetError());
            surface = vk::UniqueSurfaceKHR(raw, {*instance});
        }

        int best = -1;
        std::vector<std::string> needs;
        for (auto candidate : instance->enumeratePhysicalDevices()) {
            auto props = candidate.getProperties();
            if (props.apiVersion < VK_API_VERSION_1_3) continue;
            auto features = candidate.getFeatures2<vk::PhysicalDeviceFeatures2, vk::PhysicalDeviceVulkan12Features,
                                                   vk::PhysicalDeviceVulkan13Features>();
            const auto& core = features.get<vk::PhysicalDeviceVulkan13Features>();
            if (!core.dynamicRendering || !core.synchronization2 ||
                !features.get<vk::PhysicalDeviceFeatures2>().features.textureCompressionBC ||
                !features.get<vk::PhysicalDeviceFeatures2>().features.imageCubeArray) continue;
            const auto supported = candidate.enumerateDeviceExtensionProperties();
            auto has = [&](std::string_view name) {
                return std::ranges::any_of(supported, [&](auto& ext) { return name == ext.extensionName.data(); });
            };
            if (presents && !has(VK_KHR_SWAPCHAIN_EXTENSION_NAME)) continue;
            int score = props.deviceType == vk::PhysicalDeviceType::eDiscreteGpu ? 2 :
                        props.deviceType == vk::PhysicalDeviceType::eIntegratedGpu ? 1 : 0;
            if (score <= best) continue;
            // Consulta de raios exige as três extensões e os dois recursos; sem eles, a placa segue como hoje.
            bool offersRays = has(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME) && has(VK_KHR_RAY_QUERY_EXTENSION_NAME) &&
                              has(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME) &&
                              features.get<vk::PhysicalDeviceVulkan12Features>().bufferDeviceAddress;
            if (offersRays) {
                auto rayFeatures = candidate.getFeatures2<vk::PhysicalDeviceFeatures2,
                    vk::PhysicalDeviceRayQueryFeaturesKHR, vk::PhysicalDeviceAccelerationStructureFeaturesKHR>();
                offersRays = rayFeatures.get<vk::PhysicalDeviceRayQueryFeaturesKHR>().rayQuery &&
                             rayFeatures.get<vk::PhysicalDeviceAccelerationStructureFeaturesKHR>().accelerationStructure;
            }
            auto families = candidate.getQueueFamilyProperties();
            for (uint32_t i = 0; i < families.size(); ++i) {
                constexpr auto flags = vk::QueueFlagBits::eGraphics | vk::QueueFlagBits::eCompute;
                if ((families[i].queueFlags & flags) != flags ||
                    !families[i].timestampValidBits ||
                    (presents && !candidate.getSurfaceSupportKHR(i, *surface))) continue;
                physical = candidate;
                properties = props;
                family = i;
                timestampBits = families[i].timestampValidBits;
                budget = has(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
                needs = upscaleDeviceExtensions(*instance, candidate);
                upscaling = !needs.empty() && std::ranges::all_of(needs, has) &&
                            features.get<vk::PhysicalDeviceVulkan12Features>().bufferDeviceAddress;
                anisotropy = features.get<vk::PhysicalDeviceFeatures2>().features.samplerAnisotropy;
                rays = offersRays;
                best = score;
                break;
            }
        }
        if (!physical) throw std::runtime_error(presents ? "GPU Vulkan 1.3 com apresentação, timestamps e texturas BC não encontrada"
                                                         : "GPU Vulkan 1.3 com timestamps e texturas BC não encontrada");
        std::vector<const char*> enabled;
        if (presents) enabled.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
        if (budget) enabled.push_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
        if (upscaling)
            for (const auto& name : needs)
                if (std::ranges::none_of(enabled, [&](const char* used) { return name == used; }))
                    enabled.push_back(name.c_str());
        if (rays)
            for (const char* name : {VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME, VK_KHR_RAY_QUERY_EXTENSION_NAME,
                                     VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME})
                if (std::ranges::none_of(enabled, [&](const char* used) { return std::string_view(name) == used; }))
                    enabled.push_back(name);
        float priority = 1;
        vk::DeviceQueueCreateInfo queueInfo{.queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &priority};
        vk::PhysicalDeviceRayQueryFeaturesKHR query{.rayQuery = true};
        vk::PhysicalDeviceAccelerationStructureFeaturesKHR structures{.pNext = &query, .accelerationStructure = true};
        vk::PhysicalDeviceVulkan12Features addresses{.pNext = rays ? &structures : nullptr, .bufferDeviceAddress = true};
        vk::PhysicalDeviceVulkan13Features core{.pNext = upscaling || rays ? &addresses : nullptr,
                                                .synchronization2 = true, .dynamicRendering = true};
        vk::PhysicalDeviceFeatures requested{.imageCubeArray = true, .samplerAnisotropy = anisotropy,
                                             .textureCompressionBC = true};
        device = physical.createDeviceUnique({.pNext = &core, .queueCreateInfoCount = 1, .pQueueCreateInfos = &queueInfo,
            .enabledExtensionCount = uint32_t(enabled.size()), .ppEnabledExtensionNames = enabled.data(),
            .pEnabledFeatures = &requested});
        queue = device->getQueue(family, 0);
        memory.types = physical.getMemoryProperties();
        const VmaDeviceMemoryCallbacks blocks{MemoryLedger::blockAllocated,MemoryLedger::blockFreed,&memory};
        // Endereços de buffer são exigidos pelas estruturas de aceleração; a flag só entra com a consulta de raios.
        const uint32_t allocatorFlags = (budget ? VMA_ALLOCATOR_CREATE_EXT_MEMORY_BUDGET_BIT : 0) |
                                        (rays ? VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT : 0);
        VmaAllocatorCreateInfo info{.flags = allocatorFlags,
            .physicalDevice = physical, .device = *device, .pDeviceMemoryCallbacks = &blocks, .instance = *instance, .vulkanApiVersion = VK_API_VERSION_1_3};
        VmaAllocator result;
        check(vmaCreateAllocator(&info, &result));
        allocator.reset(result);
        pool = device->createCommandPoolUnique({.flags = vk::CommandPoolCreateFlagBits::eResetCommandBuffer,
                                                .queueFamilyIndex = family});
    }

    vk::CommandBuffer allocate() const {
        return device->allocateCommandBuffers({.commandPool = *pool, .commandBufferCount = 1}).front();
    }
};

// Shader compilado ao lado do executável.
inline vk::UniqueShaderModule loadShader(const GPU& gpu, const char* name) {
    std::ifstream file(std::filesystem::path(SDL_GetBasePath()) / name, std::ios::binary | std::ios::ate);
    const std::streamoff bytes = file.tellg();
    if (bytes <= 0 || bytes % 4) throw std::runtime_error(std::string("SPIR-V inválido: ") + name);
    auto code = std::make_unique_for_overwrite<uint32_t[]>(bytes / 4);
    file.seekg(0);
    if (!file.read(reinterpret_cast<char*>(code.get()), bytes)) throw std::runtime_error(name);
    return gpu.device->createShaderModuleUnique({.codeSize = size_t(bytes), .pCode = code.get()});
}

struct Buffer {
    VmaAllocator allocator{};
    VkBuffer handle{};
    VmaAllocation memory{};
    void* mapped{};
    MemoryCharge charge;
    Buffer(MemoryKind kind = MemoryKind::Other) : charge{kind} {}
    Buffer(const Buffer&) = delete;
    ~Buffer() {
        if (!handle) return;
        vmaDestroyBuffer(allocator, handle, memory);
        charge.release();
    }

    void create(const GPU& gpu, size_t bytes, vk::BufferUsageFlags usage, VmaAllocationCreateFlags flags = 0) {
        allocator = gpu.allocator.get();
        // Entrada de geometria com endereço de buffer, lida pelas estruturas de aceleração.
        constexpr auto geometry = vk::BufferUsageFlagBits::eVertexBuffer | vk::BufferUsageFlagBits::eIndexBuffer;
        if (gpu.rays && (usage & geometry)) usage |= vk::BufferUsageFlagBits::eShaderDeviceAddress |
                                                    vk::BufferUsageFlagBits::eAccelerationStructureBuildInputReadOnlyKHR;
        vk::BufferCreateInfo info{.size = bytes, .usage = usage};
        VmaAllocationCreateInfo alloc{.flags = flags, .usage = VMA_MEMORY_USAGE_AUTO};
        VmaAllocationInfo result;
        check(vmaCreateBuffer(allocator, &static_cast<const VkBufferCreateInfo&>(info), &alloc, &handle, &memory, &result));
        mapped = result.pMappedData;
        charge.take(gpu.memory, result);
    }
};

using Stage = vk::PipelineStageFlagBits2;
using Access = vk::AccessFlagBits2;
using Layout = vk::ImageLayout;
using Aspect = vk::ImageAspectFlagBits;
using Usage = vk::ImageUsageFlagBits;
using Format = vk::Format;
constexpr auto depthFormat = Format::eD32Sfloat;

inline void transition(vk::CommandBuffer cmd, vk::Image image, vk::ImageSubresourceRange range,
                       Layout from, Layout to, vk::PipelineStageFlags2 src, vk::AccessFlags2 written,
                       vk::PipelineStageFlags2 dst, vk::AccessFlags2 next) {
    vk::ImageMemoryBarrier2 barrier{.srcStageMask = src, .srcAccessMask = written,
        .dstStageMask = dst, .dstAccessMask = next, .oldLayout = from, .newLayout = to,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image, .subresourceRange = range};
    cmd.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &barrier});
}

struct Image {
    VmaAllocator allocator{};
    VkImage handle{};
    VmaAllocation memory{};
    vk::UniqueImageView view;
    vk::ImageSubresourceRange range;
    MemoryCharge charge;
    Image(MemoryKind kind = MemoryKind::Targets) : charge{kind} {}
    Image(const Image&) = delete;
    ~Image() { reset(); }
    void reset() {
        view.reset();
        if (handle) {
            vmaDestroyImage(allocator, handle, memory);
            charge.release();
        }
        handle = nullptr;
    }
    void create(const GPU& gpu, vk::Extent2D size, Format format, vk::ImageUsageFlags usage,
                uint32_t levels = 1, uint32_t layers = 1, bool cube = false, uint32_t depth = 1,
                bool arrayView = false) {
        reset();
        allocator = gpu.allocator.get();
        vk::ImageCreateInfo info{.flags = cube ? vk::ImageCreateFlagBits::eCubeCompatible : vk::ImageCreateFlags{},
            .imageType = depth > 1 ? vk::ImageType::e3D : vk::ImageType::e2D, .format = format,
            .extent = {size.width, size.height, depth}, .mipLevels = levels, .arrayLayers = layers,
            .samples = vk::SampleCountFlagBits::e1, .usage = usage};
        VmaAllocationCreateInfo alloc{.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        VmaAllocationInfo result;
        check(vmaCreateImage(allocator, &static_cast<const VkImageCreateInfo&>(info), &alloc, &handle, &memory, &result));
        charge.take(gpu.memory, result);
        range = vk::ImageSubresourceRange{format == depthFormat ? Aspect::eDepth : Aspect::eColor, 0, levels, 0, layers};
        view = gpu.device->createImageViewUnique({.image = handle,
            .viewType = depth > 1 ? vk::ImageViewType::e3D :
                        cube ? (layers > 6 ? vk::ImageViewType::eCubeArray : vk::ImageViewType::eCube) :
                        layers > 1 || arrayView ? vk::ImageViewType::e2DArray : vk::ImageViewType::e2D,
            .format = format, .subresourceRange = range});
    }
};

// Copia cadeias prontas, uma por camada; não gera mips na GPU.
inline void uploadBlocks(vk::CommandBuffer cmd, const Image& image, vk::Buffer staging,
                         uint64_t offset, vk::Extent2D extent, uint32_t first, uint32_t count) {
    auto range = image.range;
    range.baseArrayLayer = first;
    range.layerCount = count;
    transition(cmd, image.handle, range, Layout::eUndefined, Layout::eTransferDstOptimal,
               Stage::eFragmentShader, Access::eShaderSampledRead, Stage::eTransfer, Access::eTransferWrite);
    std::array<vk::BufferImageCopy,16> regions;
    for (uint32_t layer = first; layer < first+count; ++layer) {
        for (uint32_t i = 0; i < range.levelCount; ++i) {
            const vk::Extent2D size{std::max(extent.width>>i,1u), std::max(extent.height>>i,1u)};
            regions[i] = {.bufferOffset = offset, .imageSubresource = {Aspect::eColor, i, layer, 1},
                          .imageExtent = {size.width, size.height, 1}};
            offset += size_t((size.width+3)/4)*((size.height+3)/4)*16;
        }
        cmd.copyBufferToImage(staging, image.handle, Layout::eTransferDstOptimal, range.levelCount, regions.data());
    }
    transition(cmd, image.handle, range, Layout::eTransferDstOptimal, Layout::eShaderReadOnlyOptimal,
               Stage::eTransfer, Access::eTransferWrite, Stage::eFragmentShader, Access::eShaderSampledRead);
}
}
