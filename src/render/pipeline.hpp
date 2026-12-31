#pragma once

#include "../world/scene.hpp"
#include <exception>
#include <future>

namespace venn {
struct Sources { const char *first, *fragment; };
constexpr Sources sources[] = {
    {"shadow.vert.spv","shadow.frag.spv"}, {"room.vert.spv","room.frag.spv"},
    {"probe.vert.spv","probe.frag.spv"}, {"screen.vert.spv","lighting.frag.spv"},
    {"room.vert.spv","blend.frag.spv"},
    {"dust.vert.spv","dust.frag.spv"}, {"dust.vert.spv","dust.frag.spv"}, {"glass.vert.spv","glass.frag.spv"},
    {"meter.comp.spv",nullptr}, {"screen.vert.spv","resolve.frag.spv"},
    {"tv_program.vertex.spv","tv_program.fragment.spv"}, {"depth.vert.spv","shadow.frag.spv"},
    {"actor.vert.spv","actor.frag.spv"}, {"probe_actor.vert.spv","probe_actor.frag.spv"}, {"probe_actor.vert.spv","mirror.frag.spv"},
    {"shadow.vert.spv",nullptr}, {"depth.vert.spv",nullptr}, {"room.vert.spv","room.frag.spv"},
    {"room.vert.spv","opaque_atlas.frag.spv"}, {"room.vert.spv","opaque_model.frag.spv"},
    {"probe.vert.spv","probe.frag.spv"}, {"depth.vert.spv",nullptr}, {"room.vert.spv","room.frag.spv"},
    {"room.vert.spv","opaque_sector.frag.spv"}, {"room.vert.spv","opaque_atlas.frag.spv"},
    {"glass.vert.spv","dust.frag.spv"}, {"glass.vert.spv","dust.frag.spv"},
    {"shadow_cutout.vert.spv","shadow_cutout.frag.spv"},
    {"screen.vert.spv","motion.frag.spv"}, {"moving.vert.spv","moving.frag.spv"},
    {"moving_actor.vert.spv","moving.frag.spv"}, {"screen.vert.spv","reconstructed.frag.spv"},
    {"screen.vert.spv","lighting_rays.frag.spv"}
};
static_assert(std::size(sources) == Pipelines::count);

inline void Scene::compile(const GPU& gpu, Format output, const std::function<void()>& pump) {
    // Publicação conjunta; os modos de diagnóstico são criados sob demanda.
    const fs::path shaders = SDL_GetBasePath();
    Pipelines next;
    std::array<size_t,Pipelines::count> pending;
    size_t missing = 0;
    for (size_t i = 0; i < size_t(Pass::LightingRays); ++i) {
        auto [first,fragment] = sources[i];
        auto& times = next.times[i];
        times[0] = fs::last_write_time(shaders / first);
        if (fragment) times[1] = fs::last_write_time(shaders / fragment);
        if (pipelines.values[i] && times == pipelines.times[i]) continue;
        if (i < size_t(Pass::Overdraw) || i == size_t(Pass::ShadowsCutout) || pipelines.values[i])
            pending[missing++] = i;
    }
    // Sem o cache de shaders do driver, compilar em série domina a partida.
    std::array<std::exception_ptr,Pipelines::count> failures;
    auto compileRange = [&](size_t begin, size_t end) {
        for (size_t n = begin; n < end; ++n) {
            const size_t i = pending[n];
            try { next.values[i] = createPipeline(gpu,Pass(i),output); }
            catch (...) { failures[i] = std::current_exception(); }
        }
    };
    if (pump && missing) {
        // O driver pode compilar por vários segundos na primeira abertura. Só a thread da janela lê eventos.
        auto work = std::async(std::launch::async,[&] { frameWorkers().run(missing,1,compileRange); });
        while (work.wait_for(std::chrono::milliseconds(16)) != std::future_status::ready) pump();
        work.get();
    } else frameWorkers().run(missing,1,compileRange);
    for (const auto& failure : failures)
        if (failure) std::rethrow_exception(failure);
    for (size_t i = 0; i < Pipelines::count; ++i)
        if (!next.values[i]) next.values[i] = std::move(pipelines.values[i]);
    pipelines = std::move(next);
}

inline vk::UniquePipeline Scene::createPipeline(const GPU& gpu, Pass pass, Format output, vk::PipelineLayout with) const {
    const auto& source = sources[size_t(pass)];
    const bool solid = pass == Pass::SolidShadows || pass == Pass::SolidDepth || pass == Pass::SolidSurfaces ||
                       pass == Pass::SolidProbe || pass == Pass::PlainSector || pass == Pass::Dwelling;
    // Recorte com a profundidade exata já gravada por Pass::Depth; ver Scene::drawDepth.
    const bool settled = pass == Pass::Settled;
    const bool behind = pass == Pass::SolidDepth || pass == Pass::OpaqueDepth;
    if (pass == Pass::SolidShadows) pass = Pass::Shadows;
    if (behind) pass = Pass::Depth;
    if (settled || pass == Pass::SolidSurfaces || pass == Pass::OpaqueAtlas || pass == Pass::OpaqueModel ||
        pass == Pass::PlainSector || pass == Pass::Dwelling)
        pass = Pass::Surfaces;
    if (pass == Pass::SolidProbe) pass = Pass::Probe;
    const vk::PipelineLayout used = with != vk::PipelineLayout{} ? with : *layout;
    auto shader = [&](const char* path) { return loadShader(gpu,path); };
    if (pass == Pass::Meter) {
        auto compute = shader(source.first);
        vk::ComputePipelineCreateInfo info{.stage = {.stage = vk::ShaderStageFlagBits::eCompute,
            .module = *compute, .pName = "main"}, .layout = used};
        return gpu.device->createComputePipelineUnique({}, info).value;
    }
    const bool surface = pass == Pass::Surfaces || pass == Pass::Actors, shadow = pass == Pass::Shadows,
               cube = pass == Pass::Probe || pass == Pass::ProbeActors || pass == Pass::Mirror;
    const bool prepass = pass == Pass::Depth;
    const bool shadowCutout = pass == Pass::ShadowsCutout;
    const bool pane = pass == Pass::Glass;
    const bool blendPass = pass == Pass::Blend;
    const bool countOverdraw = pass == Pass::Overdraw, lines = pass == Pass::DebugLines;
    const bool geometryDebug = countOverdraw || lines;
    const bool geometryPass = shadow || prepass || shadowCutout || surface || cube || pane || blendPass;
    const bool dustPass = pass == Pass::Dust;
    const bool cloudPass = pass == Pass::DustCloud;
    const bool program = pass == Pass::Television;
    const bool moving = pass == Pass::Moving, movingActors = pass == Pass::MovingActors;
    const bool depthTest = geometryPass || program;
    auto vs = shader(source.first);
    vk::UniqueShaderModule fs;
    if (source.fragment) fs = shader(source.fragment);
    vk::PipelineShaderStageCreateInfo shaders[] = {
        {.stage = vk::ShaderStageFlagBits::eVertex, .module = *vs, .pName = "main"},
        {.stage = vk::ShaderStageFlagBits::eFragment, .module = fs.get(), .pName = "main"}};
    const int mode = lines ? 2 : 1;
    vk::SpecializationMapEntry modeEntry{0, 0, sizeof(mode)};
    vk::SpecializationInfo variant{1, &modeEntry, sizeof(mode), &mode};
    if (geometryDebug || solid) shaders[0].pSpecializationInfo = shaders[1].pSpecializationInfo = &variant;
    vk::VertexInputBindingDescription vertexBindings[] = {
        {0, sizeof(Vertex), vk::VertexInputRate::eVertex}, {1, sizeof(Vertex), vk::VertexInputRate::eVertex}};
    vk::VertexInputAttributeDescription attributes[] = {
        {0, 0, Format::eR32G32B32Sfloat, offsetof(Vertex, position)},
        {3, 0, Format::eR32G32B32Sfloat, offsetof(Vertex, layer)},
        {6, 0, Format::eR8G8B8A8Unorm, offsetof(Vertex, night)},
        {1, 0, Format::eR32G32B32Sfloat, offsetof(Vertex, normal)},
        {2, 0, Format::eR32G32Sfloat, offsetof(Vertex, uv)},
        {4, 0, Format::eR8G8B8A8Unorm, offsetof(Vertex, day)},
        {5, 0, Format::eR8G8B8A8Unorm, offsetof(Vertex, dusk)},
        {7, 0, Format::eR8G8B8A8Unorm, offsetof(Vertex, lamp)}};
    const vk::VertexInputAttributeDescription glassAttributes[] = {
        attributes[0],attributes[3],attributes[4],attributes[1],attributes[2]};
    const vk::VertexInputAttributeDescription lineAttributes[] = {
        {0, 0, Format::eR32G32B32Sfloat, offsetof(DebugVertex, position)},
        {1, 0, Format::eR32G32B32Sfloat, offsetof(DebugVertex, color)},
        {2, 0, Format::eR32G32Sfloat, 0},
        {3, 0, Format::eR32G32B32Sfloat, 0},
        {6, 0, Format::eR8G8B8A8Unorm, 0}};
    const vk::VertexInputAttributeDescription depthAttributes[] = {
        attributes[0], attributes[1], attributes[2], attributes[4], attributes[5]};
    const vk::VertexInputAttributeDescription shadowCutoutAttributes[] = {
        attributes[0], attributes[1], attributes[2], attributes[4], attributes[7]};
    // O mesmo corpo neste quadro e no anterior.
    const vk::VertexInputAttributeDescription actorAttributes[] = {
        attributes[0], {1, 1, Format::eR32G32B32Sfloat, offsetof(Vertex, position)}};
    if (lines) vertexBindings[0].stride = sizeof(DebugVertex);
    vk::PipelineVertexInputStateCreateInfo vertex{
        .vertexBindingDescriptionCount = movingActors ? 2u : geometryPass || geometryDebug || moving ? 1u : 0u,
        .pVertexBindingDescriptions = vertexBindings,
        .vertexAttributeDescriptionCount = surface || cube || blendPass ? uint32_t(std::size(attributes)) :
                                           pane || geometryDebug || shadowCutout || shadow || prepass ? 5u : moving ? 3u :
                                           movingActors ? 2u : 0u,
        .pVertexAttributeDescriptions = lines ? lineAttributes : shadowCutout ? shadowCutoutAttributes :
                                        shadow || prepass ? depthAttributes :
                                        movingActors ? actorAttributes :
                                        pane || countOverdraw ? glassAttributes : attributes};
    vk::PipelineInputAssemblyStateCreateInfo assembly{
        .topology = lines ? vk::PrimitiveTopology::eLineList : vk::PrimitiveTopology::eTriangleList};
    vk::PipelineViewportStateCreateInfo window{.viewportCount = 1, .scissorCount = 1};
    vk::PipelineRasterizationStateCreateInfo raster{.polygonMode = vk::PolygonMode::eFill,
        .cullMode = vk::CullModeFlagBits::eNone, .depthBiasEnable = shadow || shadowCutout || behind,
        .depthBiasConstantFactor = behind ? -32.f : 1.5f, .depthBiasSlopeFactor = behind ? -1.5f : 1.5f, .lineWidth = 1};
    vk::PipelineMultisampleStateCreateInfo samples{.rasterizationSamples = vk::SampleCountFlagBits::e1};
    vk::PipelineDepthStencilStateCreateInfo depth{.depthTestEnable = depthTest,
                                                   .depthWriteEnable = (geometryPass && !blendPass && !settled) || program,
                                                   // A câmera usa z invertido; sombras e sonda, não.
                                                   .depthCompareOp = settled ? vk::CompareOp::eEqual :
                                                       shadow || shadowCutout || cube ?
                                                       vk::CompareOp::eLess : vk::CompareOp::eGreater};
    using C = vk::ColorComponentFlagBits;
    vk::PipelineColorBlendAttachmentState rgba{.colorWriteMask = C::eR | C::eG | C::eB | C::eA};
    vk::PipelineColorBlendAttachmentState attachments[] = {rgba, rgba, rgba};
    if (dustPass || countOverdraw) {
        attachments[0].blendEnable = true;
        attachments[0].srcColorBlendFactor = vk::BlendFactor::eOne;
        attachments[0].dstColorBlendFactor = vk::BlendFactor::eOne;
    }
    if (cloudPass) {
        attachments[0].blendEnable = true;
        attachments[0].srcColorBlendFactor = vk::BlendFactor::eSrcAlpha;
        attachments[0].dstColorBlendFactor = vk::BlendFactor::eOneMinusSrcAlpha;
        attachments[0].colorBlendOp = vk::BlendOp::eAdd;
        attachments[0].srcAlphaBlendFactor = vk::BlendFactor::eOne;
        attachments[0].dstAlphaBlendFactor = vk::BlendFactor::eOneMinusSrcAlpha;
        attachments[0].alphaBlendOp = vk::BlendOp::eAdd;
    }
    if (blendPass) {
        attachments[0].blendEnable = true;
        attachments[0].srcColorBlendFactor = vk::BlendFactor::eSrcAlpha;
        attachments[0].dstColorBlendFactor = vk::BlendFactor::eOneMinusSrcAlpha;
        attachments[0].colorBlendOp = vk::BlendOp::eAdd;
        attachments[0].srcAlphaBlendFactor = vk::BlendFactor::eOne;
        attachments[0].dstAlphaBlendFactor = vk::BlendFactor::eOneMinusSrcAlpha;
        attachments[0].alphaBlendOp = vk::BlendOp::eAdd;
    }
    Format formats[] = {hdrFormat, materialFormat, materialFormat};
    if (pass == Pass::Resolve) {
        formats[0] = output;
        formats[1] = historyFormat;
    }
    if (pass == Pass::Reconstructed) formats[0] = output;
    if (pass == Pass::Motion || moving || movingActors) formats[0] = Format::eR16G16Sfloat;
    if (pane) formats[0] = materialFormat;
    uint32_t count = shadow || prepass || shadowCutout ? 0u : surface ? 3u : pane || pass == Pass::Resolve ? 2u : 1u;
    vk::PipelineColorBlendStateCreateInfo blend{.attachmentCount = count, .pAttachments = attachments};
    // O espelho e os passes da câmera trocam o descarte de faces por faixa.
    vk::DynamicState states[] = {vk::DynamicState::eViewport, vk::DynamicState::eScissor, vk::DynamicState::eCullMode};
    vk::PipelineDynamicStateCreateInfo dynamic{.dynamicStateCount = (pass == Pass::Mirror || pass == Pass::Surfaces || prepass) ? 3u : 2u, .pDynamicStates = states};
    vk::PipelineRenderingCreateInfo target{.colorAttachmentCount = count,
        .pColorAttachmentFormats = formats, .depthAttachmentFormat = depthTest ? depthFormat : Format::eUndefined};
    vk::GraphicsPipelineCreateInfo info{.pNext = &target, .stageCount = fs ? 2u : 1u, .pStages = shaders,
        .pVertexInputState = &vertex, .pInputAssemblyState = &assembly, .pViewportState = &window,
        .pRasterizationState = &raster, .pMultisampleState = &samples, .pDepthStencilState = &depth,
        .pColorBlendState = &blend, .pDynamicState = &dynamic, .layout = used};
    return gpu.device->createGraphicsPipelineUnique({}, info).value;
}
}
