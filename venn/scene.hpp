#pragma once

#include "gpu.hpp"
#include "exploration.hpp"
#include "bounce.hpp"
#include "mesh.hpp"
#include "visibility.hpp"
#include "editor.hpp"
#include "dust.hpp"
#include "screen_lights.hpp"
#include "packages.hpp"
#include "../scene/vertex.hpp"
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <array>
#include <bit>
#include <cfloat>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <algorithm>
#include <atomic>
#include <semaphore>
#include <thread>

namespace venn {
namespace fs = std::filesystem;

struct Header {
    char magic[4];
    uint32_t vertices, indices, opaqueIndices, layers, side;
    glm::vec3 eye, target, lamp;
    std::array<glm::vec3,3> sun;
    float fov;
    uint32_t bodies, batches;
    glm::uvec3 grid;
    uint32_t resident, doors, unused, zones;
    glm::vec2 origin;
};
// VOL1: lugar de uma casa no atlas de luz, em células de 25 cm.
struct LightVolume {
    glm::vec2 origin;
    uint32_t at, width, depth;
};
constexpr size_t volumeLimit = 64;
// Camadas do atlas da casa (0..191); repetido em light.slang e finishes.cpp.
constexpr uint32_t atlasLayerLimit = 192;
// Disposição std140 de Frame em light.slang; cada quadro em voo possui sua cópia.
struct Uniforms {
    glm::mat4 viewProjection, inverseVP, previousVP, sunVP;
    std::array<glm::mat4,2> sunFarVP;
    glm::mat4 flashVP;
    glm::vec4 eyeExposure, lamp, sun, beam;
    glm::vec4 effects, screen, projection, air, meter, probeCenter, daylight, weather;
    decltype(View::motion) motion;
    glm::vec4 sunScale, probeExtent, exterior, lightGrid;
    std::array<glm::ivec4,atlasLayerLimit/4> pages;
    glm::ivec4 debug{};
    FinishData finish;
    glm::vec4 dustFeet{}, dustMotion{};
    std::array<glm::vec4, dust::breachFloats> dustBreach{};
    glm::vec4 bloom{};
    glm::vec4 lampColor;
    glm::vec4 bounce; // Z: peso do segundo campo.
    decltype(View::motion) previousMotion;
    glm::vec4 previousAir; // Tempo, rajada e chuva do quadro anterior; W: reinício.
    glm::vec4 output;      // Largura e altura da saída, deslocamento subpixel.
    std::array<glm::ivec4,volumeLimit> volumes;
    std::array<glm::vec4,volumeLimit> volumeLight;
};
static_assert(std::endian::native == std::endian::little);
static_assert(sizeof(Header) == 144 && sizeof(LightVolume) == 20 && sizeof(Uniforms) == 10992);
static_assert(offsetof(Uniforms, eyeExposure) == 448 && offsetof(Uniforms, meter) == 576 &&
              offsetof(Uniforms, motion) == 640 && offsetof(Uniforms, pages) == 2752 &&
              offsetof(Uniforms, finish) == 3536 && offsetof(Uniforms, dustFeet) == 6528 &&
              offsetof(Uniforms, lampColor) == 6832 && offsetof(Uniforms, volumes) == 8944);
static_assert(sizeof(glm::mat4) + sizeof(Studio::Transform) == 96); // Placement em wind.slang.
enum class Pass { Shadows, Surfaces, Probe, Lighting, Blend, Dust, DustCloud, Glass, Meter, Resolve,
                  Television, Depth, Actors, ProbeActors, Mirror, Overdraw, DebugLines, ShadowsCutout,
                  Motion, Moving, MovingActors, Reconstructed, LightingRays };
struct DebugVertex { glm::vec3 position, color; };
constexpr auto hdrFormat = Format::eB10G11R11UfloatPack32;
constexpr auto materialFormat = Format::eR8G8B8A8Unorm;
constexpr auto historyFormat = Format::eR16G16B16A16Sfloat;
constexpr uint32_t textureCount = 15;
constexpr uint32_t bindingCount = textureCount+20, samplerCount = bindingCount-4;
constexpr uint32_t nativeLayerLimit = std::extent_v<decltype(FinishData::materials)>;
constexpr vk::Extent2D probeSize{256,256};
constexpr vk::Extent2D valleySize{4096,1536};
constexpr glm::vec3 cubeDirections[] = {{1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1}};
constexpr glm::vec3 cubeUp[] = {{0,-1,0},{0,-1,0},{0,0,1},{0,0,-1},{0,-1,0},{0,-1,0}};
constexpr vk::Extent2D lampSize{768, 768}, beamSize{1536, 1536};
constexpr float lampNear = .42f, lampFar = 12.f, probeFar = 36.f;
// Luminárias fixas com sombra: uma reserva de cubos, todos com a mesma escala de profundidade,
// que passa às luzes mais próximas. O jogo reserva só os que o pacote usa; o editor, todos, porque nele surgem luzes novas.
constexpr size_t cubeLimit = 24;
constexpr vk::Extent2D fixedSize{512, 512};
constexpr float fixedNear = .05f, fixedFar = 12.f; // repetidos em penumbra.slang; 12 m é o maior alcance de uma luz
constexpr vk::Extent2D shadowSize{4096, 4096}, farShadowSize{2048, 2048};
// Meia largura do mapa de sol próximo e dos dois largos, e quanto a vista anda antes de refazê-los.
// Sem exterior há só o próximo, ajustado à casa.
constexpr float sunHalf = 20, sunDrift = 3;
constexpr std::array<glm::vec2,2> sunFarHalf{glm::vec2{72,12},glm::vec2{0,28}}; // o último cobre o alcance da vista
// Planos da câmera; o z invertido em ponto flutuante mantém a precisão relativa em toda a distância.
constexpr float cameraNear = .025f, cameraFar = 1000.f;
constexpr auto pixelStages = vk::ShaderStageFlagBits::eFragment | vk::ShaderStageFlagBits::eCompute;
constexpr auto depthStages = Stage::eEarlyFragmentTests | Stage::eLateFragmentTests;

inline void viewport(vk::CommandBuffer cmd, vk::Extent2D extent, vk::Rect2D area = {}, float nearest = 0) {
    cmd.setViewport(0, vk::Viewport{0, 0, float(extent.width), float(extent.height), nearest, 1});
    cmd.setScissor(0, area.extent.width ? area : vk::Rect2D{{0, 0}, extent});
}

inline void mipmaps(vk::CommandBuffer cmd, const Image& image, vk::Extent2D extent,
                    vk::ImageSubresourceRange range, bool rendered = false) {
    const auto layers = range.layerCount, first = range.baseArrayLayer;
    vk::Offset3D size{int(extent.width), int(extent.height), 1};
    for (uint32_t i = 0; i < image.range.levelCount; ++i) {
        vk::ImageSubresourceRange mip{Aspect::eColor, i, 1, first, layers};
        if (rendered && !i)
            transition(cmd, image.handle, mip, Layout::eColorAttachmentOptimal, Layout::eTransferSrcOptimal,
                       Stage::eColorAttachmentOutput, Access::eColorAttachmentWrite, Stage::eTransfer, Access::eTransferRead);
        else
            transition(cmd, image.handle, mip, Layout::eTransferDstOptimal, Layout::eTransferSrcOptimal,
                       Stage::eTransfer, Access::eTransferWrite, Stage::eTransfer, Access::eTransferRead);
        if (i+1 < image.range.levelCount) {
            vk::ImageBlit blit{.srcSubresource = {Aspect::eColor, i, first, layers},
                               .dstSubresource = {Aspect::eColor, i + 1, first, layers}};
            blit.srcOffsets[1] = size;
            size.x = std::max(size.x/2, 1);
            size.y = std::max(size.y/2, 1);
            blit.dstOffsets[1] = size;
            cmd.blitImage(image.handle, Layout::eTransferSrcOptimal, image.handle,
                          Layout::eTransferDstOptimal, blit, vk::Filter::eLinear);
        }
    }
    transition(cmd, image.handle, range, Layout::eTransferSrcOptimal, Layout::eShaderReadOnlyOptimal,
               Stage::eTransfer, Access::eTransferRead | Access::eTransferWrite,
               Stage::eFragmentShader, Access::eShaderSampledRead);
}

inline void uploadTexture(vk::CommandBuffer cmd, const Image& image, vk::Buffer staging,
                          uint64_t offset, vk::Extent2D extent, uint32_t first = 0, uint32_t count = 0) {
    auto range = image.range;
    range.baseArrayLayer = first;
    if (count) range.layerCount = count;
    transition(cmd, image.handle, range, Layout::eUndefined, Layout::eTransferDstOptimal,
               Stage::eFragmentShader, Access::eShaderSampledRead, Stage::eTransfer, Access::eTransferWrite);
    vk::BufferImageCopy region{.bufferOffset = offset,
        .imageSubresource = {Aspect::eColor, 0, first, range.layerCount}, .imageExtent = {extent.width, extent.height, 1}};
    cmd.copyBufferToImage(staging, image.handle, Layout::eTransferDstOptimal, region);
    mipmaps(cmd, image, extent, range);
}

// Cadeia completa de mips em BC7: 16 bytes por bloco 4x4, até o nível de 1x1.
constexpr size_t blockBytes(vk::Extent2D extent) {
    size_t bytes = 0;
    for (uint32_t i = 0; i < uint32_t(std::bit_width(std::max(extent.width,extent.height))); ++i)
        bytes += size_t((std::max(extent.width>>i,1u)+3)/4)*((std::max(extent.height>>i,1u)+3)/4)*16;
    return bytes;
}

// Cada par de cor e normal ocupa um só intervalo em VG10.
struct TextureStream {
    static constexpr uint32_t capacity = 32;
    static constexpr vk::Extent2D pageSize{1024,1024};
    static constexpr size_t pairBytes = 2*blockBytes(pageSize);
    std::array<Buffer,2> staging{Buffer(MemoryKind::Upload),Buffer(MemoryKind::Upload)};
    std::array<uint32_t,capacity> slots{};
    uint32_t resident{}, pending{}, buffer{}, uploads{}, evictions{};
    uint32_t layers{};
    std::counting_semaphore<2> wake{0};
    enum class Status { Idle, Reading, Ready, Failed };
    std::atomic<Status> status{Status::Idle};
    std::jthread reader;

