#include "defocus.hpp"
#include <span>

namespace venn {
namespace {
constexpr auto colorFormat = Format::eR16G16B16A16Sfloat, reachFormat = Format::eR16G16Sfloat;
constexpr auto readable = Layout::eShaderReadOnlyOptimal, writable = Layout::eColorAttachmentOptimal;
constexpr auto pixelRead = Access::eShaderSampledRead;
constexpr vk::PipelineStageFlags2 readers = Stage::eFragmentShader | Stage::eComputeShader; // A exposição e o DLSS leem a cena.

vk::Extent2D blocksIn(vk::Extent2D half) {
    constexpr auto n = Defocus::block;
    return {(half.width+n-1)/n,(half.height+n-1)/n};
}
}

void Defocus::Target::reset() {
    for (auto* image : {&half,&blocks,&spread,&behind,&before}) image->reset();
    pool.reset();
}

Defocus::Defocus(const GPU& gpu, Format scene) : scene(scene) {
    std::array<vk::DescriptorSetLayoutBinding,3> bindings;
    for (uint32_t i = 0; i < bindings.size(); ++i)
        bindings[i] = {i,vk::DescriptorType::eCombinedImageSampler,1,vk::ShaderStageFlagBits::eFragment};
    setLayout = gpu.device->createDescriptorSetLayoutUnique({.bindingCount = uint32_t(bindings.size()),
                                                             .pBindings = bindings.data()});
    vk::PushConstantRange range{vk::ShaderStageFlagBits::eFragment,0,sizeof(Lens)};
    layout = gpu.device->createPipelineLayoutUnique({.setLayoutCount = 1, .pSetLayouts = &*setLayout,
        .pushConstantRangeCount = 1, .pPushConstantRanges = &range});
    auto sampler = [&](vk::Filter filter) {
        return gpu.device->createSamplerUnique({.magFilter = filter, .minFilter = filter,
            .addressModeU = vk::SamplerAddressMode::eClampToEdge, .addressModeV = vk::SamplerAddressMode::eClampToEdge});
    };
    point = sampler(vk::Filter::eNearest);
    linear = sampler(vk::Filter::eLinear);
    reload(gpu);
}

void Defocus::reload(const GPU& gpu) {
    auto vs = loadShader(gpu,"screen.vert.spv"), fs = loadShader(gpu,"defocus.frag.spv"), gather = loadShader(gpu,"gather.frag.spv");
    vk::PipelineVertexInputStateCreateInfo vertex{};
    vk::PipelineInputAssemblyStateCreateInfo assembly{.topology = vk::PrimitiveTopology::eTriangleList};
    vk::PipelineViewportStateCreateInfo window{.viewportCount = 1, .scissorCount = 1};
    vk::PipelineRasterizationStateCreateInfo raster{.polygonMode = vk::PolygonMode::eFill,
        .cullMode = vk::CullModeFlagBits::eNone, .lineWidth = 1};
    vk::PipelineMultisampleStateCreateInfo samples{.rasterizationSamples = vk::SampleCountFlagBits::e1};
    vk::DynamicState states[] = {vk::DynamicState::eViewport, vk::DynamicState::eScissor};
    vk::PipelineDynamicStateCreateInfo dynamic{.dynamicStateCount = 2, .pDynamicStates = states};
    constexpr auto rgb = vk::ColorComponentFlagBits::eR | vk::ColorComponentFlagBits::eG | vk::ColorComponentFlagBits::eB;
    for (int step = 0; step < StepCount; ++step) {
        const bool compose = step == Compose;
        // A cor já vem multiplicada pela cobertura: a composição só apaga o que ela esconde.
        vk::PipelineColorBlendAttachmentState blend{.blendEnable = compose,
            .srcColorBlendFactor = vk::BlendFactor::eOne, .dstColorBlendFactor = vk::BlendFactor::eOneMinusSrcAlpha,
            .colorWriteMask = compose ? rgb : rgb | vk::ColorComponentFlagBits::eA};
        const vk::PipelineColorBlendAttachmentState blends[] = {blend,blend};
        const auto format = compose ? scene : step == Blocks || step == Spread ? reachFormat : colorFormat;
        const Format formats[] = {format,format};
        const uint32_t targets = step == Gather ? 2 : 1;
        vk::PipelineRenderingCreateInfo target{.colorAttachmentCount = targets, .pColorAttachmentFormats = formats};
        vk::PipelineColorBlendStateCreateInfo blending{.attachmentCount = targets, .pAttachments = blends};
        const int mode = compose ? 3 : step;
        vk::SpecializationMapEntry entry{0,0,sizeof(mode)};
        vk::SpecializationInfo variant{1,&entry,sizeof(mode),&mode};
        vk::PipelineShaderStageCreateInfo stages[] = {
            {.stage = vk::ShaderStageFlagBits::eVertex, .module = *vs, .pName = "main"},
            {.stage = vk::ShaderStageFlagBits::eFragment, .module = step == Gather ? *gather : *fs, .pName = "main",
             .pSpecializationInfo = &variant}};
        pipelines[step] = gpu.device->createGraphicsPipelineUnique({},{.pNext = &target, .stageCount = 2, .pStages = stages,
            .pVertexInputState = &vertex, .pInputAssemblyState = &assembly, .pViewportState = &window,
            .pRasterizationState = &raster, .pMultisampleState = &samples, .pColorBlendState = &blending,
            .pDynamicState = &dynamic, .layout = *layout}).value;
    }
}

void Defocus::create(const GPU& gpu, Target& target, const Image& lit, const Image& depth, vk::Extent2D half) const {
    constexpr auto usage = Usage::eColorAttachment | Usage::eSampled;
    for (auto* image : {&target.half,&target.behind,&target.before}) image->create(gpu,half,colorFormat,usage);
    for (auto* image : {&target.blocks,&target.spread}) image->create(gpu,blocksIn(half),reachFormat,usage);
    vk::DescriptorPoolSize size{vk::DescriptorType::eCombinedImageSampler,3*StepCount};
    target.pool = gpu.device->createDescriptorPoolUnique({.maxSets = StepCount, .poolSizeCount = 1, .pPoolSizes = &size});
    std::array<vk::DescriptorSetLayout,StepCount> layouts;
    layouts.fill(*setLayout);
    std::ranges::copy(gpu.device->allocateDescriptorSets({.descriptorPool = *target.pool,
        .descriptorSetCount = StepCount, .pSetLayouts = layouts.data()}),target.sets.begin());
    const std::pair<const Image*,vk::Sampler> inputs[StepCount][3] = {
        {{&lit,*point},{&depth,*point},{&lit,*point}},
        {{&target.half,*point},{&target.half,*point},{&target.half,*point}},
        {{&target.blocks,*point},{&target.blocks,*point},{&target.blocks,*point}},
        {{&target.half,*point},{&target.spread,*point},{&target.half,*point}},
        {{&target.behind,*linear},{&target.before,*linear},{&depth,*point}}};
    for (size_t i = 0; i < StepCount; ++i) {
        std::array<vk::DescriptorImageInfo,3> images;
        for (size_t j = 0; j < images.size(); ++j) images[j] = {inputs[i][j].second,*inputs[i][j].first->view,readable};
        vk::WriteDescriptorSet write{.dstSet = target.sets[i], .descriptorCount = uint32_t(images.size()),
            .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = images.data()};
        gpu.device->updateDescriptorSets(write,{});
    }
}

void Defocus::record(const GPU& gpu, vk::CommandBuffer cmd, Target& target, const Image& lit, const Image& depth,
                     vk::Extent2D extent, Lens lens) const {
    const vk::Extent2D half{(extent.width+1)/2,(extent.height+1)/2};
    if (!target.pool) create(gpu,target,lit,depth,half);
    lens.texel = {1.f/float(half.width),1.f/float(half.height)};
    auto pass = [&](Step step, std::initializer_list<const Image*> outputs, vk::Extent2D size) {
        const bool compose = step == Compose;
        std::array<vk::RenderingAttachmentInfo,2> attachments;
        uint32_t count = 0;
        for (const auto* image : outputs) {
            transition(cmd,image->handle,image->range,compose ? readable : Layout::eUndefined,writable,
                       compose ? readers : Stage::eFragmentShader,compose ? vk::AccessFlags2{} : pixelRead,
                       Stage::eColorAttachmentOutput,Access::eColorAttachmentRead | Access::eColorAttachmentWrite);
            attachments[count++] = {.imageView = *image->view, .imageLayout = writable,
                .loadOp = compose ? vk::AttachmentLoadOp::eLoad : vk::AttachmentLoadOp::eDontCare,
                .storeOp = vk::AttachmentStoreOp::eStore};
        }
        cmd.beginRendering({.renderArea = {{0,0},size}, .layerCount = 1, .colorAttachmentCount = count,
                            .pColorAttachments = attachments.data()});
        cmd.setViewport(0,vk::Viewport{0,0,float(size.width),float(size.height),0,1});
        cmd.setScissor(0,vk::Rect2D{{0,0},size});
        cmd.bindPipeline(vk::PipelineBindPoint::eGraphics,*pipelines[step]);
        cmd.bindDescriptorSets(vk::PipelineBindPoint::eGraphics,*layout,0,target.sets[step],{});
        cmd.pushConstants(*layout,vk::ShaderStageFlagBits::eFragment,0,sizeof(lens),&lens);
        cmd.draw(3,1,0,0);
        cmd.endRendering();
        for (const auto* image : outputs)
            transition(cmd,image->handle,image->range,writable,readable,
                       Stage::eColorAttachmentOutput,Access::eColorAttachmentWrite,
                       compose ? readers : Stage::eFragmentShader,pixelRead);
    };
    pass(Reduce,{&target.half},half);
    pass(Blocks,{&target.blocks},blocksIn(half));
    pass(Spread,{&target.spread},blocksIn(half));
    pass(Gather,{&target.behind,&target.before},half);
    pass(Compose,{&lit},extent);
}
}
