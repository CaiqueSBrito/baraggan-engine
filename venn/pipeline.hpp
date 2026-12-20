#pragma once

#include "scene.hpp"

namespace venn {
inline vk::UniquePipeline Scene::createPipeline(const GPU& gpu, Pass pass, Format output) const {
    auto shader = [&](const char* path) {
        std::ifstream file(base / path, std::ios::binary | std::ios::ate);
        const std::streamoff bytes = file.tellg();
        if (bytes <= 0 || bytes % 4) throw std::runtime_error(std::string("SPIR-V inválido: ") + path);
        auto code = std::make_unique_for_overwrite<uint32_t[]>(bytes / 4);
        file.seekg(0);
        if (!file.read(reinterpret_cast<char*>(code.get()), bytes)) throw std::runtime_error(path);
        return gpu.device->createShaderModuleUnique({.codeSize = size_t(bytes), .pCode = code.get()});
    };
    if (pass == Pass::Meter) {
        auto compute = shader("meter.comp.spv");
        vk::ComputePipelineCreateInfo info{.stage = {.stage = vk::ShaderStageFlagBits::eCompute,
            .module = *compute, .pName = "main"}, .layout = *layout};
        return gpu.device->createComputePipelineUnique({}, info).value;
    }
    const bool surface = pass == Pass::Surfaces, shadow = pass == Pass::Shadows, cube = pass == Pass::Probe;
    const bool pane = pass == Pass::Glass;
    const bool geometryPass = shadow || surface || cube || pane;
    const bool dustPass = pass == Pass::Dust;
    auto vs = shader(cube ? "probe.vert.spv" : shadow ? "shadow.vert.spv" : surface ? "room.vert.spv" :
                     pane ? "glass.vert.spv" : dustPass ? "dust.vert.spv" : "screen.vert.spv");
    vk::UniqueShaderModule fs;
    if (!shadow) fs = shader(cube ? "probe.frag.spv" : surface ? "room.frag.spv" :
                             pane ? "glass.frag.spv" : pass == Pass::Lighting ? "lighting.frag.spv" :
                             dustPass ? "dust.frag.spv" : "resolve.frag.spv");
    vk::PipelineShaderStageCreateInfo shaders[] = {
        {.stage = vk::ShaderStageFlagBits::eVertex, .module = *vs, .pName = "main"},
        {.stage = vk::ShaderStageFlagBits::eFragment, .module = fs.get(), .pName = "main"}};
    vk::VertexInputBindingDescription binding{0, sizeof(Vertex), vk::VertexInputRate::eVertex};
    vk::VertexInputAttributeDescription attributes[] = {
        {0, 0, Format::eR32G32B32Sfloat, offsetof(Vertex, position)},
        {3, 0, Format::eR32G32B32Sfloat, offsetof(Vertex, layer)},
        {6, 0, Format::eR8G8B8A8Unorm, offsetof(Vertex, night)},
        {1, 0, Format::eR32G32B32Sfloat, offsetof(Vertex, normal)},
        {2, 0, Format::eR32G32Sfloat, offsetof(Vertex, uv)},
        {4, 0, Format::eR8G8B8A8Unorm, offsetof(Vertex, day)},
        {5, 0, Format::eR8G8B8A8Unorm, offsetof(Vertex, dusk)},
        {7, 0, Format::eR8G8B8A8Unorm, offsetof(Vertex, lamp)}};
    const vk::VertexInputAttributeDescription glassAttributes[] = {attributes[0],attributes[3],attributes[4]};
    vk::PipelineVertexInputStateCreateInfo vertex{.vertexBindingDescriptionCount = geometryPass ? 1u : 0u,
        .pVertexBindingDescriptions = &binding,
        .vertexAttributeDescriptionCount = surface || cube ? uint32_t(std::size(attributes)) : shadow || pane ? 3u : 0u,
        .pVertexAttributeDescriptions = pane ? glassAttributes : attributes};
    vk::PipelineInputAssemblyStateCreateInfo assembly{.topology = vk::PrimitiveTopology::eTriangleList};
    vk::PipelineViewportStateCreateInfo window{.viewportCount = 1, .scissorCount = 1};
    vk::PipelineRasterizationStateCreateInfo raster{.polygonMode = vk::PolygonMode::eFill,
        .cullMode = vk::CullModeFlagBits::eNone, .depthBiasEnable = shadow,
        .depthBiasConstantFactor = 1.5f, .depthBiasSlopeFactor = 1.5f, .lineWidth = 1};
    vk::PipelineMultisampleStateCreateInfo samples{.rasterizationSamples = vk::SampleCountFlagBits::e1};
    vk::PipelineDepthStencilStateCreateInfo depth{.depthTestEnable = geometryPass, .depthWriteEnable = geometryPass,
                                                   .depthCompareOp = vk::CompareOp::eLess};
    using C = vk::ColorComponentFlagBits;
    vk::PipelineColorBlendAttachmentState rgba{.colorWriteMask = C::eR | C::eG | C::eB | C::eA};
    vk::PipelineColorBlendAttachmentState attachments[] = {rgba, rgba, rgba};
    if (dustPass) {
        attachments[0].blendEnable = true;
        attachments[0].srcColorBlendFactor = vk::BlendFactor::eOne;
        attachments[0].dstColorBlendFactor = vk::BlendFactor::eOne;
    }
    Format formats[] = {hdrFormat, materialFormat, materialFormat};
    if (pass == Pass::Resolve) {
        formats[0] = output;
        formats[1] = historyFormat;
    }
    if (pane) formats[0] = materialFormat;
    uint32_t count = shadow ? 0u : surface ? 3u : pane || pass == Pass::Resolve ? 2u : 1u;
    vk::PipelineColorBlendStateCreateInfo blend{.attachmentCount = count, .pAttachments = attachments};
    vk::DynamicState states[] = {vk::DynamicState::eViewport, vk::DynamicState::eScissor};
    vk::PipelineDynamicStateCreateInfo dynamic{.dynamicStateCount = 2, .pDynamicStates = states};
    vk::PipelineRenderingCreateInfo target{.colorAttachmentCount = count,
        .pColorAttachmentFormats = formats, .depthAttachmentFormat = geometryPass ? depthFormat : Format::eUndefined};
    vk::GraphicsPipelineCreateInfo info{.pNext = &target, .stageCount = shadow ? 1u : 2u, .pStages = shaders,
        .pVertexInputState = &vertex, .pInputAssemblyState = &assembly, .pViewportState = &window,
        .pRasterizationState = &raster, .pMultisampleState = &samples, .pDepthStencilState = &depth,
        .pColorBlendState = &blend, .pDynamicState = &dynamic, .layout = *layout};
    return gpu.device->createGraphicsPipelineUnique({}, info).value;
}
}