    ~TextureStream() {
        if (reader.joinable()) {
            reader.request_stop();
            wake.release();
        }
    }

    void start(const GPU& gpu, std::ifstream file, size_t offset, uint32_t first, uint32_t count) {
        resident = first;
        layers = std::min(count, atlasLayerLimit);
        for (auto& b : staging)
            b.create(gpu, pairBytes, vk::BufferUsageFlagBits::eTransferSrc,
                     VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);
        reader = std::jthread([this, file = std::move(file), offset](std::stop_token stop) mutable {
            for (;;) {
                wake.acquire();
                if (stop.stop_requested()) return;
                file.seekg(offset + size_t(pending-resident)*pairBytes);
                file.read(static_cast<char*>(staging[buffer].mapped), pairBytes);
                status.store(file ? Status::Ready : Status::Failed, std::memory_order_release);
            }
        });
    }

    // `visible` chama a função recebida com a camada e a caixa de cada lote à vista.
    template<class Visible>
    void update(vk::CommandBuffer cmd, Uniforms& data, const Image& color, const Image& normal, Visible&& visible) {
        auto page = [&](uint32_t i) -> int& { return data.pages[i/4][i%4]; };
        const uint32_t atlas = std::min(layers, atlasLayerLimit);
        std::array<float,atlasLayerLimit> cost;
        constexpr float absent = 1e10f;
        cost.fill(absent);
        for (uint32_t i = 0; i < atlasLayerLimit; ++i)
            // Camadas além do atlas apontam para a residente 0, sem amostrar fora dele.
            page(i) = i < resident ? int(i) : i < atlas ? int(resident)-int(i)-1 : 0;
        visible([&](uint32_t layer, const Bounds& box) {
            uint32_t source = layer;
            if (layer >= 6 && layer < nativeLayerLimit && data.finish.flags.x > 0) {
                const auto& material = data.finish.materials[layer];
                if (material.params.w > 0.f && material.tint.w != 0.f) {
                    const int selected = int(std::lround(std::abs(material.tint.w))) - 1;
                    if (selected >= 0 && selected < int(atlas)) source = uint32_t(selected);
                }
            }
            if (source < resident || source >= atlas) return;
            auto d = glm::max(glm::abs(box.center-glm::vec3(data.eyeExposure))-box.half, glm::vec3(0));
            cost[source] = std::min(cost[source],glm::dot(d,d));
        });
        // Margem de troca: não alternar texturas de móveis quase equidistantes.
        uint32_t victim = 0;
        for (uint32_t i = 0; i < capacity; ++i) {
            auto id = slots[i];
            if (!id) { victim = i; continue; }
            page(id) = int(resident+i);
            if (cost[id] < absent) cost[id] *= .8f;
            if (slots[victim] && cost[id] > cost[slots[victim]]) victim = i;
        }
        auto state = status.load(std::memory_order_acquire);
        if (state == Status::Failed) throw std::runtime_error("Falha lendo página de casa.vig");
        if (state == Status::Reading) return;
        auto& old = slots[victim];
        if (state == Status::Ready) {
            if (cost[pending] < cost[old]) {
                auto& b = staging[buffer];
                check(vmaFlushAllocation(b.allocator,b.memory,0,pairBytes));
                uploadBlocks(cmd,color,b.handle,0,pageSize,resident+victim,1);
                uploadBlocks(cmd,normal,b.handle,pairBytes/2,pageSize,resident+victim,1);
                if (old) {
                    page(old) = int(resident)-int(old)-1;
                    ++evictions;
                }
                old = pending;
                page(old) = int(resident+victim);
                ++uploads;
                // No máximo um envio por quadro. Com dois quadros em voo,
                // a cerca já liberou o outro buffer antes da próxima leitura.
                buffer ^= 1;
            }
            status.store(Status::Idle,std::memory_order_relaxed);
            return;
        }
        uint32_t best = atlas;
        for (uint32_t i = resident; i < atlas; ++i)
            if (page(i) < 0 && cost[i] < absent && (best == atlas || cost[i] < cost[best])) best = i;
        if (best < atlas && cost[best] < cost[old]) {
            pending = best;
            status.store(Status::Reading,std::memory_order_relaxed);
            wake.release();
        }
    }
};

// Limites em pixels do mapa ortográfico. Incluir a posição antiga e a nova
// evita deixar a sombra de uma porta depois que ela sai do recorte.
struct SunRegion {
    glm::vec2 low{FLT_MAX}, high{0};

    void include(const Bounds& b, const glm::mat4& vp, vk::Extent2D size) {
        const glm::vec2 scale = .5f * glm::vec2(size.width,size.height);
        auto center = (glm::vec2(vp * glm::vec4(b.center,1)) + 1.f) * scale;
        auto half = (glm::abs(glm::vec2(vp[0])) * b.half.x + glm::abs(glm::vec2(vp[1])) * b.half.y +
                     glm::abs(glm::vec2(vp[2])) * b.half.z) * scale + 1.f;
        low = glm::min(low,center-half);
        high = glm::max(high,center+half);
    }

    vk::Rect2D area(vk::Extent2D size) const {
        auto a = glm::ivec2(glm::clamp(low,glm::vec2(0),glm::vec2(size.width,size.height)));
        auto b = glm::ivec2(glm::ceil(glm::min(high,glm::vec2(size.width,size.height))));
        if (a.x >= b.x || a.y >= b.y) return {};
        return {{a.x,a.y},{uint32_t(b.x-a.x),uint32_t(b.y-a.y)}};
    }
};

// Um mapa de sombra do sol e o trecho dele a refazer.
struct SunMap {
    vk::Extent2D size;
    glm::mat4 vp{0};
    SunRegion wind, dirty;
    glm::vec3 direction{};
    glm::vec2 center{FLT_MAX}; // No plano do sol.
    float half = 0;            // Zero: ajustado à cena.

    void include(const Bounds& b) { dirty.include(b,vp,size); }
};

// Cubo de sombra emprestado a uma luz do mapa.
struct Cube {
    int light = -1;
    glm::vec4 place{};     // xyz e raio desenhados; raio zero: nunca desenhada
    float range{};         // mudanças além deste alcance não marcam faces
    uint8_t dirty = 0x3f, drawn = 0;
    std::array<uint32_t,6> age{};
};

struct Pipelines {
    static constexpr size_t count = size_t(Pass::LightingRays) + 1;
    std::array<vk::UniquePipeline,count> values;
    std::array<std::array<fs::file_time_type,2>,count> times{};
    vk::Pipeline operator[](Pass pass) const { return values[size_t(pass)].get(); }
};

struct BatchWork {
    uint32_t visible{}, shadows{}, probes{};
};

// Junta faixas contíguas de índices num só desenho.
struct Run {
    vk::CommandBuffer cmd;
    uint32_t start = 0, end = 0;

    void add(IndexRange range) {
        if (range.first != end) {
            flush();
            start = range.first;
        }
        end = range.first+range.count;
    }
    void flush() {
        if (end > start) cmd.drawIndexed(end-start,1,start,0,0);
        start = end;
    }
};

struct Scene {
    TextureStream stream;
    Header header{};
    std::vector<BatchWork> work;
    std::vector<Batch> batches;
    std::vector<MeshLevels> levels; // Um por lote.
    std::vector<Bounds> bounds;
    Visibility camera, light;
    glm::vec3 probeCenter{};
    std::array<bool,6> lampWind{};
    std::array<bool,6> lampDirty{};
    Buffer geometry{MemoryKind::Geometry};
    Buffer exposure{MemoryKind::Upload};
    Image albedo{MemoryKind::SceneTextures}, normals{MemoryKind::SceneTextures}, valley{MemoryKind::SceneTextures};
    Image smallColor{MemoryKind::SceneTextures}, smallNormal{MemoryKind::SceneTextures};
    Image shadow{MemoryKind::Shadows}, lampShadow{MemoryKind::Shadows};
    Image probe{MemoryKind::Lighting}, probeDepth{MemoryKind::Lighting}, irradiance{MemoryKind::Lighting};
    std::vector<LightVolume> volumes; // Uma por casa.
    Sectors sectors;
    ScreenLights lights;
    std::array<Image,2> bounce{Image{MemoryKind::Lighting},Image{MemoryKind::Lighting}}; // Campo exibido e o próximo.
    Studio studio;
    std::unique_ptr<Buffer> models;
    Image modelColor{MemoryKind::SceneTextures}, modelNormal{MemoryKind::SceneTextures};
    std::array<const WorldMesh*,3> worldMeshes{};
    uint32_t movingTurn{}; // Quadro da vez, de 0 a 2, em dirtyMoving.
    std::unique_ptr<WorldMesh> remnants;
    std::array<vk::UniqueImageView, 6> lampFaces, probeFaces;
    Image fixedShadow{MemoryKind::Shadows};
    std::vector<vk::UniqueImageView> fixedFaces;
    std::vector<Cube> cubes;
    std::vector<int16_t> cubeOf;       // Por luz: o cubo dela ou -1.
    std::vector<float> cubeStrength;   // Por luz: 1 quando o cubo já está inteiro; sobe aos poucos.
    std::vector<std::pair<float,int>> claims;
    glm::mat4 lampProjection;
    SunMap sun{shadowSize};
    std::array<SunMap,2> sunFar{SunMap{farShadowSize},SunMap{farShadowSize}};
    Image farShadow{MemoryKind::Shadows};
    std::array<vk::UniqueImageView,2> farFaces;
    glm::vec4 sunScale{};
    double sunTime = -1, lampTime = -1;
    uint32_t farTurn = 0;
    float cachedBulb = 0;
    vk::UniqueSampler surfaceSampler, depthSampler, pointSampler, linearSampler, probeSampler;
    vk::UniqueDescriptorSetLayout sets;
    vk::UniqueDescriptorPool descriptors;
    vk::UniquePipelineLayout layout;
    Pipelines pipelines;
    fs::path base;

