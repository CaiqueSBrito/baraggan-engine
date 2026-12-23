#pragma once

#include "gpu.hpp"
#include "exploration.hpp"
#include "bounce.hpp"
#include "visibility.hpp"
#include "editor.hpp"
#include "dust.hpp"
#include "parallel.hpp"
#include "../scene/vertex.hpp"
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <array>
#include <bit>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <mutex>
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
    uint32_t resident, doors, reversed, zones;
    glm::vec2 origin;
};
// Disposição std140 de Frame em light.slang; cada quadro em voo possui sua cópia.
struct Uniforms {
    glm::mat4 viewProjection, inverseVP, previousVP, sunVP, flashVP;
    glm::vec4 eyeExposure, lamp, sun, beam;
    glm::vec4 effects, screen, projection, air, meter, probeCenter, daylight, weather;
    decltype(View::motion) motion;
    glm::vec4 sunScale, probeExtent, gridOrigin;
    std::array<glm::ivec4,32> pages;
    glm::ivec4 debug{};
    std::array<glm::vec4,32> lights;
    FinishData finish;
    glm::vec4 dustFeet{}, dustMotion{};
    std::array<glm::vec4, dust::breachFloats> dustBreach{};
    glm::vec4 bloom{};
    std::array<glm::vec4,32> lightColors, lightCones;
    glm::vec4 lampColor;
    glm::vec4 bounce; // Luz mínima do dia e das lâmpadas, peso do segundo campo.
};
static_assert(std::endian::native == std::endian::little);
static_assert(sizeof(Header) == 144 && offsetof(Uniforms,finish) == 2112 && sizeof(Uniforms) == 6464);
static_assert(offsetof(Uniforms, lightColors) == 5408 && offsetof(Uniforms, lampColor) == 6432);
static_assert(offsetof(Uniforms, dustFeet) == 5104);
static_assert(offsetof(Uniforms, eyeExposure) == 320 && offsetof(Uniforms, meter) == 448 &&
              offsetof(Uniforms, motion) == 512 && offsetof(Uniforms, pages) == 1072 &&
              offsetof(Uniforms, debug) == 1584 && offsetof(Uniforms, lights) == 1600);
static_assert(sizeof(glm::mat4) + sizeof(Studio::Transform) == 96); // Placement em wind.slang.
enum class Pass { Shadows, Surfaces, Probe, Lighting, Blend, Dust, DustCloud, Glass, Meter, Resolve,
                  Television, Overdraw, DebugLines, ShadowsCutout };
struct DebugVertex { glm::vec3 position, color; };
constexpr auto hdrFormat = Format::eB10G11R11UfloatPack32;
constexpr auto materialFormat = Format::eR8G8B8A8Unorm;
constexpr auto historyFormat = Format::eR16G16B16A16Sfloat;
constexpr uint32_t textureCount = 15;
constexpr uint32_t atlasLayerLimit = 128;
constexpr uint32_t nativeLayerLimit = std::extent_v<decltype(FinishData::materials)>;
constexpr vk::Extent2D probeSize{256,256};
constexpr vk::Extent2D valleySize{4096,1536};
constexpr glm::vec3 lotCenter{2.5f,4.f,6.5f};
constexpr glm::vec3 cubeDirections[] = {{1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1}};
constexpr glm::vec3 cubeUp[] = {{0,-1,0},{0,-1,0},{0,0,1},{0,0,-1},{0,-1,0},{0,-1,0}};
constexpr vk::Extent2D lampSize{768, 768}, beamSize{1536, 1536};
constexpr float lampNear = .42f;
// Luminárias fixas com sombra: um cubo por luz, todos com a mesma escala de profundidade.
constexpr uint32_t fixedLimit = 32;
constexpr vk::Extent2D fixedSize{512, 512};
constexpr float fixedNear = .05f, fixedFar = 12.f; // repetidos em penumbra.slang; 12 m é o maior alcance de uma luz
constexpr vk::Extent2D shadowSize{4096, 4096};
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

