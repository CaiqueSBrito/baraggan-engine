#include "bloom.hpp"
#include <filesystem>
#include <fstream>
#include <vector>

namespace venn {
namespace {
constexpr auto bloomFormat = Format::eR16G16B16A16Sfloat;

vk::UniqueShaderModule loadShader(const GPU& gpu, const char* name) {
    namespace fs = std::filesystem;
    std::ifstream file(fs::path(SDL_GetBasePath()) / name, std::ios::binary | std::ios::ate);
    const std::streamoff bytes = file.tellg();
    if (bytes <= 0 || bytes % 4) throw std::runtime_error(std::string("SPIR-V inválido: ") + name);
    auto code = std::make_unique_for_overwrite<uint32_t[]>(bytes / 4);
    file.seekg(0);
    if (!file.read(reinterpret_cast<char*>(code.get()), bytes)) throw std::runtime_error(name);
    return gpu.device->createShaderModuleUnique({.codeSize = size_t(bytes), .pCode = code.get()});
}
}

void Bloom::compilePipelines(const GPU& device) {
    auto vs = loadShader(device, "screen.vert.spv");
    auto fs = loadShader(device, "bloom.frag.spv");
    vk::PipelineVertexInputStateCreateInfo vertex{};
    vk::PipelineInputAssemblyStateCreateInfo assembly{.topology = vk::PrimitiveTopology::eTriangleList};
    vk::PipelineViewportStateCreateInfo window{.viewportCount = 1, .scissorCount = 1};
    vk::PipelineRasterizationStateCreateInfo raster{.polygonMode = vk::PolygonMode::eFill,
        .cullMode = vk::CullModeFlagBits::eNone, .lineWidth = 1};
    vk::PipelineMultisampleStateCreateInfo samples{.rasterizationSamples = vk::SampleCountFlagBits::e1};
    vk::PipelineColorBlendAttachmentState rgba{.colorWriteMask = vk::ColorComponentFlagBits::eR |
        vk::ColorComponentFlagBits::eG | vk::ColorComponentFlagBits::eB | vk::ColorComponentFlagBits::eA};
    vk::PipelineColorBlendStateCreateInfo blend{.attachmentCount = 1, .pAttachments = &rgba};
    vk::DynamicState states[] = {vk::DynamicState::eViewport, vk::DynamicState::eScissor};
    vk::PipelineDynamicStateCreateInfo dynamic{.dynamicStateCount = 2, .pDynamicStates = states};
    vk::PipelineRenderingCreateInfo target{.colorAttachmentCount = 1, .pColorAttachmentFormats = &bloomFormat};
    pipelines = std::make_unique<vk::UniquePipeline[]>(3);
    for (int mode = 0; mode < 3; ++mode) {
        vk::SpecializationMapEntry entry{0, 0, sizeof(mode)};
        vk::SpecializationInfo variant{1, &entry, sizeof(mode), &mode};
        vk::PipelineShaderStageCreateInfo stages[] = {
            {.stage = vk::ShaderStageFlagBits::eVertex, .module = *vs, .pName = "main"},
            {.stage = vk::ShaderStageFlagBits::eFragment, .module = *fs, .pName = "main",
             .pSpecializationInfo = &variant}};
        vk::GraphicsPipelineCreateInfo info{.pNext = &target, .stageCount = 2, .pStages = stages,
            .pVertexInputState = &vertex, .pInputAssemblyState = &assembly, .pViewportState = &window,
            .pRasterizationState = &raster, .pMultisampleState = &samples, .pColorBlendState = &blend,
            .pDynamicState = &dynamic, .layout = *pipelineLayout};
        pipelines[mode] = device.device->createGraphicsPipelineUnique({}, info).value;
    }
}

void Bloom::reload(const GPU& device) {
    if (!pipelineLayout) createPipelines(device);
    else compilePipelines(device);
}

void Bloom::createPipelines(const GPU& device) {
    vk::DescriptorSetLayoutBinding bindings[] = {
        {0, vk::DescriptorType::eCombinedImageSampler, 1, vk::ShaderStageFlagBits::eFragment},
        {1, vk::DescriptorType::eCombinedImageSampler, 1, vk::ShaderStageFlagBits::eFragment},
        {15, vk::DescriptorType::eUniformBuffer, 1, vk::ShaderStageFlagBits::eFragment},
        {16, vk::DescriptorType::eStorageBuffer, 1, vk::ShaderStageFlagBits::eFragment}};
    setLayout = device.device->createDescriptorSetLayoutUnique({.bindingCount = 4, .pBindings = bindings});
    vk::PushConstantRange range{vk::ShaderStageFlagBits::eFragment, 0, 16};
    pipelineLayout = device.device->createPipelineLayoutUnique({.setLayoutCount = 1, .pSetLayouts = &*setLayout,
        .pushConstantRangeCount = 1, .pPushConstantRanges = &range});
    sampler = device.device->createSamplerUnique({.magFilter = vk::Filter::eLinear, .minFilter = vk::Filter::eLinear,
        .addressModeU = vk::SamplerAddressMode::eClampToEdge, .addressModeV = vk::SamplerAddressMode::eClampToEdge});
    compilePipelines(device);
}

void Bloom::resize(const GPU& device, vk::Extent2D extent) {
    gpu = &device;
    if (!pipelines) createPipelines(device);
    for (uint32_t i = 0; i < maxLevels; ++i) {
        down[i].reset();
        up[i].reset();
        sizes[i] = vk::Extent2D{0u,0u};
    }
    levels = 0;
    uint32_t w = std::max(1u, extent.width / 2), h = std::max(1u, extent.height / 2);
    while (levels < maxLevels) {
        sizes[levels++] = vk::Extent2D{w,h};
        if (levels >= maxLevels || std::max(w, h) <= 4) break;
        w = std::max(1u, w / 2);
        h = std::max(1u, h / 2);
    }
    constexpr auto usage = Usage::eColorAttachment | Usage::eSampled;
    for (uint32_t i = 0; i < levels; ++i) {
        down[i].create(device, sizes[i], bloomFormat, usage);
        if (i + 1 < levels) up[i].create(device, sizes[i], bloomFormat, usage);
    }
    // O descritor do resolve exige a saída em ShaderReadOnly mesmo com o efeito desligado.
    auto cmd = device.allocate();
    cmd.begin({.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
    for (uint32_t i = 0; i < levels; ++i) {
        transition(cmd, down[i].handle, down[i].range, Layout::eUndefined, Layout::eShaderReadOnlyOptimal,
                   Stage::eNone, {}, Stage::eFragmentShader, Access::eShaderSampledRead);
        if (i + 1 < levels)
            transition(cmd, up[i].handle, up[i].range, Layout::eUndefined, Layout::eShaderReadOnlyOptimal,
                       Stage::eNone, {}, Stage::eFragmentShader, Access::eShaderSampledRead);
    }
    cmd.end();
    device.queue.submit(vk::SubmitInfo{.commandBufferCount = 1, .pCommandBuffers = &cmd});
    device.queue.waitIdle();
    device.device->freeCommandBuffers(*device.pool, cmd);

    const uint32_t setCount = 2 * levels - 1;
    vk::DescriptorPoolSize poolSizes[] = {
        {vk::DescriptorType::eCombinedImageSampler, 2 * setCount},
        {vk::DescriptorType::eUniformBuffer, setCount},
        {vk::DescriptorType::eStorageBuffer, setCount}};
    pool = device.device->createDescriptorPoolUnique({.maxSets = setCount, .poolSizeCount = 3, .pPoolSizes = poolSizes});
    std::vector<vk::DescriptorSetLayout> layouts(setCount, *setLayout);
    auto allocated = device.device->allocateDescriptorSets({.descriptorPool = *pool,
        .descriptorSetCount = setCount, .pSetLayouts = layouts.data()});
    for (uint32_t i = 0; i < setCount; ++i) sets[i] = allocated[i];
    cachedInput = VK_NULL_HANDLE;
    cachedUniforms = VK_NULL_HANDLE;
    cachedExposure = VK_NULL_HANDLE;
}

void Bloom::updateDescriptors(vk::ImageView input, vk::Buffer uniforms, vk::Buffer exposure) const {
    const uint32_t setCount = 2 * levels - 1;
    std::array<vk::DescriptorImageInfo, maxSets> first{}, second{};
    auto pair = [&](uint32_t s, vk::ImageView a, vk::ImageView b) {
        first[s] = vk::DescriptorImageInfo{.sampler = *sampler, .imageView = a,
            .imageLayout = Layout::eShaderReadOnlyOptimal};
        second[s] = vk::DescriptorImageInfo{.sampler = *sampler, .imageView = b,
            .imageLayout = Layout::eShaderReadOnlyOptimal};
    };
    pair(0, input, input);
    for (uint32_t i = 1; i < levels; ++i) pair(i, *down[i - 1].view, *down[i - 1].view);
    for (uint32_t i = 0; i + 1 < levels; ++i) {
        const uint32_t s = 2 * levels - 2 - i;
        const vk::ImageView low = (i + 2 == levels) ? *down[levels - 1].view : *up[i + 1].view;
        pair(s, *down[i].view, low);
    }
    vk::DescriptorBufferInfo frameBuffer{.buffer = uniforms, .offset = 0, .range = VK_WHOLE_SIZE};
    vk::DescriptorBufferInfo exposureBuffer{.buffer = exposure, .offset = 0, .range = sizeof(float)};
    std::vector<vk::WriteDescriptorSet> writes;
    writes.reserve(setCount * 4);
    for (uint32_t s = 0; s < setCount; ++s) {
        writes.push_back(vk::WriteDescriptorSet{.dstSet = sets[s], .dstBinding = 0,
            .descriptorCount = 1, .descriptorType = vk::DescriptorType::eCombinedImageSampler,
            .pImageInfo = &first[s]});
        writes.push_back(vk::WriteDescriptorSet{.dstSet = sets[s], .dstBinding = 1,
            .descriptorCount = 1, .descriptorType = vk::DescriptorType::eCombinedImageSampler,
            .pImageInfo = &second[s]});
        writes.push_back(vk::WriteDescriptorSet{.dstSet = sets[s], .dstBinding = 15,
            .descriptorCount = 1, .descriptorType = vk::DescriptorType::eUniformBuffer,
            .pBufferInfo = &frameBuffer});
        writes.push_back(vk::WriteDescriptorSet{.dstSet = sets[s], .dstBinding = 16,
            .descriptorCount = 1, .descriptorType = vk::DescriptorType::eStorageBuffer,
            .pBufferInfo = &exposureBuffer});
    }
    gpu->device->updateDescriptorSets(writes, {});
}

const Image& Bloom::output() const {
    if (!levels) throw std::runtime_error("Bloom sem cadeia");
    return levels == 1 ? down[0] : up[0];
}

void Bloom::record(vk::CommandBuffer cmd, vk::ImageView input, vk::Extent2D extent,
                   vk::Buffer uniforms, vk::Buffer exposure) {
    if (!levels || !gpu) return;
    if (static_cast<VkImageView>(input) != cachedInput ||
        static_cast<VkBuffer>(uniforms) != cachedUniforms ||
        static_cast<VkBuffer>(exposure) != cachedExposure) {
        updateDescriptors(input, uniforms, exposure);
        cachedInput = static_cast<VkImageView>(input);
        cachedUniforms = static_cast<VkBuffer>(uniforms);
        cachedExposure = static_cast<VkBuffer>(exposure);
    }
    auto enter = [&](const Image& image) {
        transition(cmd, image.handle, image.range, Layout::eShaderReadOnlyOptimal, Layout::eColorAttachmentOptimal,
                   Stage::eFragmentShader | Stage::eColorAttachmentOutput,
                   Access::eShaderSampledRead | Access::eColorAttachmentWrite,
                   Stage::eColorAttachmentOutput, Access::eColorAttachmentWrite);
    };
    auto leave = [&](const Image& image) {
        transition(cmd, image.handle, image.range, Layout::eColorAttachmentOptimal, Layout::eShaderReadOnlyOptimal,
                   Stage::eColorAttachmentOutput, Access::eColorAttachmentWrite,
                   Stage::eFragmentShader, Access::eShaderSampledRead);
    };
    auto pass = [&](uint32_t pipe, uint32_t set, const Image& target, vk::Extent2D dst, vk::Extent2D src) {
        enter(target);
        vk::RenderingAttachmentInfo attachment{.imageView = *target.view,
            .imageLayout = Layout::eColorAttachmentOptimal,
            .loadOp = vk::AttachmentLoadOp::eDontCare, .storeOp = vk::AttachmentStoreOp::eStore};
        vk::RenderingInfo info{.renderArea = {{0, 0}, dst}, .layerCount = 1,
            .colorAttachmentCount = 1, .pColorAttachments = &attachment};
        cmd.beginRendering(info);
        cmd.setViewport(0, vk::Viewport{0, 0, float(dst.width), float(dst.height), 0, 1});
        cmd.setScissor(0, vk::Rect2D{{0, 0}, dst});
        cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, *pipelines[pipe]);
        cmd.bindDescriptorSets(vk::PipelineBindPoint::eGraphics, *pipelineLayout, 0, sets[set], {});
        float push[4] = {1.f / float(dst.width), 1.f / float(dst.height),
                         float(src.width), float(src.height)};
        cmd.pushConstants(*pipelineLayout, vk::ShaderStageFlagBits::eFragment, 0, sizeof(push), push);
        cmd.draw(3, 1, 0, 0);
        cmd.endRendering();
        leave(target);
    };
    // Pré-filtro: lit (resolução cheia) -> mip 0 (metade).
    pass(0, 0, down[0], sizes[0], extent);
    for (uint32_t i = 1; i < levels; ++i) pass(1, i, down[i], sizes[i], sizes[i - 1]);
    for (uint32_t i = 0; i + 1 < levels; ++i) {
        const uint32_t level = levels - 2 - i;
        const uint32_t set = 2 * levels - 2 - level;
        const vk::Extent2D low = (level + 2 == levels) ? sizes[levels - 1] : sizes[level + 1];
        pass(2, set, up[level], sizes[level], low);
    }
}
}