    void createBindings(const GPU& gpu) {
        constexpr auto type = vk::DescriptorType::eCombinedImageSampler;
        constexpr auto uniform = vk::DescriptorType::eUniformBuffer;
        constexpr auto storage = vk::DescriptorType::eStorageBuffer;
        vk::DescriptorSetLayoutBinding bindings[bindingCount];
        for (uint32_t i = 0; i < textureCount; ++i)
            bindings[i] = vk::DescriptorSetLayoutBinding{i, type, 1, pixelStages};
        bindings[textureCount] = {textureCount, uniform, 1, pixelStages | vk::ShaderStageFlagBits::eVertex};
        bindings[textureCount + 1] = {textureCount + 1, storage, 1, pixelStages};
        // A névoa lê em computação a luz indireta e todas as sombras.
        constexpr auto volumeStages = vk::ShaderStageFlagBits::eVertex | vk::ShaderStageFlagBits::eCompute;
        bindings[textureCount + 2] = {textureCount + 2, type, 1, volumeStages};
        for (uint32_t i = textureCount + 3; i < std::size(bindings); ++i)
            bindings[i] = {i, type, 1, i < textureCount + 10 ? pixelStages : volumeStages};
        // Luzes do quadro, listas da grade e sombra distante do sol.
        bindings[textureCount + 12] = {textureCount + 12, storage, 1, pixelStages};
        bindings[textureCount + 13] = {textureCount + 13, storage, 1, pixelStages};
        bindings[textureCount + 14] = {textureCount + 14, type, 1, pixelStages};
        // Cor e normal do elenco.
        bindings[textureCount + 15] = {textureCount + 15, type, 1, pixelStages};
        bindings[textureCount + 16] = {textureCount + 16, type, 1, pixelStages};
        // Volume da névoa e profundidade sem os vidros.
        for (uint32_t i = textureCount + 17; i < bindingCount; ++i) bindings[i] = {i, type, 1, pixelStages};
        sets = gpu.device->createDescriptorSetLayoutUnique({.bindingCount = uint32_t(std::size(bindings)), .pBindings = bindings});
        vk::DescriptorPoolSize sizes[] = {{type, 2 * samplerCount}, {uniform, 2}, {storage, 6}};
        descriptors = gpu.device->createDescriptorPoolUnique({.maxSets = 2, .poolSizeCount = 3, .pPoolSizes = sizes});
        vk::PushConstantRange constants{vk::ShaderStageFlagBits::eVertex, 0, sizeof(glm::mat4)+sizeof(Studio::Transform)};
        layout = gpu.device->createPipelineLayoutUnique({.setLayoutCount = 1, .pSetLayouts = &*sets,
            .pushConstantRangeCount = 1, .pPushConstantRanges = &constants});
    }

    // Caixa de uma casa do atlas de luz e o que conta para a luz dela: tudo, quando há uma só.
    Bounds box(size_t volume) const {
        const auto& v = volumes[volume];
        const glm::vec3 half = glm::vec3(v.width,header.grid.y,v.depth)*.125f;
        return {glm::vec3(v.origin.x,0,v.origin.y)+half,half};
    }
    bool holds(size_t volume, glm::vec3 place, float reach) const {
        return volumes.size() == 1 || box(volume).distance(place) < reach;
    }
    bool holds(size_t volume, const Body& body) const {
        constexpr float margin = 4; // Muros e vizinhos junto da parede também fecham o céu.
        return holds(volume,{body.center.x,1.f,body.center.y},margin+glm::length(body.half));
    }
    std::vector<NavSlab> held(size_t volume, const std::vector<NavSlab>& slabs) const {
        std::vector<NavSlab> out;
        for (const auto& s : slabs) {
            const auto center = (s.low+s.high)*.5f, half = (s.high-s.low)*.5f;
            if (holds(volume,Body{center,half,{1,0},s.bottom,s.top})) out.push_back(s);
        }
        return out;
    }

    void bindGeometry(vk::CommandBuffer cmd) const {
        cmd.bindVertexBuffers(0, vk::Buffer(geometry.handle), vk::DeviceSize(0));
        cmd.bindIndexBuffer(geometry.handle, header.vertices * sizeof(Vertex), vk::IndexType::eUint32);
    }

    void uploadModels(const GPU& gpu) {
        gpu.queue.waitIdle();
        models.reset();
        modelColor.reset();
        modelNormal.reset();
        auto payload = std::move(studio.payload);
        studio.levels.clear();
        studio.glazed.assign(studio.models.size(),0);
        if (studio.models.empty()) return;
        std::vector<uint32_t> simpler;
        if (studio.meshBytes) {
            const auto* mesh = payload.data()+studio.offset;
            std::vector<MeshSource> sources;
            for (const auto& m : studio.models) sources.push_back({{m.first,m.count},false});
            auto reduced = simplify({reinterpret_cast<const Vertex*>(mesh),studio.vertexBytes/sizeof(Vertex)},
                {reinterpret_cast<const uint32_t*>(mesh+studio.vertexBytes),
                 (studio.meshBytes-studio.vertexBytes)/sizeof(uint32_t)},sources);
            // Modelo com vidro: algum vértice referenciado tem o terceiro byte de lamp acima de 127.
            const auto* vertices = reinterpret_cast<const Vertex*>(mesh);
            const auto* indices = reinterpret_cast<const uint32_t*>(mesh+studio.vertexBytes);
            for (size_t k = 0; k < studio.models.size(); ++k) {
                const auto& m = studio.models[k];
                for (uint32_t j = m.first; j < m.first+m.count && !studio.glazed[k]; ++j)
                    studio.glazed[k] |= uint8_t(((vertices[indices[j]].lamp >> 16) & 0xff) > 127);
            }
            studio.levels = std::move(reduced.levels);
            simpler = std::move(reduced.indices);
        }
        const size_t simplerBytes = simpler.size()*sizeof(uint32_t), meshBytes = studio.meshBytes+simplerBytes;
        const size_t colors = studio.materials*Studio::tileBytes, size = meshBytes + 2*colors;
        const auto layers = uint32_t(studio.materials);
        Buffer staging{MemoryKind::Upload};
        staging.create(gpu,size,vk::BufferUsageFlagBits::eTransferSrc,
            VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);
        auto* dst = static_cast<std::byte*>(staging.mapped);
        if (studio.meshBytes) std::memcpy(dst,payload.data()+studio.offset,studio.meshBytes);
        dst += studio.meshBytes;
        if (simplerBytes) std::memcpy(dst,simpler.data(),simplerBytes);
        dst += simplerBytes;
        std::memcpy(dst,payload.data()+studio.offset+studio.meshBytes,2*colors);
        check(vmaFlushAllocation(staging.allocator,staging.memory,0,size));
        if (meshBytes) {
            models = std::make_unique<Buffer>(MemoryKind::Geometry);
            models->create(gpu,meshBytes,vk::BufferUsageFlagBits::eTransferDst |
                           vk::BufferUsageFlagBits::eVertexBuffer | vk::BufferUsageFlagBits::eIndexBuffer);
        }
        constexpr auto usage = Usage::eSampled | Usage::eTransferDst | Usage::eTransferSrc;
        constexpr vk::Extent2D tile{256,256};
        modelColor.create(gpu,tile,Format::eR8G8B8A8Srgb,usage,9,layers,false,1,true);
        modelNormal.create(gpu,tile,Format::eR8G8B8A8Unorm,usage,9,layers,false,1,true);
        auto cmd = gpu.allocate();
        cmd.begin({.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
        if (meshBytes) cmd.copyBuffer(staging.handle,models->handle,vk::BufferCopy{0,0,meshBytes});
        uploadTexture(cmd,modelColor,staging.handle,meshBytes,tile);
        uploadTexture(cmd,modelNormal,staging.handle,meshBytes+layers*Studio::tileBytes,tile);
        vk::MemoryBarrier2 ready{.srcStageMask = Stage::eTransfer, .srcAccessMask = Access::eTransferWrite,
            .dstStageMask = Stage::eVertexInput, .dstAccessMask = Access::eIndexRead | Access::eVertexAttributeRead};
        cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &ready});
        cmd.end();
        gpu.queue.submit(vk::SubmitInfo{.commandBufferCount = 1, .pCommandBuffers = &cmd});
        gpu.queue.waitIdle();
        gpu.device->freeCommandBuffers(*gpu.pool,cmd);
    }

    // Refazer todas as sombras das luzes da casa após uma mudança de geometria.
    void relight() {
        lampTime = -1;
        for (auto& cube : cubes) cube.dirty = 0x3f;
    }
    void resun() {
        sun.direction = {};
        for (auto& map : sunFar) map.direction = {};
    }
    void dirtySun(const Bounds& b) {
        sun.include(b);
        if (sectors.active()) for (auto& map : sunFar) map.include(b);
    }
    // Quem se move na rua suja a sombra de perto e, a meia distância, só o mapa de 72 m, um quadro em cada três: a folga
    // cobre o que ele andou desde o último. Quem some (`gone`) não espera a vez.
    void dirtyMoving(const Bounds& b, glm::vec3 eye, bool gone = false) {
        sun.include(b);
        const float away = glm::distance(b.center,eye);
        if (away < 25.f) {
            dirtyFixed(b);
            dirtyLamp(b);
        }
        if (sectors.active() && (gone || movingTurn == 0) && away > 15.f && away < movingShadow + 2.f)
            sunFar[0].include({b.center,b.half+.8f});
    }

    // Marca as faces das luminárias fixas cuja pirâmide a caixa pode tocar.
    void dirtyFixed(const Bounds& b) {
        for (auto& cube : cubes) {
            if (cube.place.w == 0.f || cube.dirty == 0x3f) continue;
            const auto d = b.center - glm::vec3(cube.place);
            const auto gap = glm::max(glm::abs(d) - b.half,glm::vec3(0));
            if (glm::dot(gap,gap) > cube.range*cube.range) continue;
            for (int face = 0; face < 6; ++face) {
                const int a = face/2;
                const float reach = (face & 1 ? -d[a] : d[a]) + b.half[a];
                if (reach > 0 && gap[(a+1)%3] <= reach && gap[(a+2)%3] <= reach) cube.dirty |= uint8_t(1u << face);
            }
        }
    }

    void dirtyLamp(const Bounds& b) {
        if (lampTime < 0) return;
        const auto center = header.lamp + glm::vec3(0,cachedBulb,0);
        for (size_t face = 0; face < lampFaces.size(); ++face)
            if (!lampDirty[face])
                lampDirty[face] = Frustum(lampProjection *
                    glm::lookAt(center,center+cubeDirections[face],cubeUp[face])).sees(b);
    }