// Cada par de cor e normal ocupa um só intervalo em VIG9.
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

    void update(vk::CommandBuffer cmd, Uniforms& data, const std::vector<Batch>& batches,
                const std::vector<Bounds>& bounds, const Visibility& camera,
                const Image& color, const Image& normal) {
        auto page = [&](uint32_t i) -> int& { return data.pages[i/4][i%4]; };
        const uint32_t atlas = std::min(layers, atlasLayerLimit);
        std::array<float,atlasLayerLimit> cost;
        constexpr float absent = 1e10f;
        cost.fill(absent);
        for (uint32_t i = 0; i < atlasLayerLimit; ++i)
            // Camadas além do atlas apontam para a residente 0, sem amostrar fora dele.
            page(i) = i < resident ? int(i) : i < atlas ? int(resident)-int(i)-1 : 0;
        for (size_t i = 0; i < batches.size(); ++i) {
            auto layer = batches[i].layer;
            if (camera.status[i] != Visibility::Visible) continue;
            uint32_t source = layer;
            if (layer >= 6 && layer < nativeLayerLimit && data.finish.flags.x > 0) {
                const auto& material = data.finish.materials[layer];
                if (material.params.w > 0.f && material.tint.w != 0.f) {
                    const int selected = int(std::lround(std::abs(material.tint.w))) - 1;
                    if (selected >= 0 && selected < int(atlas)) source = uint32_t(selected);
                }
            }
            if (source < resident || source >= atlas) continue;
            auto d = glm::max(glm::abs(bounds[i].center-glm::vec3(data.eyeExposure))-bounds[i].half, glm::vec3(0));
            cost[source] = std::min(cost[source],glm::dot(d,d));
        }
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
    glm::vec2 low{shadowSize.width,shadowSize.height}, high{0};

    void include(const Bounds& b, const glm::mat4& vp) {
        constexpr glm::vec2 scale = .5f * glm::vec2(shadowSize.width,shadowSize.height);
        auto center = (glm::vec2(vp * glm::vec4(b.center,1)) + 1.f) * scale;
        auto half = (glm::abs(glm::vec2(vp[0])) * b.half.x + glm::abs(glm::vec2(vp[1])) * b.half.y +
                     glm::abs(glm::vec2(vp[2])) * b.half.z) * scale + 1.f;
        low = glm::min(low,center-half);
        high = glm::max(high,center+half);
    }

    vk::Rect2D area() const {
        auto a = glm::ivec2(glm::max(low,glm::vec2(0)));
        auto b = glm::ivec2(glm::ceil(glm::min(high,glm::vec2(shadowSize.width,shadowSize.height))));
        if (a.x >= b.x || a.y >= b.y) return {};
        return {{a.x,a.y},{uint32_t(b.x-a.x),uint32_t(b.y-a.y)}};
    }
};

struct Pipelines {
    static constexpr size_t count = size_t(Pass::ShadowsCutout) + 1;
    std::array<vk::UniquePipeline,count> values;
    std::array<std::array<fs::file_time_type,2>,count> times{};
    vk::Pipeline operator[](Pass pass) const { return values[size_t(pass)].get(); }
};

struct BatchWork {
    uint32_t visible{}, shadows{}, probes{};
};

// Um buffer por quadro em voo para malhas animadas. Os remanescentes de
// uma fratura são enviados apenas na troca da geometria estática.
// Cada corpo tem a própria caixa: uma sombra só redesenha quem ela alcança.
struct WorldMesh {
    enum Band : size_t { Opaque, Cutout, Loose, Bands }; // Loose: recorte que não projeta sombra.
    struct Part {
        std::array<uint32_t,Bands> first{}, count{};
        Bounds bounds{};
    };
    Buffer buffer;
    size_t capacity{};
    vk::DeviceSize offset{};
    std::vector<Part> parts;
    uint64_t revision{};

    // Malha sem divisão: um corpo só, com os índices na ordem das faixas.
    // Busca binária O(log N) evita varrer centenas de milhares de triângulos.
    static MeshPart whole(std::span<const Vertex> vertices, std::span<const uint32_t> indices) {
        const size_t tris = indices.size()/3;
        auto lampAt = [&](size_t t) { return vertices[indices[3*t]].lamp; };
        auto cutout = [&](size_t t) { return ((lampAt(t) >> 8u) & 0xFFu) > 0u; };
        auto shadowless = [&](size_t t) { return ((lampAt(t) >> 16u) & 0xFFu) == 0u; };
        auto first = [](size_t lo, size_t hi, auto test) {
            while (lo < hi) {
                const size_t mid = (lo+hi)/2;
                if (test(mid)) hi = mid;
                else lo = mid+1;
            }
            return lo;
        };
        if (!tris || !cutout(tris-1)) return {uint32_t(vertices.size()),{uint32_t(indices.size()),0,0}};
        const size_t firstCutout = first(0,tris,cutout), firstLoose = first(firstCutout,tris,shadowless);
        // Valida fronteiras para não aceitar partição silenciosamente fora de ordem.
        if ((firstCutout > 0 && cutout(firstCutout-1)) || (firstLoose > firstCutout && shadowless(firstLoose-1)) ||
            (firstLoose < tris && !shadowless(firstLoose)))
            throw std::runtime_error("Índices cutout fora de ordem em WorldMesh::upload");
        return {uint32_t(vertices.size()),{uint32_t(firstCutout*3),uint32_t((firstLoose-firstCutout)*3),
                                          uint32_t((tris-firstLoose)*3)}};
    }

