#pragma once

#include "scene.hpp"

namespace venn {
inline vk::UniquePipeline Scene::createPipeline(const GPU& gpu, Format output) const {
    auto shader = [&](const char* path) {
        std::ifstream file(base / path, std::ios::binary | std::ios::ate);
        const std::streamoff bytes = file.tellg();
        if (bytes <= 0 || bytes % 4) throw std::runtime_error(std::string("SPIR-V inválido: ") + path);
        auto code = std::make_unique_for_overwrite<uint32_t[]>(bytes / 4);
        file.seekg(0);
        if (!file.read(reinterpret_cast<char*>(code.get()), bytes)) throw std::runtime_error(path);
        return gpu.device->createShaderModuleUnique({.codeSize = size_t(bytes), .pCode = code.get()});
    };
    bool color = output != Format::eUndefined;
    auto vs = shader(color ? "room.vert.spv" : "shadow.vert.spv");
    vk::UniqueShaderModule fs;
    if (color) fs = shader("room.frag.spv");
    vk::PipelineShaderStageCreateInfo shaders[] = {
        {.stage = vk::ShaderStageFlagBits::eVertex, .module = *vs, .pName = "main"},
        {.stage = vk::ShaderStageFlagBits::eFragment, .module = fs.get(), .pName = "main"}};
    vk::VertexInputBindingDescription binding{0, sizeof(Vertex), vk::VertexInputRate::eVertex};
    vk::VertexInputAttributeDescription attributes[] = {
        {0, 0, Format::eR32G32B32Sfloat, offsetof(Vertex, position)},
        {1, 0, Format::eR32G32B32Sfloat, offsetof(Vertex, normal)},
        {2, 0, Format::eR32G32Sfloat, offsetof(Vertex, uv)},
        {3, 0, Format::eR32G32Sfloat, offsetof(Vertex, material)}};
    vk::PipelineVertexInputStateCreateInfo vertex{.vertexBindingDescriptionCount = 1,
        .pVertexBindingDescriptions = &binding, .vertexAttributeDescriptionCount = color ? 4u : 1u,
        .pVertexAttributeDescriptions = attributes};
    vk::PipelineInputAssemblyStateCreateInfo assembly{.topology = vk::PrimitiveTopology::eTriangleList};
    vk::PipelineViewportStateCreateInfo window{.viewportCount = 1, .scissorCount = 1};
    vk::PipelineRasterizationStateCreateInfo raster{.polygonMode = vk::PolygonMode::eFill,
        .cullMode = vk::CullModeFlagBits::eNone, .depthBiasEnable = !color,
        .depthBiasConstantFactor = 1.5f, .depthBiasSlopeFactor = 1.5f, .lineWidth = 1};
    vk::PipelineMultisampleStateCreateInfo samples{.rasterizationSamples = vk::SampleCountFlagBits::e1};
    vk::PipelineDepthStencilStateCreateInfo depth{.depthTestEnable = true, .depthWriteEnable = true,
                                                   .depthCompareOp = vk::CompareOp::eLess};
    using C = vk::ColorComponentFlagBits;
    vk::PipelineColorBlendAttachmentState rgba{.colorWriteMask = C::eR | C::eG | C::eB | C::eA};
    vk::PipelineColorBlendStateCreateInfo blend{.attachmentCount = color ? 1u : 0u, .pAttachments = &rgba};
    vk::DynamicState states[] = {vk::DynamicState::eViewport, vk::DynamicState::eScissor};
    vk::PipelineDynamicStateCreateInfo dynamic{.dynamicStateCount = 2, .pDynamicStates = states};
    vk::PipelineRenderingCreateInfo target{.colorAttachmentCount = color ? 1u : 0u,
        .pColorAttachmentFormats = &output, .depthAttachmentFormat = depthFormat};
    vk::GraphicsPipelineCreateInfo info{.pNext = &target, .stageCount = color ? 2u : 1u, .pStages = shaders,
        .pVertexInputState = &vertex, .pInputAssemblyState = &assembly, .pViewportState = &window,
        .pRasterizationState = &raster, .pMultisampleState = &samples, .pDepthStencilState = &depth,
        .pColorBlendState = &blend, .pDynamicState = &dynamic, .layout = *layout};
    return gpu.device->createGraphicsPipelineUnique({}, info).value;
}
}