    // Refazer só as sombras que cada corpo da malha alcança.
    void dirty(const WorldMesh* mesh, const glm::vec3* eye = nullptr) {
        if (!mesh) return;
        for (const auto& part : mesh->parts) {
            if (eye && sectors.active()) { dirtyMoving(part.bounds,*eye); continue; }
            dirtySun(part.bounds);
            dirtyLamp(part.bounds);
            dirtyFixed(part.bounds);
        }
    }

    void place(const decltype(View::motion)& motion, const decltype(View::motion)& previous) {
        for (size_t i = 0; i < batches.size(); ++i) {
            const auto& b = batches[i];
            if (!b.motion || b.motion > header.doors+2 || motion[b.motion-1] == previous[b.motion-1]) continue;
            Bounds old = bounds[i];
            bounds[i].place(b, motion[b.motion-1]);
            dirtySun(old);
            dirtySun(bounds[i]);
            dirtyFixed(old);
            dirtyFixed(bounds[i]);
            dirtyLamp(old);
            dirtyLamp(bounds[i]);
        }
    }

    // O que a câmera principal vê, e com que nível de detalhe, vale para todos os seus passes.
    void select(const glm::mat4& vp, glm::vec3 eye, vk::Extent2D size) {
        const float deviation = studio.distances.detail*pixelSize(vp,float(size.width),float(size.height));
        const Frustum frustum(vp);
        camera.select(batches,bounds,frustum,eye,deviation,studio.distances.facade,
                      sectors.active() ? sectors.view() : FLT_MAX);
        if (sectors.active()) sectors.gather(frustum,camera);
        camera.hide(bounds,levels);
        if (sectors.active()) sectors.cull(camera);
        for (auto& item : studio.instances)
            item.level = settle(item.level,deviation*item.bounds.distance(eye)/item.transform.positionScale.w);
        for (auto& piece : studio.fleet)
            piece.level = settle(piece.level,deviation*piece.bounds.distance(eye)/piece.now.positionScale.w);
    }

    // Unir vizinhos visíveis sem criar uma lista de comandos por câmera.
    // A câmera principal também descarta os lotes cobertos pelas paredes.
    // Lâmpada, lanterna e sonda passam em `from` as paredes vistas do seu próprio centro.
    // `deviation` é o desvio tolerado a 1 m desse centro; no sol, sem `from`, a qualquer distância.
    bool drawVisible(vk::CommandBuffer cmd, const glm::mat4& vp, Pass pass, float deviation = 0,
                     const Visibility* from = nullptr) {
        Frustum frustum(vp);
        auto allowed = [&](const Bounds& b) { return from ? deviation*b.distance(from->eye) : deviation; };
        Run run{cmd};
        bool wind = false;
        for (size_t i = 0; i < batches.size(); ++i) {
            if (batches[i].glass() || (pass == Pass::Surfaces ? camera.status[i] != Visibility::Visible :
                batches[i].skipped() || !frustum.sees(bounds[i]) || (from && from->covers(bounds[i])))) continue;
            run.add(levels[i][pass == Pass::Surfaces ? camera.level[i] : coarsest(allowed(bounds[i]))]);
            if (batches[i].motion == header.doors+3) wind = true;
            if (!work.empty()) {
                auto& item = work[i];
                if (pass == Pass::Shadows) ++item.shadows;
                else if (pass == Pass::Probe) ++item.probes;
                else ++item.visible;
            }
        }
        run.flush();
        bool bound = false;
        for (const auto& item : studio.instances) {
            if (item.hidden || !frustum.sees(item.bounds)) continue;
            if (!bound) {
                cmd.bindVertexBuffers(0,vk::Buffer(models->handle),vk::DeviceSize(0));
                cmd.bindIndexBuffer(models->handle,studio.vertexBytes,vk::IndexType::eUint32);
                bound = true;
            }
            const auto mesh = studio.levels[item.model][pass == Pass::Surfaces ? item.level :
                coarsest(allowed(item.bounds)/item.transform.positionScale.w)];
            cmd.pushConstants(*layout,vk::ShaderStageFlagBits::eVertex,sizeof(glm::mat4),
                              sizeof(item.transform),&item.transform);
            cmd.drawIndexed(mesh.count,1,mesh.first,0,2);
        }
        // Peças da frota: só as à vista; no passe de sombra, nada além de 60 m do olho.
        const glm::vec3 eye = from ? from->eye : camera.eye;
        for (const auto& piece : studio.fleet) {
            if (!piece.shown || !frustum.sees(piece.bounds) || (from && from->covers(piece.bounds))) continue;
            if (pass == Pass::Shadows && glm::distance(piece.bounds.center,eye) > movingShadow) continue;
            if (pass == Pass::Surfaces && sectors.active() && !sectors.view()) continue;
            if (!bound) {
                cmd.bindVertexBuffers(0,vk::Buffer(models->handle),vk::DeviceSize(0));
                cmd.bindIndexBuffer(models->handle,studio.vertexBytes,vk::IndexType::eUint32);
                bound = true;
            }
            const auto mesh = studio.levels[piece.model][pass == Pass::Surfaces ? piece.level :
                coarsest(allowed(piece.bounds)/piece.now.positionScale.w)];
            cmd.pushConstants(*layout,vk::ShaderStageFlagBits::eVertex,sizeof(glm::mat4),
                              sizeof(piece.now),&piece.now);
            cmd.drawIndexed(mesh.count,1,mesh.first,0,2);
        }
        for (size_t i = 0; i < worldMeshes.size(); ++i) {
            const auto* mesh = worldMeshes[i];
            if (!mesh || (i == 0 && pass != Pass::Shadows)) continue; // Os corpos têm drawActors.
            // Na sombra, só a faixa opaca; o recorte vai para Pass::ShadowsCutout.
            const bool surfaces = pass == Pass::Surfaces;
            const auto drawn = mesh->draw(cmd,i == 0 ? 3 : 4,WorldMesh::Opaque,
                pass == Pass::Shadows ? WorldMesh::Cutout : WorldMesh::Bands,frustum,surfaces ? &camera : from,false,
                i == 0 ? shadowEye(from) : nullptr);
            if (surfaces) camera.triangles += drawn/3;
            bound |= drawn > 0;
        }
        if (sectors.active() && pass == Pass::Surfaces) {
            sectors.draw(cmd,false);
            bound = true;
        }
        if (bound) bindGeometry(cmd);
        return wind;
    }

    // No bairro, os corpos longe deste ponto não fazem sombra.
    const glm::vec3* shadowEye(const Visibility* from) const {
        return sectors.active() ? &(from ? from->eye : camera.eye) : nullptr;
    }

    // Os corpos do elenco, no passe em que drawVisible desenha a casa. `pipeline` é o deles nesse passe; nulo, vale o que
    // já está preso.
    void drawActors(vk::CommandBuffer cmd, const glm::mat4& vp, vk::Pipeline pipeline, const Visibility& from) {
        const auto* mesh = worldMeshes[0];
        if (!mesh) return;
        const Frustum frustum(vp);
        if (std::ranges::none_of(mesh->parts, [&](const auto& part) { return frustum.sees(part.bounds) && !from.covers(part.bounds); }))
            return;
        if (pipeline) cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, pipeline);
        const auto drawn = mesh->draw(cmd,3,WorldMesh::Opaque,WorldMesh::Bands,frustum,&from,&from == &camera);
        if (&from == &camera) camera.triangles += drawn/3;
        bindGeometry(cmd);
    }