    // Índices com a mesma revisão não são reenviados a este buffer; zero sempre envia.
    void upload(const GPU& gpu, std::span<const Vertex> vertices, std::span<const uint32_t> indices,
                size_t maxVertices, size_t maxIndices,
                std::span<const MeshPart> bodies = {}, uint64_t indexRevision = 0) {
        parts.clear();
        if (indices.empty()) return;
        MeshPart single;
        if (bodies.empty()) {
            single = whole(vertices,indices);
            bodies = {&single,1};
        }
        parts.resize(bodies.size());
        uint32_t next = 0;
        for (size_t band = 0; band < Bands; ++band)
            for (size_t i = 0; i < bodies.size(); ++i) {
                parts[i].first[band] = next;
                next += parts[i].count[band] = bodies[i].bands[band];
            }
        size_t total = 0;
        for (const auto& body : bodies) total += body.vertices;
        if (next != indices.size() || total != vertices.size())
            throw std::runtime_error("Divisão da malha dinâmica incompatível");
        if (!buffer.handle) {
            capacity = maxVertices*sizeof(Vertex)+maxIndices*sizeof(uint32_t);
            buffer.create(gpu,capacity,vk::BufferUsageFlagBits::eVertexBuffer | vk::BufferUsageFlagBits::eIndexBuffer,
                          VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);
        }
        offset = vertices.size_bytes();
        const auto bytes = offset+indices.size_bytes();
        if (bytes > capacity || vertices.empty()) throw std::runtime_error("Malha dinâmica incompatível");
        auto* dest = static_cast<std::byte*>(buffer.mapped);
        std::vector<std::pair<glm::vec3,glm::vec3>> limits(bodies.size(),
            {glm::vec3(std::numeric_limits<float>::max()),glm::vec3(std::numeric_limits<float>::lowest())});
        std::mutex merging;
        frameWorkers().run(vertices.size(),8192,[&](size_t begin, size_t end) {
            std::memcpy(dest+begin*sizeof(Vertex),vertices.data()+begin,(end-begin)*sizeof(Vertex));
            size_t start = 0;
            for (size_t i = 0; i < bodies.size() && start < end; ++i) {
                const size_t from = std::max(start,begin), to = std::min(start+bodies[i].vertices,end);
                start += bodies[i].vertices;
                if (from >= to) continue;
                auto low = vertices[from].position, high = low;
                for (const auto& v : vertices.subspan(from,to-from)) {
                    low = glm::min(low,v.position);
                    high = glm::max(high,v.position);
                }
                std::scoped_lock lock(merging);
                limits[i] = {glm::min(limits[i].first,low),glm::max(limits[i].second,high)};
            }
        });
        const bool sent = indexRevision && indexRevision == revision;
        if (!sent) frameWorkers().run(indices.size(),131072,[&](size_t begin, size_t end) {
            std::memcpy(dest+offset+begin*sizeof(uint32_t),indices.data()+begin,(end-begin)*sizeof(uint32_t));
        });
        revision = indexRevision;
        check(vmaFlushAllocation(buffer.allocator,buffer.memory,0,sent ? offset : bytes));
        for (size_t i = 0; i < parts.size(); ++i) {
            const auto [low,high] = limits[i];
            parts[i].bounds = {(low+high)*.5f,(high-low)*.5f};
        }
    }

    // Desenha as faixas [low, high) dos corpos dentro da visão e não cobertos pelas paredes
    // de `from`, unindo os trechos vizinhos. Devolve quantos índices desenhou.
    uint32_t draw(vk::CommandBuffer cmd, uint32_t instance, size_t low, size_t high,
                  const Frustum& frustum, const Visibility* from) const {
        uint32_t start = 0, end = 0, drawn = 0;
        auto flush = [&] {
            if (end == start) return;
            if (!drawn) {
                cmd.bindVertexBuffers(0,vk::Buffer(buffer.handle),vk::DeviceSize(0));
                cmd.bindIndexBuffer(buffer.handle,offset,vk::IndexType::eUint32);
            }
            cmd.drawIndexed(end-start,1,start,0,instance);
            drawn += end-start;
        };
        for (size_t band = low; band < high; ++band)
            for (const auto& part : parts) {
                if (!part.count[band] || !frustum.sees(part.bounds) || (from && from->covers(part.bounds))) continue;
                if (part.first[band] != end) {
                    flush();
                    start = part.first[band];
                }
                end = part.first[band]+part.count[band];
            }
        flush();
        return drawn;
    }
};

struct Scene {
    TextureStream stream;
    Header header{};
    std::vector<BatchWork> work;
    std::vector<Batch> batches;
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
    std::array<Image,2> bounce{Image{MemoryKind::Lighting},Image{MemoryKind::Lighting}}; // Campo exibido e o próximo.
    Studio studio;
    std::unique_ptr<Buffer> models;
    Image modelColor{MemoryKind::SceneTextures}, modelNormal{MemoryKind::SceneTextures};
    std::array<const WorldMesh*,3> worldMeshes{};
    std::unique_ptr<WorldMesh> remnants;
    std::array<vk::UniqueImageView, 6> lampFaces, probeFaces;
    Image fixedShadow{MemoryKind::Shadows};
    std::array<vk::UniqueImageView, fixedLimit*6> fixedFaces;
    std::array<glm::vec4,fixedLimit> fixedPlace{}; // xyz e raio desenhados; raio zero: nunca desenhada
    std::array<float,fixedLimit> fixedRange{};     // mudanças além deste alcance não marcam faces
    std::array<uint8_t,fixedLimit> fixedDirty{};   // uma marca por face
    std::array<std::array<uint32_t,6>,fixedLimit> fixedAge{};
    glm::mat4 sunVP{}, lampProjection;
    glm::vec3 sunDirection{};
    glm::vec4 sunScale{};
    SunRegion sunWind, sunDirty;
    double sunTime = -1, lampTime = -1;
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
        vk::DescriptorSetLayoutBinding bindings[textureCount + 12];
        for (uint32_t i = 0; i < textureCount; ++i)
            bindings[i] = vk::DescriptorSetLayoutBinding{i, type, 1, pixelStages};
        bindings[textureCount] = {textureCount, uniform, 1, pixelStages | vk::ShaderStageFlagBits::eVertex};
        bindings[textureCount + 1] = {textureCount + 1, storage, 1, pixelStages};
        bindings[textureCount + 2] = {textureCount + 2, type, 1, vk::ShaderStageFlagBits::eVertex};
        for (uint32_t i = textureCount + 3; i < std::size(bindings); ++i)
            bindings[i] = {i, type, 1, i < textureCount + 10 ? vk::ShaderStageFlagBits::eFragment
                                                         : vk::ShaderStageFlagBits::eVertex};
        sets = gpu.device->createDescriptorSetLayoutUnique({.bindingCount = uint32_t(std::size(bindings)), .pBindings = bindings});
        vk::DescriptorPoolSize sizes[] = {{type, 2 * (textureCount + 10)}, {uniform, 2}, {storage, 2}};
        descriptors = gpu.device->createDescriptorPoolUnique({.maxSets = 2, .poolSizeCount = 3, .pPoolSizes = sizes});
        vk::PushConstantRange constants{vk::ShaderStageFlagBits::eVertex, 0, sizeof(glm::mat4)+sizeof(Studio::Transform)};
        layout = gpu.device->createPipelineLayoutUnique({.setLayoutCount = 1, .pSetLayouts = &*sets,
            .pushConstantRangeCount = 1, .pPushConstantRanges = &constants});
    }

    void bindGeometry(vk::CommandBuffer cmd) const {
        cmd.bindVertexBuffers(0, vk::Buffer(geometry.handle), vk::DeviceSize(0));
        cmd.bindIndexBuffer(geometry.handle, header.vertices * sizeof(Vertex), vk::IndexType::eUint32);
    }

    void uploadModels(const GPU& gpu, std::span<const std::byte> actors = {}) {
        gpu.queue.waitIdle();
        models.reset();
        modelColor.reset();
        modelNormal.reset();
        auto payload = std::move(studio.payload);
        if (studio.models.empty() && actors.empty()) return;
        const size_t colors = studio.materials*Studio::tileBytes;
        const auto layers = uint32_t(studio.materials + actors.size()/(2*Studio::tileBytes));
        const size_t size = studio.meshBytes + 2*colors + actors.size();
        Buffer staging{MemoryKind::Upload};
        staging.create(gpu,size,vk::BufferUsageFlagBits::eTransferSrc,
            VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);
        auto* dst = static_cast<std::byte*>(staging.mapped);
        if (studio.meshBytes) std::memcpy(dst,payload.data()+studio.offset,studio.meshBytes);
        dst += studio.meshBytes;
        for (size_t i = 0; i < 2; ++i) {
            if (colors) std::memcpy(dst,payload.data()+studio.offset+studio.meshBytes+i*colors,colors);
            dst += colors;
            if (!actors.empty()) std::memcpy(dst,actors.data()+i*(actors.size()/2),actors.size()/2);
            dst += actors.size()/2;
        }
        check(vmaFlushAllocation(staging.allocator,staging.memory,0,size));
        if (studio.meshBytes) {
            models = std::make_unique<Buffer>(MemoryKind::Geometry);
            models->create(gpu,studio.meshBytes,vk::BufferUsageFlagBits::eTransferDst |
                           vk::BufferUsageFlagBits::eVertexBuffer | vk::BufferUsageFlagBits::eIndexBuffer);
        }
        constexpr auto usage = Usage::eSampled | Usage::eTransferDst | Usage::eTransferSrc;
        constexpr vk::Extent2D tile{256,256};
        for (Image* atlas : {&modelColor,&modelNormal}) {
            atlas->charge.sharedKind = MemoryKind::CharacterTextures;
            atlas->charge.shared = layers-uint32_t(studio.materials);
            atlas->charge.parts = layers;
        }
        modelColor.create(gpu,tile,Format::eR8G8B8A8Srgb,usage,9,layers,false,1,true);
        modelNormal.create(gpu,tile,Format::eR8G8B8A8Unorm,usage,9,layers,false,1,true);
        auto cmd = gpu.allocate();
        cmd.begin({.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
        if (studio.meshBytes) cmd.copyBuffer(staging.handle,models->handle,vk::BufferCopy{0,0,studio.meshBytes});
        uploadTexture(cmd,modelColor,staging.handle,studio.meshBytes,tile);
        uploadTexture(cmd,modelNormal,staging.handle,studio.meshBytes+layers*Studio::tileBytes,tile);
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
        fixedDirty.fill(0x3f);
    }

    // Marca as faces das luminárias fixas cuja pirâmide a caixa pode tocar.
    void dirtyFixed(const Bounds& b) {
        for (size_t l = 0; l < fixedLimit; ++l) {
            if (fixedPlace[l].w == 0.f || fixedDirty[l] == 0x3f) continue;
            const auto d = b.center - glm::vec3(fixedPlace[l]);
            const auto gap = glm::max(glm::abs(d) - b.half,glm::vec3(0));
            if (glm::dot(gap,gap) > fixedRange[l]*fixedRange[l]) continue;
            for (int face = 0; face < 6; ++face) {
                const int a = face/2;
                const float reach = (face & 1 ? -d[a] : d[a]) + b.half[a];
                if (reach > 0 && gap[(a+1)%3] <= reach && gap[(a+2)%3] <= reach) fixedDirty[l] |= uint8_t(1u << face);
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
    void dirty(const WorldMesh* mesh) {
        if (!mesh) return;
        for (const auto& part : mesh->parts) {
            sunDirty.include(part.bounds,sunVP);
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
            sunDirty.include(old,sunVP);
            sunDirty.include(bounds[i],sunVP);
            dirtyFixed(old);
            dirtyFixed(bounds[i]);
            dirtyLamp(old);
            dirtyLamp(bounds[i]);
        }
    }

    // Unir vizinhos visíveis sem criar uma lista de comandos por câmera.
    // A câmera principal também descarta os lotes cobertos pelas paredes.
    // Lâmpada, lanterna e sonda passam em `from` as paredes vistas do seu próprio centro.
    bool drawVisible(vk::CommandBuffer cmd, const glm::mat4& vp, Pass pass, const Visibility* from = nullptr) {
        Frustum frustum(vp);
        uint32_t start = 0, end = 0;
        bool wind = false;
        for (size_t i = 0; i < batches.size(); ++i) {
            if (batches[i].glass() || (pass == Pass::Surfaces ? camera.status[i] != Visibility::Visible :
                batches[i].removed() || !frustum.sees(bounds[i]) || (from && from->covers(bounds[i])))) {
                if (end > start) cmd.drawIndexed(end-start, 1, start, 0, 0);
                start = batches[i].end;
            } else {
                if (batches[i].motion == header.doors+3) wind = true;
                if (!work.empty()) {
                    auto& item = work[i];
                    if (pass == Pass::Shadows) ++item.shadows;
                    else if (pass == Pass::Probe) ++item.probes;
                    else ++item.visible;
                }
            }
            end = batches[i].end;
        }
        if (end > start) cmd.drawIndexed(end-start, 1, start, 0, 0);
        bool bound = false;
        for (const auto& item : studio.instances) {
            if (!frustum.sees(item.bounds)) continue;
            if (!bound) {
                cmd.bindVertexBuffers(0,vk::Buffer(models->handle),vk::DeviceSize(0));
                cmd.bindIndexBuffer(models->handle,studio.vertexBytes,vk::IndexType::eUint32);
                bound = true;
            }
            const auto& mesh = studio.models[item.model];
            cmd.pushConstants(*layout,vk::ShaderStageFlagBits::eVertex,sizeof(glm::mat4),
                              sizeof(item.transform),&item.transform);
            cmd.drawIndexed(mesh.count,1,mesh.first,0,2);
        }
        for (size_t i = 0; i < worldMeshes.size(); ++i) {
            const auto* mesh = worldMeshes[i];
            if (!mesh) continue;
            // Na sombra, só a faixa opaca; o recorte vai para Pass::ShadowsCutout.
            const bool surfaces = pass == Pass::Surfaces;
            const auto drawn = mesh->draw(cmd,i == 0 ? 3 : 4,WorldMesh::Opaque,
                pass == Pass::Shadows ? WorldMesh::Cutout : WorldMesh::Bands,frustum,surfaces ? &camera : from);
            if (surfaces) camera.triangles += drawn/3;
            bound |= drawn > 0;
        }
        if (bound) bindGeometry(cmd);
        return wind;
    }

    // Só a profundidade dos lotes visíveis, para não sombrear o que ficará encoberto.
    // O pequeno afastamento deixa a própria superfície passar em eLess mesmo que os
    // dois shaders de vértice arredondem diferente; o resultado do passe não muda.
    void drawDepth(vk::CommandBuffer cmd, glm::mat4 vp) {
        vp = glm::translate(glm::mat4(1),glm::vec3(0,0,1e-6f)) * vp;
        cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, pipelines[Pass::Shadows]);
        bindGeometry(cmd);
        cmd.pushConstants(*layout, vk::ShaderStageFlagBits::eVertex, 0, sizeof(vp), &vp);
        uint32_t start = 0, end = 0;
        for (size_t i = 0; i < batches.size(); ++i) {
            if (camera.status[i] != Visibility::Visible || batches[i].glass()) {
                if (end > start) cmd.drawIndexed(end-start, 1, start, 0, 0);
                start = batches[i].end;
            }
            end = batches[i].end;
        }
        if (end > start) cmd.drawIndexed(end-start, 1, start, 0, 0);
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
            const uint32_t first = i ? batches[i-1].end : 0;
            cmd.drawIndexed(batches[i].end-first, 1, first, 0, 1);
        }
        if (studio.instances.empty() || !models) return false;
        Frustum frustum(vp);
        bool bound = false, drawn = false;
        for (const auto& item : studio.instances) {
            if (!frustum.sees(item.bounds)) continue;
            if (!bound) {
                cmd.bindVertexBuffers(0,vk::Buffer(models->handle),vk::DeviceSize(0));
                cmd.bindIndexBuffer(models->handle,studio.vertexBytes,vk::IndexType::eUint32);
                bound = true;
            }
            const auto& mesh = studio.models[item.model];
            cmd.pushConstants(*layout,vk::ShaderStageFlagBits::eVertex,sizeof(glm::mat4),
                              sizeof(item.transform),&item.transform);
            cmd.drawIndexed(mesh.count,1,mesh.first,0,2);
            drawn = true;
        }
        return drawn;
    }

    bool cast(vk::CommandBuffer cmd, vk::ImageView face, vk::Extent2D size, const glm::mat4& vp,
              vk::Rect2D area = {}, const Visibility* from = nullptr,
              float nearest = 0, const glm::mat4* walls = nullptr) {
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
        bool wind = drawVisible(cmd, cull, Pass::Shadows, from);
        bool cutoutBound = false;
        const Frustum shadowFrustum(cull);
        for (size_t i = 0; i < worldMeshes.size(); ++i) {
            const auto* mesh = worldMeshes[i];
            if (!mesh || std::ranges::none_of(mesh->parts,[](const auto& part) { return part.count[WorldMesh::Cutout] > 0; }))
                continue;
            if (!cutoutBound) {
                cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, pipelines[Pass::ShadowsCutout]);
                cutoutBound = true;
            }
            mesh->draw(cmd,i == 0 ? 3 : 4,WorldMesh::Cutout,WorldMesh::Loose,shadowFrustum,from);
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
                if ((batches[i].flags & Batch::Occludes) && !batches[i].removed() && close.sees(bounds[i])) {
                    const uint32_t first = i ? batches[i-1].end : 0;
                    cmd.drawIndexed(batches[i].end-first, 1, first, 0, 0);
                }
        }
        cmd.endRendering();
        return wind;
    }

    void castSun(vk::CommandBuffer cmd, glm::vec3 direction, double time) {
        sunTime = time;
        const bool full = direction != sunDirection;
        vk::Rect2D area{};
        if (full) {
            sunDirection = direction;
            const auto view = glm::lookAt(lotCenter + direction*22.f, lotCenter, glm::vec3(0,1,0));
            const glm::mat3 extent{glm::abs(glm::vec3(view[0])),glm::abs(glm::vec3(view[1])),
                                   glm::abs(glm::vec3(view[2]))};
            glm::vec2 low(0), high(0);
            for (const auto& box : bounds) {
                auto center = glm::vec2(view * glm::vec4(box.center,1));
                auto half = glm::vec2(extent * box.half) + .20f;
                low = glm::min(low,center-half);
                high = glm::max(high,center+half);
            }
            constexpr float depth = 44.f;
            sunVP = glm::ortho(low.x,high.x,low.y,high.y,0.f,depth) * view;
            sunScale = {1.f/(high-low), depth, 0.f};
            sunWind = {};
            for (size_t i = 0; i < batches.size(); ++i)
                if (batches[i].motion == header.doors+3) sunWind.include(bounds[i],sunVP);
        } else {
            area = sunDirty.area();
            if (!area.extent.width) return;
        }
        sunDirty = sunWind;
        // CLEAR só afeta renderArea. Preservar os demais texels entre atualizações.
        transition(cmd, shadow.handle, shadow.range, full ? Layout::eUndefined : Layout::eShaderReadOnlyOptimal,
                   Layout::eDepthStencilAttachmentOptimal,
                   Stage::eFragmentShader, Access::eShaderSampledRead, depthStages, Access::eDepthStencilAttachmentWrite);
        cast(cmd, *shadow.view, shadowSize, sunVP, area);
        transition(cmd, shadow.handle, shadow.range, Layout::eDepthStencilAttachmentOptimal, Layout::eShaderReadOnlyOptimal,
                   depthStages, Access::eDepthStencilAttachmentWrite, Stage::eFragmentShader, Access::eShaderSampledRead);
    }

    // O cubo é compartilhado: esperar leituras do quadro anterior antes de mover a lâmpada.
    void castLamp(vk::CommandBuffer cmd, float offset, double time) {
        bool all = lampTime < 0 || cachedBulb != offset;
        lampTime = time;
        cachedBulb = offset;
        auto center = header.lamp + glm::vec3(0,offset,0);
        light.gather(batches,bounds,center,lampNear);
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

    // Luz nova ou movida é desenhada inteira na hora. As demais dividem um orçamento de
    // faces por quadro, só entre as que iluminam algo dentro da visão; ao esperar, uma
    // face distante ganha prioridade e também é atendida.
    void castFixed(vk::CommandBuffer cmd, std::span<const glm::vec4> lights, std::span<const float> radii,
                   std::span<const glm::vec4> colors, glm::vec3 eye, const glm::mat4& viewProjection) {
        const auto wall = glm::perspective(glm::radians(90.f), 1.f, fixedNear, fixedFar);
        const size_t count = std::min({lights.size(),radii.size(),size_t(fixedLimit)});
        auto draw = [&](size_t l, uint32_t selected) {
            const auto center = glm::vec3(fixedPlace[l]);
            const float close = fixedPlace[l].w;
            const auto projection = glm::perspective(glm::radians(90.f), 1.f, close, fixedFar);
            // Leva a profundidade deste plano próximo à escala comum lida no shader.
            const float nearest = 1.f - (1.f/close - 1.f/fixedFar) / (1.f/fixedNear - 1.f/fixedFar);
            light.gather(batches,bounds,center,close);
            for (uint32_t f = 0; f < 6; ++f) {
                if (!(selected & (1u << f))) continue;
                fixedAge[l][f] = 0;
                const auto layer = uint32_t(l)*6 + f;
                vk::ImageSubresourceRange face{Aspect::eDepth,0,1,layer,1};
                transition(cmd, fixedShadow.handle, face, Layout::eUndefined, Layout::eDepthStencilAttachmentOptimal,
                           Stage::eFragmentShader, Access::eShaderSampledRead, depthStages, Access::eDepthStencilAttachmentWrite);
                const auto look = glm::lookAt(center, center + cubeDirections[f], cubeUp[f]);
                const auto walls = wall * look;
                cast(cmd, *fixedFaces[layer], fixedSize, projection * look, {}, &light, nearest, &walls);
                transition(cmd, fixedShadow.handle, face, Layout::eDepthStencilAttachmentOptimal, Layout::eShaderReadOnlyOptimal,
                           depthStages, Access::eDepthStencilAttachmentWrite, Stage::eFragmentShader, Access::eShaderSampledRead);
            }
            fixedDirty[l] &= uint8_t(~selected);
        };
        for (size_t l = 0; l < count; ++l) {
            if (lights[l].w <= 0) continue;
            const glm::vec4 now(glm::vec3(lights[l]),std::max(radii[l],fixedNear));
            // Alcance maior inclui geometria cujas mudanças foram ignoradas até aqui.
            if (fixedPlace[l] == now && colors[l].w <= fixedRange[l]) continue;
            fixedPlace[l] = now;
            fixedRange[l] = colors[l].w;
            draw(l,0x3f);
        }
        const Frustum seen(viewProjection);
        for (int budget = 2; budget > 0; --budget) {
            size_t best = count;
            uint32_t face = 0;
            float score = 0;
            for (size_t l = 0; l < count; ++l) {
                if (lights[l].w <= 0 || !fixedDirty[l]) continue;
                const auto d = glm::vec3(lights[l]) - eye;
                for (uint32_t f = 0; f < 6; ++f) {
                    if (!(fixedDirty[l] & (1u << f))) continue;
                    const auto axis = cubeDirections[f] * (.5f*colors[l].w);
                    const float s = float(fixedAge[l][f]+1) / (1.f + glm::dot(d,d));
                    if (s <= score || !seen.sees({glm::vec3(lights[l])+axis,
                        glm::vec3(colors[l].w) - glm::abs(axis)})) continue;
                    score = s;
                    best = l;
                    face = f;
                }
            }
            if (best == count) break;
            draw(best,1u << face);
        }
        for (size_t l = 0; l < count; ++l)
            for (uint32_t f = 0; f < 6; ++f) if (fixedDirty[l] & (1u << f)) ++fixedAge[l][f];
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
        const auto projection = glm::perspective(glm::radians(90.f), 1.f, .025f, 36.f);
        light.gather(batches,bounds,probeCenter,.025f);
        viewport(cmd, probeSize);
        cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, pipelines[Pass::Probe]);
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
            drawVisible(cmd, vp, Pass::Probe, &light);
            cmd.endRendering();
        }
        mipmaps(cmd, probe, probeSize, probe.range, true);
    }
    void load(const GPU& gpu, Room& room, EditMesh* edit, const char* path,
              std::span<const std::byte> actors);
    void compile(const GPU& gpu, Format output);
    vk::UniquePipeline createPipeline(const GPU& gpu, Pass pass, Format output = Format::eUndefined) const;
};