    // Os corpos já rebatidos por `vp`; `cropped` é a parte da visão que cai no espelho e `within`, a caixa do cômodo.
    void drawMirrored(vk::CommandBuffer cmd, const glm::mat4& vp, const Frustum& cropped, const Bounds* within) {
        const auto* mesh = worldMeshes[0];
        cmd.pushConstants(*layout, vk::ShaderStageFlagBits::eVertex, 0, sizeof(vp), &vp);
        cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, pipelines[Pass::Mirror]);
        cmd.setCullMode(vk::CullModeFlagBits::eFront); // Rebatida, a frente vira verso.
        mesh->draw(cmd,3,WorldMesh::Opaque,WorldMesh::Cutout,cropped,nullptr,false,nullptr,within);
        cmd.setCullMode(vk::CullModeFlagBits::eNone);
        mesh->draw(cmd,3,WorldMesh::Cutout,WorldMesh::Bands,cropped,nullptr,false,nullptr,within);
        bindGeometry(cmd);
    }

    // Só a profundidade dos lotes visíveis, para não sombrear o que ficará encoberto.
    // O pequeno afastamento deixa a própria superfície passar em eGreater mesmo que os
    // dois shaders de vértice arredondem diferente; o resultado do passe não muda.
    void drawDepth(vk::CommandBuffer cmd, glm::mat4 vp) {
        vp = glm::scale(glm::mat4(1),glm::vec3(1,1,1-4e-6f)) * vp;
        cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, pipelines[Pass::Depth]);
        bindGeometry(cmd);
        cmd.pushConstants(*layout, vk::ShaderStageFlagBits::eVertex, 0, sizeof(vp), &vp);
        Run run{cmd};
        for (size_t i = 0; i < batches.size(); ++i)
            if (camera.status[i] == Visibility::Visible && !batches[i].glass()) run.add(levels[i][camera.level[i]]);
        run.flush();
        if (sectors.active()) sectors.draw(cmd,true);
    }

    // Há vidro da casa à vista? Evita abrir o passe transparente à toa.
    bool glassVisible() const {
        for (size_t i = 0; i < batches.size(); ++i)
            if (batches[i].glass() && camera.status[i] == Visibility::Visible) return true;
        return false;
    }

    // Passe transparente: vidros da casa (instância 1) e instâncias Studio.
    bool drawBlend(vk::CommandBuffer cmd, const glm::mat4& vp) {
        bindGeometry(cmd);
        for (size_t i = 0; i < batches.size(); ++i) {
            if (!batches[i].glass() || camera.status[i] != Visibility::Visible) continue;
            cmd.drawIndexed(levels[i][0].count, 1, levels[i][0].first, 0, 1);
        }
        if (studio.instances.empty() || !models) return false;
        Frustum frustum(vp);
        bool bound = false, drawn = false;
        for (const auto& item : studio.instances) {
            if (item.hidden || !frustum.sees(item.bounds)) continue;
            if (!bound) {
                cmd.bindVertexBuffers(0,vk::Buffer(models->handle),vk::DeviceSize(0));
                cmd.bindIndexBuffer(models->handle,studio.vertexBytes,vk::IndexType::eUint32);
                bound = true;
            }
            const auto mesh = studio.levels[item.model][item.level];
            cmd.pushConstants(*layout,vk::ShaderStageFlagBits::eVertex,sizeof(glm::mat4),
                              sizeof(item.transform),&item.transform);
            cmd.drawIndexed(mesh.count,1,mesh.first,0,2);
            drawn = true;
        }
        return drawn;
    }

    bool cast(vk::CommandBuffer cmd, vk::ImageView face, vk::Extent2D size, const glm::mat4& vp,
              vk::Rect2D area = {}, const Visibility* from = nullptr,
              float nearest = 0, const glm::mat4* walls = nullptr, bool distant = false) {
        auto cull = vp;
        if (area.extent.width) {
            // O recorte só muda o teste dos lotes, não a projeção usada no desenho.
            glm::vec2 pixel = 2.f / glm::vec2(size.width,size.height);
            auto lo = glm::vec2(area.offset.x,area.offset.y) * pixel - 1.f;
            auto hi = lo + glm::vec2(area.extent.width,area.extent.height) * pixel;
            cull = glm::ortho(lo.x,hi.x,lo.y,hi.y,0.f,-1.f) * vp;
        } else area = vk::Rect2D{{0,0},size};
        vk::RenderingAttachmentInfo depth{.imageView = face, .imageLayout = Layout::eDepthStencilAttachmentOptimal,
            .loadOp = vk::AttachmentLoadOp::eClear, .storeOp = vk::AttachmentStoreOp::eStore,
            .clearValue = vk::ClearDepthStencilValue{1.f, 0}};
        cmd.beginRendering({.renderArea = area, .layerCount = 1, .pDepthAttachment = &depth});
        viewport(cmd, size, area, nearest);
        cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, pipelines[Pass::Shadows]);
        bindGeometry(cmd);
        cmd.pushConstants(*layout, vk::ShaderStageFlagBits::eVertex, 0, sizeof(vp), &vp);
        bool wind = drawVisible(cmd, cull, Pass::Shadows,
            studio.distances.shadow()*pixelSize(vp,float(size.width),float(size.height)), from);
        bool cutoutBound = false;
        const Frustum shadowFrustum(cull);
        if (sectors.active()) {
            // Peças menores que dois texels do mapa largo só fariam ruído.
            sectors.cast(cmd,shadowFrustum,distant,distant ? 2*pixelSize(vp,float(size.width),float(size.height)) : 0.f,from);
            bindGeometry(cmd);
        }
        for (size_t i = 0; i < worldMeshes.size(); ++i) {
            const auto* mesh = worldMeshes[i];
            if (!mesh || std::ranges::none_of(mesh->parts,[](const auto& part) { return part.count[WorldMesh::Cutout] > 0; }))
                continue;
            if (!cutoutBound) {
                cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, pipelines[Pass::ShadowsCutout]);
                cutoutBound = true;
            }
            mesh->draw(cmd,i == 0 ? 3 : 4,WorldMesh::Cutout,WorldMesh::Loose,shadowFrustum,from,false,i == 0 ? shadowEye(from) : nullptr);
        }
        if (walls) {
            // O recorte que abre a luminária não pode abrir a parede ou a laje em que ela está presa.
            if (cutoutBound) {
                cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, pipelines[Pass::Shadows]);
                bindGeometry(cmd);
            }
            viewport(cmd, size, area);
            cmd.pushConstants(*layout, vk::ShaderStageFlagBits::eVertex, 0, sizeof(*walls), walls);
            const Frustum close(*walls);
            for (size_t i = 0; i < batches.size(); ++i)
                if ((batches[i].flags & Batch::Occludes) && !batches[i].skipped() && close.sees(bounds[i]))
                    cmd.drawIndexed(levels[i][0].count, 1, levels[i][0].first, 0, 0);
        }
        cmd.endRendering();
        return wind;
    }

    // Refaz o que mudou nos mapas do sol. Sem exterior, um só mapa ajustado à cena; com ele,
    // o próximo acompanha a vista e os largos cobrem o resto do alcance.
    void castSun(vk::CommandBuffer cmd, glm::vec3 direction, glm::vec3 eye, double time) {
        sunTime = time;
        const auto view = glm::lookAt(direction, glm::vec3(0), glm::vec3(0,1,0));
        const auto extent = [&](const Bounds& box, float margin) {
            const glm::mat3 m{glm::abs(glm::vec3(view[0])),glm::abs(glm::vec3(view[1])),glm::abs(glm::vec3(view[2]))};
            const glm::vec3 center = view * glm::vec4(box.center,1), half = m*box.half + margin;
            return std::pair{center-half,center+half};
        };
        const auto update = [&](SunMap& map, const Image& image, vk::ImageView face, uint32_t layer, float half,
                                float drift, bool distant) {
            const glm::vec2 now(view * glm::vec4(eye,1));
            const bool full = direction != map.direction || map.half != half ||
                (half > 0 && glm::any(glm::greaterThan(glm::abs(now-map.center),glm::vec2(drift))));
            vk::Rect2D area{};
            if (full) {
                glm::vec3 low(FLT_MAX), high(-FLT_MAX);
                const auto add = [&](const Bounds& box, float margin) {
                    const auto [a,b] = extent(box,margin);
                    low = glm::min(low,a);
                    high = glm::max(high,b);
                };
                for (const auto& box : bounds) add(box,.20f);
                map.direction = direction;
                map.half = half;
                if (half > 0) {
                    add(sectors.bounds,.20f);
                    map.center = now;
                    low = {now-half,low.z};
                    high = {now+half,high.z};
                }
                map.vp = glm::ortho(low.x,high.x,low.y,high.y,-high.z,-low.z) * view;
                if (!distant) sunScale = {1.f/glm::vec2(high-low), high.z-low.z, 0.f};
                map.wind = {};
                if (!distant) for (size_t i = 0; i < batches.size(); ++i)
                    if (batches[i].motion == header.doors+3) map.wind.include(bounds[i],map.vp,map.size);
            } else {
                area = map.dirty.area(map.size);
                if (!area.extent.width) return false;
            }
            map.dirty = map.wind;
            // CLEAR só afeta renderArea. Preservar os demais texels entre atualizações.
            const vk::ImageSubresourceRange range{Aspect::eDepth,0,1,layer,1};
            transition(cmd, image.handle, range, full ? Layout::eUndefined : Layout::eShaderReadOnlyOptimal,
                       Layout::eDepthStencilAttachmentOptimal,
                       Stage::eFragmentShader, Access::eShaderSampledRead, depthStages, Access::eDepthStencilAttachmentWrite);
            cast(cmd, face, map.size, map.vp, area, nullptr, 0, nullptr, distant);
            transition(cmd, image.handle, range, Layout::eDepthStencilAttachmentOptimal, Layout::eShaderReadOnlyOptimal,
                       depthStages, Access::eDepthStencilAttachmentWrite, Stage::eFragmentShader, Access::eShaderSampledRead);
            return true;
        };
        const bool wide = sectors.active();
        update(sun,shadow,*shadow.view,0,wide ? sunHalf : 0.f,sunDrift,false);
        if (!wide) return;
        // Um mapa largo por quadro; no primeiro, os dois.
        for (uint32_t i = 0; i < sunFar.size(); ++i) {
            const uint32_t k = (i+farTurn)%sunFar.size();
            const bool fresh = sunFar[k].half == 0;
            const auto [half,drift] = std::pair{sunFarHalf[k].x,sunFarHalf[k].y};
            if (update(sunFar[k],farShadow,*farFaces[k],k,half > 0 ? half : studio.exterior.view+drift,drift,true) && !fresh) {
                farTurn = k+1;
                break;
            }
        }
    }

    // O cubo é compartilhado: esperar leituras do quadro anterior antes de mover a lâmpada.
    void castLamp(vk::CommandBuffer cmd, float offset, double time) {
        bool all = lampTime < 0 || cachedBulb != offset;
        lampTime = time;
        cachedBulb = offset;
        auto center = header.lamp + glm::vec3(0,offset,0);
        light.gather(batches,bounds,center,lampNear,lampFar);
        for (uint32_t i = 0; i < lampFaces.size(); ++i) {
            if (!all && !lampWind[i] && !lampDirty[i]) continue;
            lampDirty[i] = false;
            vk::ImageSubresourceRange face{Aspect::eDepth,0,1,i,1};
            transition(cmd, lampShadow.handle, face, Layout::eUndefined, Layout::eDepthStencilAttachmentOptimal,
                       Stage::eFragmentShader, Access::eShaderSampledRead, depthStages, Access::eDepthStencilAttachmentWrite);
            auto vp = lampProjection * glm::lookAt(center, center + cubeDirections[i], cubeUp[i]);
            lampWind[i] = cast(cmd, *lampFaces[i], lampSize, vp, {}, &light);
            transition(cmd, lampShadow.handle, face, Layout::eDepthStencilAttachmentOptimal, Layout::eShaderReadOnlyOptimal,
                       depthStages, Access::eDepthStencilAttachmentWrite, Stage::eFragmentShader, Access::eShaderSampledRead);
        }
    }

    // Reparte os cubos entre as luzes acesas mais próximas. Luz que acaba de acender ou se moveu é desenhada
    // inteira na hora. As demais dividem um orçamento de faces por quadro: primeiro as de quem ainda não tem
    // sombra; depois, só entre as que iluminam algo dentro da visão. Ao esperar, uma face distante ganha
    // prioridade e também é atendida. `assign` falso mantém os donos, para uma vista secundária.
    // `everywhere` refaz também as faces fora da vista, que um reflexo pode mostrar.
    void castFixed(vk::CommandBuffer cmd, const Room& room, glm::vec3 eye, const glm::mat4& viewProjection,
                   float dt, bool assign, bool cut, bool everywhere) {
        const auto wall = glm::perspective(glm::radians(90.f), 1.f, fixedNear, fixedFar);
        const auto placed = [&](int l) { return glm::vec4(glm::vec3(room.lights[l]),std::max(room.lightRadii[l],fixedNear)); };
        auto draw = [&](size_t c, uint32_t selected) {
            auto& cube = cubes[c];
            const auto center = glm::vec3(cube.place);
            const float close = cube.place.w;
            const auto projection = glm::perspective(glm::radians(90.f), 1.f, close, fixedFar);
            // Leva a profundidade deste plano próximo à escala comum lida no shader.
            const float nearest = 1.f - (1.f/close - 1.f/fixedFar) / (1.f/fixedNear - 1.f/fixedFar);
            light.gather(batches,bounds,center,close,fixedFar);
            for (uint32_t f = 0; f < 6; ++f) {
                if (!(selected & (1u << f))) continue;
                cube.age[f] = 0;
                const auto layer = uint32_t(c)*6 + f;
                vk::ImageSubresourceRange face{Aspect::eDepth,0,1,layer,1};
                transition(cmd, fixedShadow.handle, face, Layout::eUndefined, Layout::eDepthStencilAttachmentOptimal,
                           Stage::eFragmentShader, Access::eShaderSampledRead, depthStages, Access::eDepthStencilAttachmentWrite);
                const auto look = glm::lookAt(center, center + cubeDirections[f], cubeUp[f]);
                const auto walls = wall * look;
                cast(cmd, *fixedFaces[layer], fixedSize, projection * look, {}, &light, nearest, &walls);
                transition(cmd, fixedShadow.handle, face, Layout::eDepthStencilAttachmentOptimal, Layout::eShaderReadOnlyOptimal,
                           depthStages, Access::eDepthStencilAttachmentWrite, Stage::eFragmentShader, Access::eShaderSampledRead);
            }
            cube.dirty &= uint8_t(~selected);
            cube.drawn |= uint8_t(selected);
        };
        if (cubeOf.size() != room.lights.size()) {
            cubeOf.assign(room.lights.size(),-1);
            cubeStrength.assign(room.lights.size(),0);
            for (auto& cube : cubes) cube = {};
        }
        if (assign) {
            claims.clear();
            // Quem já tem cubo só o perde para uma luz claramente mais próxima.
            for (const auto& item : lights.lit()) {
                if (item.light >= room.roaming) continue;
                claims.emplace_back(item.away-(cubeOf[item.light] >= 0 ? 2.f : 0.f),item.light);
            }
            const size_t count = std::min(claims.size(),cubes.size());
            std::ranges::partial_sort(claims,claims.begin()+count);
            for (size_t k = 0; k < count; ++k) {
                const int l = claims[k].second;
                if (cubeOf[l] >= 0) continue;
                // Vago ou, na falta, o mais distante entre os que não estão na lista.
                size_t best = cubes.size();
                float farthest = -1;
                for (size_t c = 0; c < cubes.size() && farthest < FLT_MAX; ++c) {
                    const int owner = cubes[c].light;
                    if (owner >= 0 && std::ranges::any_of(claims.begin(),claims.begin()+count,
                        [&](const auto& claim) { return claim.second == owner; })) continue;
                    const float away = owner < 0 ? FLT_MAX : glm::distance(glm::vec3(room.lights[owner]),eye);
                    if (away <= farthest) continue;
                    farthest = away;
                    best = c;
                }
                auto& cube = cubes[best];
                if (cube.light >= 0) {
                    cubeOf[cube.light] = -1;
                    cubeStrength[cube.light] = 0;
                }
                cube = {.light = l, .place = placed(l), .range = room.lightColors[l].w};
                cubeOf[l] = int16_t(best);
                if (!cut && !(lights.started(l) && claims[k].first < 15)) continue;
                draw(best,0x3f);
                cubeStrength[l] = 1;
            }
        }
        const auto lit = [&](int l) {
            return std::ranges::any_of(lights.lit(),[&](const auto& item) { return item.light == l; });
        };
        std::array<bool,cubeLimit> awake{};
        for (size_t c = 0; c < cubes.size(); ++c) {
            auto& cube = cubes[c];
            if (cube.light < 0 || !(awake[c] = lit(cube.light))) continue;
            const auto now = placed(cube.light);
            const float range = room.lightColors[cube.light].w;
            // Alcance maior inclui geometria cujas mudanças foram ignoradas até aqui.
            if (cube.place == now && range <= cube.range) continue;
            cube.place = now;
            cube.range = range;
            draw(c,0x3f);
        }
        const Frustum seen(viewProjection);
        for (int budget = 2; budget > 0; --budget) {
            size_t best = cubes.size();
            uint32_t face = 0;
            float score = 0;
            for (size_t c = 0; c < cubes.size(); ++c) {
                const auto& cube = cubes[c];
                if (!awake[c] || !cube.dirty) continue;
                const auto center = glm::vec3(cube.place);
                const auto d = center - eye;
                for (uint32_t f = 0; f < 6; ++f) {
                    if (!(cube.dirty & (1u << f))) continue;
                    const bool owed = !(cube.drawn & (1u << f));
                    const auto axis = cubeDirections[f] * (.5f*cube.range);
                    const float s = float(cube.age[f]+1) / (1.f + glm::dot(d,d)) * (owed ? 1e3f : 1.f);
                    if (s <= score || (!owed && !everywhere && !seen.sees({center+axis,glm::vec3(cube.range) - glm::abs(axis)}))) continue;
                    score = s;
                    best = c;
                    face = f;
                }
            }
            if (best == cubes.size()) break;
            draw(best,1u << face);
        }
        for (auto& cube : cubes) {
            for (uint32_t f = 0; f < 6; ++f) if (cube.dirty & (1u << f)) ++cube.age[f];
            if (cube.light >= 0 && cube.drawn == 0x3f)
                cubeStrength[cube.light] = std::min(1.f,cubeStrength[cube.light]+dt/.3f);
        }
    }

    void reflectRoom(vk::CommandBuffer cmd, glm::vec3 sky) {
        vk::ImageSubresourceRange faces{Aspect::eColor,0,1,0,6};
        vk::ImageSubresourceRange levels{Aspect::eColor,1,probe.range.levelCount-1,0,6};
        transition(cmd, probe.handle, faces, Layout::eUndefined, Layout::eColorAttachmentOptimal,
                   Stage::eFragmentShader, Access::eShaderSampledRead, Stage::eColorAttachmentOutput,
                   Access::eColorAttachmentWrite);
        transition(cmd, probe.handle, levels, Layout::eUndefined, Layout::eTransferDstOptimal,
                   Stage::eFragmentShader, Access::eShaderSampledRead, Stage::eTransfer, Access::eTransferWrite);
        vk::RenderingAttachmentInfo depth{.imageView = *probeDepth.view, .imageLayout = Layout::eDepthStencilAttachmentOptimal,
            .loadOp = vk::AttachmentLoadOp::eClear, .storeOp = vk::AttachmentStoreOp::eDontCare,
            .clearValue = vk::ClearDepthStencilValue{1.f,0}};
        const auto projection = glm::perspective(glm::radians(90.f), 1.f, .025f, probeFar);
        light.gather(batches,bounds,probeCenter,.025f,probeFar);
        viewport(cmd, probeSize);
        bindGeometry(cmd);
        for (size_t i = 0; i < probeFaces.size(); ++i) {
            transition(cmd, probeDepth.handle, probeDepth.range, Layout::eUndefined, Layout::eDepthStencilAttachmentOptimal,
                       depthStages, Access::eDepthStencilAttachmentWrite, depthStages, Access::eDepthStencilAttachmentWrite);
            vk::RenderingAttachmentInfo color{.imageView = *probeFaces[i], .imageLayout = Layout::eColorAttachmentOptimal,
                .loadOp = vk::AttachmentLoadOp::eClear, .storeOp = vk::AttachmentStoreOp::eStore,
                .clearValue = vk::ClearColorValue(sky.x,sky.y,sky.z,1.f)};
            cmd.beginRendering({.renderArea = {{0,0}, probeSize}, .layerCount = 1, .colorAttachmentCount = 1,
                                .pColorAttachments = &color, .pDepthAttachment = &depth});
            auto vp = projection * glm::lookAt(probeCenter, probeCenter + cubeDirections[i], cubeUp[i]);
            cmd.pushConstants(*layout, vk::ShaderStageFlagBits::eVertex, 0, sizeof(vp), &vp);
            cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, pipelines[Pass::Probe]);
            drawVisible(cmd, vp, Pass::Probe, studio.distances.detail*pixelSize(vp,probeSize.width,probeSize.height), &light);
            if (sectors.active()) {
                // Grão menor que meio texel da sonda a esta distância não se vê no reflexo.
                sectors.cast(cmd,Frustum(vp),true,.08f,&light);
                bindGeometry(cmd);
            }
            drawActors(cmd, vp, pipelines[Pass::ProbeActors], light);
            cmd.endRendering();
        }
        mipmaps(cmd, probe, probeSize, probe.range, true);
    }
    // Com a imagem menor que a saída, o viés negativo mantém o detalhe das texturas para a reconstrução.
    void createSurfaceSampler(const GPU& gpu, float bias) {
        surfaceSampler = gpu.device->createSamplerUnique({.magFilter = vk::Filter::eLinear, .minFilter = vk::Filter::eLinear,
            .mipmapMode = vk::SamplerMipmapMode::eLinear, .mipLodBias = bias, .anisotropyEnable = gpu.anisotropy,
            .maxAnisotropy = std::min(8.f, gpu.properties.limits.maxSamplerAnisotropy), .maxLod = vk::LodClampNone});
    }
    void load(const GPU& gpu, Room& room, EditMesh* edit, const char* path);
    void compile(const GPU& gpu, Format output);
    vk::UniquePipeline createPipeline(const GPU& gpu, Pass pass, Format output = Format::eUndefined,
                                      vk::PipelineLayout with = {}) const;
};