inline void readNavigation(std::istream& file, Room& room, std::streamoff bytes) {
    auto finite = [](glm::vec2 point) { return std::isfinite(point.x) && std::isfinite(point.y); };
    auto validFlight = [&](glm::vec4 rect) {
        return finite({rect.x,rect.z}) && finite({rect.y,rect.w}) &&
               rect.y-rect.x >= .65f-1e-5f && rect.w-rect.z >= 3.f-1e-5f;
    };
    const bool initial = room.stairs != glm::vec4(0.f);
    if (initial && !validFlight(room.stairs)) throw std::runtime_error("Lance inicial inválido");
    room.hasNavigation = bytes != 0;
    room.slabs.clear();
    room.flights.clear();
    if (!room.hasNavigation) {
        if (initial) room.flights.push_back({room.stairs,0.f});
        return;
    }
    struct {
        char magic[4];
        uint32_t slabs, flights;
    } nav{};
    static_assert(sizeof(nav) == 12);
    if (bytes < std::streamoff(sizeof(nav)) || !file.read(reinterpret_cast<char*>(&nav), sizeof(nav)) ||
        std::string_view(nav.magic,4) != "NAV1" || nav.flights > 4 ||
        bytes != std::streamoff(sizeof(nav) + size_t(nav.slabs)*sizeof(NavSlab) + size_t(nav.flights)*sizeof(StairFlight)))
        throw std::runtime_error("Seção de navegação de casa.vig inválida");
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
}

inline void Scene::load(const GPU& gpu, Room& room, EditMesh* edit, const char* path,
                        std::span<const std::byte> actors) {
    base = SDL_GetBasePath();
    fs::path package = path ? fs::path(path) : base / "casa.vig";
    std::ifstream file(package, std::ios::binary | std::ios::ate);
    auto bytes = file.tellg();
    file.seekg(0);
    if (!file.read(reinterpret_cast<char*>(&header), sizeof(header)) ||
        std::string_view(header.magic, 4) != "VIG9" || !header.vertices || !header.indices || header.indices % 3 ||
        !header.batches || header.batches > header.opaqueIndices/3 ||
        glm::any(glm::lessThan(header.grid, glm::uvec3(2))) || glm::any(glm::greaterThan(header.grid, glm::uvec3(256,64,64))) ||
        header.doors > 30 || header.bodies < header.doors+4 || header.bodies > 1024 ||
        !header.zones || header.zones > 1024 ||
        !header.opaqueIndices || header.opaqueIndices > header.indices || header.opaqueIndices % 3 ||
        header.resident < 7 || header.resident >= header.layers || header.layers > atlasLayerLimit || header.side != 1024 ||
        !(header.fov > 0 && header.fov < 180))
        throw std::runtime_error("Cabeçalho de casa.vig ausente ou inválido");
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
    room.reversed = header.reversed;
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
    readNavigation(file,room,navigationBytes);
    camera.status.resize(header.batches);
    camera.walls.reserve(std::ranges::count_if(batches, [](const Batch& b) { return b.flags & Batch::Occludes; }));
    light.walls.reserve(camera.walls.capacity());
    uint32_t end = 0;
    for (size_t i = 0; i < batches.size(); ++i) {
        auto& b = batches[i];
        if (b.end <= end || b.end % 3 || b.motion > header.doors+3 ||
            b.layer >= header.layers)
            throw std::runtime_error("Lote inválido");
        end = b.end;
        bounds[i] = {b.center,b.half};
    }
    if (end != header.opaqueIndices) throw std::runtime_error("Lotes incompletos");

    Buffer staging{MemoryKind::Upload};
    // As malhas têm múltiplos de 4 bytes; os blocos BC7 exigem deslocamentos múltiplos de 16.
    const size_t start = (16 - mesh%16) % 16;
    staging.create(gpu, start + total, vk::BufferUsageFlagBits::eTransferSrc,
                   VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);
    if (!file.read(static_cast<char*>(staging.mapped) + start, total)) throw std::runtime_error("Falha lendo a casa");
    if (edit) {
        auto* points = reinterpret_cast<const Vertex*>(static_cast<const char*>(staging.mapped) + start);
        auto* indices = reinterpret_cast<const uint32_t*>(points + header.vertices);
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
        uploadModels(gpu,actors);
    }
    check(vmaFlushAllocation(staging.allocator, staging.memory, 0, start + total));
    geometry.create(gpu, mesh, vk::BufferUsageFlagBits::eTransferDst | vk::BufferUsageFlagBits::eVertexBuffer |
                                vk::BufferUsageFlagBits::eIndexBuffer);
    const auto usage = Usage::eSampled | Usage::eTransferDst;
    const uint32_t levels = std::bit_width(header.side);
    const uint32_t slots = header.resident + TextureStream::capacity;
    albedo.create(gpu, tile, Format::eBc7SrgbBlock, usage, levels, slots);
    normals.create(gpu, tile, Format::eBc7UnormBlock, usage, levels, slots);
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
    fixedShadow.create(gpu, fixedSize, depthFormat, Usage::eDepthStencilAttachment | Usage::eSampled, 1, fixedLimit*6, true);
    for (uint32_t i = 0; i < fixedFaces.size(); ++i)
        fixedFaces[i] = gpu.device->createImageViewUnique({.image = fixedShadow.handle,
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
    lampProjection = glm::perspective(glm::radians(90.f), 1.f, lampNear, 12.f);
    for (auto& direction : header.sun) direction = glm::normalize(direction);
    surfaceSampler = gpu.device->createSamplerUnique({.magFilter = vk::Filter::eLinear, .minFilter = vk::Filter::eLinear,
        .mipmapMode = vk::SamplerMipmapMode::eLinear, .anisotropyEnable = gpu.anisotropy,
        .maxAnisotropy = std::min(8.f, gpu.properties.limits.maxSamplerAnisotropy), .maxLod = float(levels)});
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
    for (const Image* atlas : {&albedo,&normals}) {
        auto empty = atlas->range;
        empty.baseArrayLayer = header.resident;
        empty.layerCount = TextureStream::capacity;
        transition(cmd,atlas->handle,empty,Layout::eUndefined,Layout::eShaderReadOnlyOptimal,
                   Stage::eNone,{},Stage::eFragmentShader,Access::eShaderSampledRead);
    }
    transition(cmd, fixedShadow.handle, fixedShadow.range, Layout::eUndefined, Layout::eShaderReadOnlyOptimal,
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
}
}