inline void readNavigation(std::istream& file, Room& room, const Header& header, std::vector<LightVolume>& volumes,
                           std::streamoff bytes) {
    auto finite = [](glm::vec2 point) { return std::isfinite(point.x) && std::isfinite(point.y); };
    auto validFlight = [&](glm::vec4 rect) {
        return finite({rect.x,rect.z}) && finite({rect.y,rect.w}) &&
               rect.y-rect.x >= .65f-1e-5f && rect.w-rect.z >= 3.f-1e-5f;
    };
    const bool initial = room.stairs != glm::vec4(0.f);
    if (initial && !validFlight(room.stairs)) throw std::runtime_error("Lance inicial inválido");
    const auto outdated = [] {
        return std::runtime_error("Pacote de um formato anterior ao bairro inteiro. Refaça o preparo: ./engine/run build "
            "ou, em outra ocorrência, ./engine/run works occurrence prepare <id>");
    };
    if (!bytes) throw outdated();
    struct {
        char magic[4];
        uint32_t slabs, flights;
    } nav{};
    static_assert(sizeof(nav) == 12);
    if (bytes < std::streamoff(sizeof(nav)) || !file.read(reinterpret_cast<char*>(&nav), sizeof(nav)) ||
        std::string_view(nav.magic,4) != "NAV1" || nav.flights > 64 || nav.slabs > 16384 ||
        bytes < std::streamoff(sizeof(nav) + size_t(nav.slabs)*sizeof(NavSlab) + size_t(nav.flights)*sizeof(StairFlight)))
        throw std::runtime_error("Seção de navegação de casa.vig inválida");
    bytes -= std::streamoff(sizeof(nav) + size_t(nav.slabs)*sizeof(NavSlab) + size_t(nav.flights)*sizeof(StairFlight));
    room.slabs.resize(nav.slabs);
    room.flights.resize(nav.flights);
    if ((nav.slabs && !file.read(reinterpret_cast<char*>(room.slabs.data()), size_t(nav.slabs)*sizeof(NavSlab))) ||
        (nav.flights && !file.read(reinterpret_cast<char*>(room.flights.data()), size_t(nav.flights)*sizeof(StairFlight))))
        throw std::runtime_error("Falha lendo lajes e lances da casa");
    for (const auto& slab : room.slabs)
        if (!finite(slab.low) || !finite(slab.high) || !std::isfinite(slab.bottom) || !std::isfinite(slab.top) ||
            slab.low.x >= slab.high.x || slab.low.y >= slab.high.y || slab.bottom >= slab.top)
            throw std::runtime_error("Caixa de laje inválida");
    bool found = false;
    for (const auto& flight : room.flights) {
        if (!validFlight(flight.rect) || !(flight.floor >= 0 && flight.floor <= 9) || std::fmod(flight.floor,3.f) != 0.f)
            throw std::runtime_error("Lance de escada inválido");
        for (const auto& other : room.flights) {
            if (&other == &flight) break;
            const auto a = other.rect, b = flight.rect;
            if (flight.floor == other.floor && a.x < b.y && b.x < a.y && a.z < b.w && b.z < a.w)
                throw std::runtime_error("Lances sobrepostos no mesmo pavimento");
        }
        if (flight.floor == 0 && flight.rect == room.stairs) found = true;
    }
    if (initial && !found) throw std::runtime_error("Lance inicial inconsistente");

    struct Section { char magic[4]; uint32_t count; };
    const auto section = [&](const char* magic, uint32_t low, uint32_t high, size_t item) {
        Section head{};
        if (bytes < std::streamoff(sizeof(head)) || !file.read(reinterpret_cast<char*>(&head),sizeof(head)) ||
            std::string_view(head.magic,4) != magic) throw outdated();
        bytes -= std::streamoff(sizeof(head)+head.count*item);
        if (head.count < low || head.count > high || bytes < 0)
            throw std::runtime_error(std::string("Seção ")+magic+" de casa.vig inválida");
        return head.count;
    };
    volumes.resize(section("VOL1",1,volumeLimit,sizeof(LightVolume)));
    file.read(reinterpret_cast<char*>(volumes.data()),std::streamsize(volumes.size()*sizeof(LightVolume)));
    room.latchLeft.resize(section("DOR1",header.doors,header.doors,1));
    file.read(reinterpret_cast<char*>(room.latchLeft.data()),std::streamsize(room.latchLeft.size()));
    if (!file || bytes) throw std::runtime_error("Seção de navegação de casa.vig inválida");
    for (const auto& v : volumes)
        if (!finite(v.origin) || v.width < 2 || v.depth < 2 || v.depth > header.grid.z ||
            v.width > header.grid.x || v.at > header.grid.x-v.width) throw std::runtime_error("Volume de luz inválido");
}

inline void Scene::load(const GPU& gpu, Room& room, EditMesh* edit, const char* path) {
    base = packagesDir();
    fs::path package = path ? fs::path(path) : base / "casa.vig";
    std::ifstream file(package, std::ios::binary | std::ios::ate);
    auto bytes = file.tellg();
    file.seekg(0);
    // VG10 é o formato atual. VIG9 tem o mesmo leiaute e só recebe aviso; qualquer outro cabeçalho é erro.
    if (!file.read(reinterpret_cast<char*>(&header), sizeof(header)) ||
        (std::string_view(header.magic, 4) != "VG10" && std::string_view(header.magic, 4) != "VIG9") ||
        !header.vertices || !header.indices || header.indices % 3 ||
        !header.batches || header.batches > header.opaqueIndices/3 ||
        glm::any(glm::lessThan(header.grid, glm::uvec3(2))) || glm::any(glm::greaterThan(header.grid, glm::uvec3(4096,64,64))) ||
        header.doors > uint32_t(Room::maxDoors) || header.bodies < header.doors+4 || header.bodies > 8192 ||
        header.zones > 1024 || // Uma área só com cenário não tem setores.
        !header.opaqueIndices || header.opaqueIndices > header.indices || header.opaqueIndices % 3 ||
        header.resident < 7 || header.resident >= header.layers || header.side != 1024 ||
        !(header.fov > 0 && header.fov < 180))
        throw std::runtime_error("Cabeçalho de casa.vig ausente ou inválido");
    if (std::string_view(header.magic, 4) == "VIG9")
        std::cerr << "casa.vig é de um formato anterior (VIG9): reboco, pisos e madeiras aparecem sem o acabamento atual. Execute ./engine/run project build\n";
    // Pacote de outra versão da engine: a mensagem diz o número, não só o cabeçalho.
    if (header.layers > atlasLayerLimit)
        throw std::runtime_error("casa.vig tem " + std::to_string(header.layers) + " camadas; esta versão aceita até " +
                                 std::to_string(atlasLayerLimit) + ". Prepare o pacote com esse limite ou atualize a engine.");
    const size_t mesh = header.vertices * sizeof(Vertex) + header.indices * sizeof(uint32_t);
    const vk::Extent2D tile{header.side, header.side}, small{256,256};
    const size_t maps = header.resident * blockBytes(tile);
    const auto streamed = header.layers - header.resident;
    const size_t thumbnails = streamed * blockBytes(small);
    const auto grid = header.grid * glm::uvec3(1,1,24);
    const size_t volumeOffset = mesh + 2*(maps + thumbnails);
    const size_t panorama = volumeOffset + size_t(grid.x)*grid.y*grid.z*4;
    const size_t total = panorama + 3 * blockBytes(valleySize);
    const size_t collision = sizeof(room.clues) + sizeof(room.stairs) + header.zones * sizeof(Zone) +
                             header.bodies * sizeof(Body) + header.batches * sizeof(Batch);
    const size_t pagesWithoutNavigation = sizeof(header) + collision + total;
    const auto navigationBytes = std::streamoff(bytes) -
                                 std::streamoff(pagesWithoutNavigation + streamed*TextureStream::pairBytes);
    if (navigationBytes < 0) throw std::runtime_error("Tamanho inválido de casa.vig");
    const size_t pagesOffset = pagesWithoutNavigation + size_t(navigationBytes);
    room.doors = int(header.doors);
    room.zones.resize(header.zones);
    room.bodies.resize(header.bodies);
    batches.resize(header.batches);
    bounds.resize(header.batches);
    if (!file.read(reinterpret_cast<char*>(room.clues.data()), sizeof(room.clues)) ||
        !file.read(reinterpret_cast<char*>(&room.stairs), sizeof(room.stairs)) ||
        !file.read(reinterpret_cast<char*>(room.zones.data()), header.zones * sizeof(Zone)) ||
        !file.read(reinterpret_cast<char*>(room.bodies.data()), header.bodies * sizeof(Body)) ||
        !file.read(reinterpret_cast<char*>(batches.data()), header.batches * sizeof(Batch)))
        throw std::runtime_error("Falha lendo setores e colisores da casa");
    for (const auto& zone : room.zones)
        if (zone.name[47] || !(zone.high.x > zone.low.x && zone.high.y > zone.low.y) ||
            !std::isfinite(zone.low.x) || !std::isfinite(zone.low.y) ||
            !std::isfinite(zone.high.x) || !std::isfinite(zone.high.y) ||
            !(zone.floor >= 0 && zone.floor <= 12) || std::fmod(zone.floor,3.f) != 0.f)
            throw std::runtime_error("Setor inválido");
    readNavigation(file,room,header,volumes,navigationBytes);
    sectors.open(fs::path(package).replace_extension(".sectors"),uint64_t(bytes));
    camera.status.resize(header.batches);
    camera.level.resize(header.batches);
    camera.walls.reserve(std::ranges::count_if(batches, [](const Batch& b) { return b.flags & Batch::Occludes; }));
    light.walls.reserve(camera.walls.capacity());
    std::vector<MeshSource> sources;
    sources.reserve(batches.size());
    uint32_t end = 0;
    for (size_t i = 0; i < batches.size(); ++i) {
        auto& b = batches[i];
        if (b.end <= end || b.end % 3 || b.motion > header.doors+3 ||
            b.layer >= header.layers)
            throw std::runtime_error("Lote inválido");
        // O vento desloca cada vértice: menos vértices mudariam a dobra do tecido.
        sources.push_back({{end,b.end-end},b.glass() || b.motion == header.doors+3});
        end = b.end;
        bounds[i] = {b.center,b.half};
    }
    if (end != header.opaqueIndices) throw std::runtime_error("Lotes incompletos");

    Buffer staging{MemoryKind::Upload};
    // As malhas têm múltiplos de 4 bytes; os blocos BC7 exigem deslocamentos múltiplos de 16.
    const size_t start = (16 - mesh%16) % 16;
    // Memória com cache: a malha também é lida aqui.
    staging.create(gpu, start + total, vk::BufferUsageFlagBits::eTransferSrc,
                   VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);
    if (!file.read(static_cast<char*>(staging.mapped) + start, total)) throw std::runtime_error("Falha lendo a casa");
    auto* points = reinterpret_cast<const Vertex*>(static_cast<const char*>(staging.mapped) + start);
    auto* indices = reinterpret_cast<const uint32_t*>(points + header.vertices);
    auto reduced = simplify({points,header.vertices},{indices,header.indices},sources);
    levels = std::move(reduced.levels);
    const size_t simplerBytes = reduced.indices.size()*sizeof(uint32_t);
    Buffer simpler{MemoryKind::Upload};
    if (simplerBytes) {
        simpler.create(gpu, simplerBytes, vk::BufferUsageFlagBits::eTransferSrc,
                       VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);
        std::memcpy(simpler.mapped,reduced.indices.data(),simplerBytes);
        check(vmaFlushAllocation(simpler.allocator, simpler.memory, 0, simplerBytes));
    }
    if (edit) {
        edit->vertices.assign(points,points+header.vertices);
        edit->indices.assign(indices,indices+header.opaqueIndices);
        edit->room = &room;
        edit->lamp = header.lamp;
        edit->batches = batches;
        edit->fov = header.fov;
        edit->studio = &studio;
        studio.baseBodies = room.bodies.size();
    } else {
        studio.load(room,batches,package.replace_extension(".studio"));
        uploadModels(gpu);
    }
    check(vmaFlushAllocation(staging.allocator, staging.memory, 0, start + total));
    geometry.create(gpu, mesh + simplerBytes, vk::BufferUsageFlagBits::eTransferDst |
                    vk::BufferUsageFlagBits::eVertexBuffer | vk::BufferUsageFlagBits::eIndexBuffer);
    const auto usage = Usage::eSampled | Usage::eTransferDst;
    const uint32_t mips = std::bit_width(header.side);
    const uint32_t slots = header.resident + TextureStream::capacity;
    albedo.create(gpu, tile, Format::eBc7SrgbBlock, usage, mips, slots);
    normals.create(gpu, tile, Format::eBc7UnormBlock, usage, mips, slots);
    smallColor.create(gpu, small, Format::eBc7SrgbBlock, usage, 9, streamed);
    smallNormal.create(gpu, small, Format::eBc7UnormBlock, usage, 9, streamed);
    valley.create(gpu, valleySize, Format::eBc7SrgbBlock, usage, std::bit_width(valleySize.width), 3);
    irradiance.create(gpu, {grid.x,grid.y}, Format::eR8G8B8A8Unorm, Usage::eSampled | Usage::eTransferDst,
                      1, 1, false, grid.z);
    for (auto& image : bounce)
        image.create(gpu, {grid.x,grid.y}, Format::eR16G16B16A16Sfloat, Usage::eSampled | Usage::eTransferDst,
                     1, 1, false, header.grid.z*Bounce::slices);
    shadow.create(gpu, shadowSize, depthFormat, Usage::eDepthStencilAttachment | Usage::eSampled);
    lampShadow.create(gpu, lampSize, depthFormat, Usage::eDepthStencilAttachment | Usage::eSampled, 1, 6, true);
    cubes.resize(edit ? cubeLimit : std::clamp(room.lights.size(),size_t(1),cubeLimit));
    fixedFaces.resize(6 * cubes.size());
    fixedShadow.create(gpu, fixedSize, depthFormat, Usage::eDepthStencilAttachment | Usage::eSampled, 1, uint32_t(fixedFaces.size()), true);
    for (uint32_t i = 0; i < fixedFaces.size(); ++i)
        fixedFaces[i] = gpu.device->createImageViewUnique({.image = fixedShadow.handle,
            .viewType = vk::ImageViewType::e2D, .format = depthFormat, .subresourceRange = {Aspect::eDepth,0,1,i,1}});
    farShadow.create(gpu, sectors.active() ? farShadowSize : vk::Extent2D{1,1}, depthFormat,
                     Usage::eDepthStencilAttachment | Usage::eSampled, 1, uint32_t(farFaces.size()));
    for (uint32_t i = 0; i < farFaces.size(); ++i)
        farFaces[i] = gpu.device->createImageViewUnique({.image = farShadow.handle,
            .viewType = vk::ImageViewType::e2D, .format = depthFormat, .subresourceRange = {Aspect::eDepth,0,1,i,1}});
    probe.create(gpu, probeSize, hdrFormat, usage | Usage::eTransferSrc | Usage::eColorAttachment, std::bit_width(probeSize.width), 6, true);
    probeDepth.create(gpu, probeSize, depthFormat, Usage::eDepthStencilAttachment);
    exposure.create(gpu, sizeof(float), vk::BufferUsageFlagBits::eStorageBuffer);
    for (uint32_t i = 0; i < lampFaces.size(); ++i) {
        lampFaces[i] = gpu.device->createImageViewUnique({.image = lampShadow.handle,
            .viewType = vk::ImageViewType::e2D, .format = depthFormat, .subresourceRange = {Aspect::eDepth,0,1,i,1}});
        probeFaces[i] = gpu.device->createImageViewUnique({.image = probe.handle,
            .viewType = vk::ImageViewType::e2D, .format = hdrFormat, .subresourceRange = {Aspect::eColor,0,1,i,1}});
    }
    // A cúpula de tecido (raio 37,4 cm) transmite luz; não é um oclusor opaco.
    lampProjection = glm::perspective(glm::radians(90.f), 1.f, lampNear, lampFar);
    for (auto& direction : header.sun) direction = glm::normalize(direction);
    createSurfaceSampler(gpu, 0.f);
    constexpr auto clamp = vk::SamplerAddressMode::eClampToBorder;
    depthSampler = gpu.device->createSamplerUnique({.magFilter = vk::Filter::eLinear, .minFilter = vk::Filter::eLinear,
        .addressModeU = clamp, .addressModeV = clamp, .addressModeW = clamp,
        .compareEnable = true, .compareOp = vk::CompareOp::eLessOrEqual, .borderColor = vk::BorderColor::eFloatOpaqueWhite});
    constexpr auto edge = vk::SamplerAddressMode::eClampToEdge;
    pointSampler = gpu.device->createSamplerUnique({.addressModeU = edge, .addressModeV = edge});
    linearSampler = gpu.device->createSamplerUnique({.magFilter = vk::Filter::eLinear, .minFilter = vk::Filter::eLinear,
        .addressModeU = edge, .addressModeV = edge});
    probeSampler = gpu.device->createSamplerUnique({.magFilter = vk::Filter::eLinear, .minFilter = vk::Filter::eLinear,
        .mipmapMode = vk::SamplerMipmapMode::eLinear, .addressModeU = edge, .addressModeV = edge, .addressModeW = edge,
        .maxLod = float(probe.range.levelCount - 1)});

    auto cmd = gpu.allocate();
    cmd.begin({.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
    cmd.copyBuffer(staging.handle, geometry.handle, vk::BufferCopy{start, 0, mesh});
    if (simplerBytes) cmd.copyBuffer(simpler.handle, geometry.handle, vk::BufferCopy{0, mesh, simplerBytes});
    for (const Image* atlas : {&albedo,&normals}) {
        auto empty = atlas->range;
        empty.baseArrayLayer = header.resident;
        empty.layerCount = TextureStream::capacity;
        transition(cmd,atlas->handle,empty,Layout::eUndefined,Layout::eShaderReadOnlyOptimal,
                   Stage::eNone,{},Stage::eFragmentShader,Access::eShaderSampledRead);
    }
    for (const Image* image : {&fixedShadow,&farShadow})
        transition(cmd, image->handle, image->range, Layout::eUndefined, Layout::eShaderReadOnlyOptimal,
                   Stage::eNone, {}, Stage::eFragmentShader, Access::eShaderSampledRead);
    const size_t textures = start + mesh;
    uploadBlocks(cmd, albedo, staging.handle, textures, tile, 0, header.resident);
    uploadBlocks(cmd, normals, staging.handle, textures + maps, tile, 0, header.resident);
    uploadBlocks(cmd, smallColor, staging.handle, textures + 2*maps, small, 0, streamed);
    uploadBlocks(cmd, smallNormal, staging.handle, textures + 2*maps + thumbnails, small, 0, streamed);
    uploadBlocks(cmd, valley, staging.handle, start + panorama, valleySize, 0, 3);
    transition(cmd, irradiance.handle, irradiance.range, Layout::eUndefined, Layout::eTransferDstOptimal,
               Stage::eNone, {}, Stage::eTransfer, Access::eTransferWrite);
    vk::BufferImageCopy volume{.bufferOffset = start + volumeOffset, .imageSubresource = {Aspect::eColor,0,0,1},
                               .imageExtent = {grid.x,grid.y,grid.z}};
    cmd.copyBufferToImage(staging.handle, irradiance.handle, Layout::eTransferDstOptimal, volume);
    transition(cmd, irradiance.handle, irradiance.range, Layout::eTransferDstOptimal, Layout::eShaderReadOnlyOptimal,
               Stage::eTransfer, Access::eTransferWrite, Stage::eVertexShader, Access::eShaderSampledRead);
    for (const auto& image : bounce) {
        transition(cmd, image.handle, image.range, Layout::eUndefined, Layout::eTransferDstOptimal,
                   Stage::eNone, {}, Stage::eTransfer, Access::eTransferWrite);
        cmd.clearColorImage(image.handle, Layout::eTransferDstOptimal,
                            vk::ClearColorValue{std::array{1.f,1.f,1.f,1.f}}, image.range);
        transition(cmd, image.handle, image.range, Layout::eTransferDstOptimal, Layout::eShaderReadOnlyOptimal,
                   Stage::eTransfer, Access::eTransferWrite, Stage::eVertexShader, Access::eShaderSampledRead);
    }
    vk::MemoryBarrier2 vertices{.srcStageMask = Stage::eTransfer, .srcAccessMask = Access::eTransferWrite,
        .dstStageMask = Stage::eVertexInput, .dstAccessMask = Access::eIndexRead | Access::eVertexAttributeRead};
    cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &vertices});
    cmd.end();
    gpu.queue.submit(vk::SubmitInfo{.commandBufferCount = 1, .pCommandBuffers = &cmd});
    gpu.queue.waitIdle();
    gpu.device->freeCommandBuffers(*gpu.pool, cmd);
    stream.start(gpu, std::move(file), pagesOffset, header.resident, header.layers);
    sectors.limit(gpu,studio.exterior);
}
}
