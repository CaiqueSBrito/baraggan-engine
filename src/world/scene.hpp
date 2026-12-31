#pragma once

#include "../render/gpu.hpp"
#include <tuple>
#include <functional>
#include "vg10.hpp"
#include "room.hpp"
#include "housing.hpp"
#include "../render/bounce.hpp"
#include "../render/mesh.hpp"
#include "visibility.hpp"
#include "atlas.hpp"
#include "high_textures.hpp"
#include "texture_stream.hpp"
#include "edit_mesh.hpp"
#include "studio.hpp"
#include "../render/dust.hpp"
#include "../render/screen_lights.hpp"
#include "../app/packages.hpp"
#include "../../scene/vertex.hpp"
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <bitset>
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
// Disposição std140 de Frame em light.slang; cada quadro em voo possui sua cópia.
struct Uniforms {
    glm::mat4 viewProjection, inverseVP, previousVP, sunVP;
    std::array<glm::mat4,2> sunFarVP;
    glm::mat4 flashVP;
    glm::vec4 eyeExposure, lamp, sun, beam;
    glm::vec4 effects, screen, projection, air, meter, probeCenter, daylight, weather;
    decltype(View::motion) motion;
    glm::vec4 sunScale, probeExtent, exterior, lightGrid;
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
    glm::mat4 localVP{};
    glm::vec4 renderBase{};
    std::array<glm::vec4,rigSlots> rigTurn{}, rigAt{}, previousRigTurn{}, previousRigAt{};
    glm::vec4 cabin{}; // Palhetas: posição, sentido e efeito; W: luz do painel do veículo.
    std::array<glm::vec4,maxWipers> wiperPivot{}, wiperAxis{};
    glm::vec4 climateState{};
    std::array<glm::vec4,2> climateSlots{};
    glm::vec4 climateLight{};
    glm::vec4 localClimate{}, localWind{}, previousLocalWind{};
    glm::vec4 clearing{};
};
static_assert(std::endian::native == std::endian::little);
static_assert(sizeof(Header) == 144 && sizeof(LightVolume) == 20 && sizeof(Uniforms) == 12160);
static_assert(offsetof(Uniforms, localClimate) == 12096 && offsetof(Uniforms, localWind) == 12112 &&
              offsetof(Uniforms, previousLocalWind) == 12128 && offsetof(Uniforms, clearing) == 12144);
static_assert(offsetof(Uniforms, eyeExposure) == 448 && offsetof(Uniforms, meter) == 576 &&
              offsetof(Uniforms, motion) == 640 && offsetof(Uniforms, debug) == 2752 &&
              offsetof(Uniforms, finish) == 2768 && offsetof(Uniforms, dustFeet) == 5808 &&
              offsetof(Uniforms, lampColor) == 6112 && offsetof(Uniforms, volumes) == 8224);
static_assert(sizeof(glm::mat4) + sizeof(Studio::Transform) == 96); // Placement em wind.slang.
enum class Pass { Shadows, Surfaces, Probe, Lighting, Blend, Dust, DustCloud, Glass, Meter, Resolve,
                  Television, Depth, Actors, ProbeActors, Mirror, SolidShadows, SolidDepth, SolidSurfaces,
                  OpaqueAtlas, OpaqueModel, SolidProbe, OpaqueDepth, Settled, PlainSector, Dwelling, Overdraw, DebugLines, ShadowsCutout,
                  Motion, Moving, MovingActors, Reconstructed, LightingRays };
struct DebugVertex { glm::vec3 position, color; };
constexpr auto hdrFormat = Format::eB10G11R11UfloatPack32;
constexpr auto materialFormat = Format::eR8G8B8A8Unorm;
constexpr auto historyFormat = Format::eR16G16B16A16Sfloat;
constexpr uint32_t textureCount = 15;
constexpr uint32_t weatherCoverBinding = textureCount+28;
constexpr uint32_t bindingCount = weatherCoverBinding+1, samplerCount = bindingCount-7, storageCount = 6;
constexpr vk::Extent2D probeSize{256,256};
constexpr vk::Extent2D valleySize{4096,1536};
constexpr glm::vec3 cubeDirections[] = {{1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1}};
constexpr glm::vec3 cubeUp[] = {{0,-1,0},{0,-1,0},{0,0,1},{0,0,-1},{0,-1,0},{0,-1,0}};
constexpr vk::Extent2D lampSize{768, 768}, beamSize{1536, 1536};
constexpr float lampNear = .42f, lampFar = 12.f, probeFar = 36.f;
// Luminárias fixas com sombra: uma reserva de cubos, todos com a mesma escala de profundidade,
// que passa às luzes mais próximas. O jogo reserva só os que o pacote usa; o editor, todos, porque nele surgem luzes novas.
constexpr size_t cubeLimit = 24;
// Plantas do PCG por instância: o teto cabe no SSBO de cada quadro; o excedente segue desenhado uma a uma.
// As instâncias de planta começam em `plantBase`, depois dos setores (8..520), e o shader lê a pose delas.
constexpr uint32_t plantLimit = 16384, plantBase = 1024;
// Poses das plantas nos mapas do sol, no mesmo SSBO, depois das da câmera.
constexpr uint32_t plantCastLimit = 32768;
// Tangente da altura da luz até onde um cartão de pé ainda faz a sombra da planta.
constexpr float cardSteep = .8f;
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

// Limites em pixels do mapa ortográfico. Incluir a posição antiga e a nova
// evita deixar a sombra de uma porta depois que ela sai do recorte.
struct SunRegion {
    glm::vec2 low{FLT_MAX}, high{0};

    void include(const Bounds& b, const glm::mat4& vp, vk::Extent2D size) {
        const glm::vec2 full(size.width,size.height), scale = .5f * full;
        auto center = (glm::vec2(vp * glm::vec4(b.center,1)) + 1.f) * scale;
        auto half = (glm::abs(glm::vec2(vp[0])) * b.half.x + glm::abs(glm::vec2(vp[1])) * b.half.y +
                     glm::abs(glm::vec2(vp[2])) * b.half.z) * scale + 1.f;
        const auto from = center-half, to = center+half;
        if (glm::any(glm::lessThanEqual(to,glm::vec2(0))) || glm::any(glm::greaterThanEqual(from,full))) return;
        low = glm::min(low,from);
        high = glm::max(high,to);
    }

    vk::Rect2D area(vk::Extent2D size) const {
        auto a = glm::ivec2(glm::clamp(low,glm::vec2(0),glm::vec2(size.width,size.height)));
        auto b = glm::ivec2(glm::ceil(glm::min(high,glm::vec2(size.width,size.height))));
        if (a.x >= b.x || a.y >= b.y) return {};
        return {{a.x,a.y},{uint32_t(b.x-a.x),uint32_t(b.y-a.y)}};
    }
};

// Quadrados de um mapa do sol a restaurar da cópia parada antes de redesenhar o que se move.
struct SunTiles {
    static constexpr uint32_t side = 16;
    std::bitset<side*side> set;

    void include(const Bounds& b, const glm::mat4& vp, vk::Extent2D size) {
        SunRegion region;
        region.include(b,vp,size);
        include(region,size);
    }
    void include(const SunRegion& region, vk::Extent2D size) {
        const auto area = region.area(size);
        if (!area.extent.width) return;
        const uint32_t w = size.width/side, h = size.height/side;
        const uint32_t right = (area.offset.x+area.extent.width-1)/w, bottom = (area.offset.y+area.extent.height-1)/h;
        for (uint32_t y = area.offset.y/h; y <= bottom; ++y)
            for (uint32_t x = area.offset.x/w; x <= right; ++x) set.set(y*side+x);
    }
};

// Um mapa de sombra do sol e o trecho dele a refazer.
struct SunMap {
    vk::Extent2D size;
    glm::mat4 vp{0};
    SunRegion dirty;
    glm::vec3 direction{};
    glm::vec3 eye{};           // Vista de quando o mapa foi refeito inteiro.
    float half = 0;            // Zero: ajustado à cena.
    float angularBudget = 0;   // Tangente que a luz pode girar antes de refazer o mapa.

    // O disco do sol, de .0093 rad, já borra a borda na mesma proporção da distância: um nono dele não aparece. Sem
    // esse piso, a profundidade de um mundo de quilômetros levaria a tolerância a zero e o mapa a cada quadro.
    static constexpr float unseen = .0093f/9;

    void orient(glm::vec3 next, glm::vec3 span) {
        direction = next;
        angularBudget = std::max(unseen,.5f*std::min(span.x/size.width,span.y/size.height)/span.z);
    }
    bool lightMoved(glm::vec3 next) const {
        if (direction == next) return false;
        const float aligned = glm::dot(direction,next);
        // O erro no plano é a distância entre oclusor e receptor × tan(ângulo).
        return aligned <= 0.f || glm::length(glm::cross(direction,next)) >= angularBudget*aligned;
    }

    void include(const Bounds& b) { dirty.include(b,vp,size); }
};

// As plantas de um mapa do sol. A escolha entre malha e cartão sai da vista e da luz guardadas em `map`, para que
// refazer só um trecho repita a do mapa inteiro.
struct SunPlants {
    Buffer& poses;
    uint32_t used = 0; // Já gravadas neste quadro.
    const SunMap* map = nullptr;
    bool distant = false; // O último mapa: todas em cartão.
    float least = 0; // Menor altura desenhada, em metros.
};

// O mapa sem o que se move, para não refazer casas e chão a cada quadro.
struct SunStill {
    Image image{MemoryKind::Shadows};
    SunTiles stale, cloth; // A restaurar no próximo; onde o tecido foi desenhado por último.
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
    HighTextures highTextures;
    Header header{};
    std::vector<BatchWork> work;
    struct PlantDraw {
        const Studio::Instance* item;
        uint32_t model;
        uint8_t level;
        float fade;
        float away; // m até o olho.
        float core = -1; // Raio de madeira que a câmera não atravessa; negativo mantém a planta inteira.

        Studio::Transform pose(glm::vec3 eye) const {
            auto result = item->transform;
            // A rotação estática usa só xy. z carrega o pontilhado; w, o azimute local do cartão em oitavos ou, na
            // malha, `core`.
            result.rotation.z = fade;
            result.rotation.w = core;
            if (fade > 0) {
                const auto offset = eye - item->bounds.center;
                result = facing(*item,glm::normalize(glm::vec2(offset.x,offset.z)),fade);
            }
            return result;
        }
        // O cartão de pé no centro da planta, virado para `n` no plano XZ.
        static Studio::Transform facing(const Studio::Instance& item, glm::vec2 n, float fade) {
            const glm::vec2 axis(item.transform.rotation);
            const float angle = std::atan2(glm::dot(axis,n),axis.x*n.y-axis.y*n.x);
            return {glm::vec4(item.bounds.center,item.transform.positionScale.w),
                    {n.y,-n.x,fade,angle*(4.f/3.14159265f)}};
        }
    };
    std::vector<PlantDraw> plantItems; // Plantas vistas pela câmera; ver gatherPlants.
    struct PlantCast { const Studio::Instance* item; uint32_t model; uint8_t level; bool card; float ahead; };
    std::vector<PlantCast> plantCasts; // Reaproveitada a cada mapa; ver castPlants.
    size_t plantsWhole = 0; // As primeiras de plantItems, malha ou cartão sem pontilhado: entram em drawDepth.
    float plantSpan = 0; // Menor altura desenhada a 1 m do olho; ver select.
    float clearing = 0; // Metros até onde a folhagem se abre em volta da lente; zero não abre. Ver View::clearing.
    std::vector<Batch> batches;
    std::vector<MeshLevels> levels; // Um por lote.
    std::vector<uint8_t> opaqueAtlas; // Um por lote, válido para todos os níveis.
    std::vector<Bounds> bounds;
    std::array<RigPose,rigSlots> rig{}; // Poses do veículo neste quadro, para o desenho e os raios.
    // Caixa em repouso de cada peça articulada na malha residente; mínimo maior que o máximo sem vértices.
    std::array<glm::vec3,maxRig> rigLow{}, rigHigh{};
    Visibility camera, light;
    glm::vec3 probeCenter{};
    bool probeIndoors = false; // A sonda exibida é de um cômodo.
    // Captura em curso: as faces vão para `probeNext`, e a sonda exibida só muda com as seis prontas.
    struct { glm::vec3 center{}, sky{}; uint32_t face = 6; bool indoors = false; } capture;
    std::array<bool,6> lampWind{};
    std::array<bool,6> lampDirty{};
    Buffer geometry{MemoryKind::Geometry};
    Buffer exposure{MemoryKind::Upload};
    Image albedo{MemoryKind::SceneTextures}, normals{MemoryKind::SceneTextures}, valley{MemoryKind::SceneTextures};
    Image smallColor{MemoryKind::SceneTextures}, smallNormal{MemoryKind::SceneTextures};
    Image shadow{MemoryKind::Shadows}, lampShadow{MemoryKind::Shadows};
    Image probe{MemoryKind::Lighting}, probeNext{MemoryKind::Lighting}, probeDepth{MemoryKind::Lighting}, irradiance{MemoryKind::Lighting};
    std::vector<LightVolume> volumes; // Uma por casa, em células de 25 cm do atlas de luz.
    Sectors sectors;
    ScreenLights lights;
    std::array<Image,2> bounce{Image{MemoryKind::Lighting},Image{MemoryKind::Lighting}}; // Campo exibido e o próximo.
    Studio studio;
    std::unique_ptr<Buffer> models;
    Image modelColor{MemoryKind::SceneTextures}, modelNormal{MemoryKind::SceneTextures};
    std::array<const WorldMesh*,3> worldMeshes{};
    uint32_t movingTurn{}; // Quadro da vez, de 0 a 2, em dirtyMoving.
    std::shared_ptr<WorldMesh> remnants;
    std::array<vk::UniqueImageView, 6> lampFaces, probeFaces;
    Image fixedShadow{MemoryKind::Shadows};
    std::vector<vk::UniqueImageView> fixedFaces;
    std::vector<Cube> cubes;
    std::vector<int16_t> cubeOf;       // Por luz: o cubo dela ou -1.
    std::vector<float> cubeStrength;   // Por luz: 1 quando o cubo já está inteiro; sobe aos poucos.
    std::vector<std::pair<float,int>> claims;
    glm::mat4 lampProjection;
    SunMap sun{shadowSize};
    SunStill sunStill, midStill; // Do mapa próximo e do de 72 m.
    bool midDue = false;         // O que se move entra no de 72 m neste quadro.
    std::array<SunMap,2> sunFar{SunMap{farShadowSize},SunMap{farShadowSize}};
    Image farShadow{MemoryKind::Shadows};
    std::array<vk::UniqueImageView,2> farFaces;
    vk::Extent2D farExtent{};
    glm::vec4 sunScale{};
    double sunTime = -1, lampTime = -1;
    uint32_t farTurn = 0;
    bool farWaited = false; // O mapa próximo girou no quadro anterior e os largos cederam a vez.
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
        // Poses das plantas, lidas só no passe de superfícies.
        bindings[textureCount + 20] = {textureCount + 20, storage, 1, vk::ShaderStageFlagBits::eVertex};
        // Residência do atlas por ID lógico (TextureStream::table).
        bindings[textureCount + 25] = {textureCount + 25, storage, 1, pixelStages};
        constexpr auto climateStages = vk::ShaderStageFlagBits::eFragment | vk::ShaderStageFlagBits::eCompute;
        bindings[textureCount + 26] = {textureCount + 26, type, 1, climateStages};
        bindings[textureCount + 27] = {textureCount + 27, type, 1, climateStages};
        bindings[weatherCoverBinding] = {weatherCoverBinding, storage, 1, climateStages};
        sets = gpu.device->createDescriptorSetLayoutUnique({.bindingCount = uint32_t(std::size(bindings)), .pBindings = bindings});
        vk::DescriptorPoolSize sizes[] = {{type, 2 * samplerCount}, {uniform, 2}, {storage, 2 * storageCount}};
        descriptors = gpu.device->createDescriptorPoolUnique({.maxSets = 2, .poolSizeCount = 3, .pPoolSizes = sizes});
        vk::PushConstantRange constants{vk::ShaderStageFlagBits::eVertex, 0, sizeof(glm::mat4)+sizeof(Studio::Transform)};
        layout = gpu.device->createPipelineLayoutUnique({.setLayoutCount = 1, .pSetLayouts = &*sets,
            .pushConstantRangeCount = 1, .pPushConstantRanges = &constants});
    }

    // Residência das texturas do quadro; a tabela vai à GPU no mesmo comando das páginas. Fora de um passe.
    // `high`: o canal de câmera secundária não disputa o buffer de upload do quadro principal.
    template<class Visible>
    void streamTextures(vk::CommandBuffer cmd, const Uniforms& data, glm::vec3 eye, bool high, Visible&& visible) {
        stream.update(cmd,data.finish,glm::vec3(data.eyeExposure),albedo,normals,visible);
        if (high) highTextures.update(cmd,stream.rows(),eye,visible);
        stream.publish(cmd);
    }

    // Bloco TXL1 sobre as camadas que a cena já tem.
    AtlasPatch readTextures(std::span<const std::byte> block) const {
        return parseAtlas([&](uint64_t at, void* out, uint64_t bytes) {
            if (at > block.size() || bytes > block.size()-at) return false;
            std::memcpy(out,block.data()+at,bytes);
            return true;
        },block.size(),stream.total());
    }
    // Recusa antes de qualquer mudança na cena o que `applyTextures` recusaria.
    void checkTextures(std::span<const std::byte> block) const {
        if (!block.empty()) readTextures(block);
    }
    // Camadas novas e substituídas na cena aberta; exige GPU ociosa. Verdadeiro: refazer os descritores.
    [[nodiscard]] bool applyTextures(const GPU& gpu, std::span<const std::byte> block) {
        if (block.empty()) return false;
        const auto patch = readTextures(block);
        const auto source = std::make_shared<AtlasSource>(std::vector<std::byte>(block.begin(),block.end()));
        const bool thumbnails = stream.patch(gpu,patch,source,albedo,normals,smallColor,smallNormal);
        return highTextures.replace(gpu,patch,source) || thumbnails;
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
        studio.cutout.assign(studio.models.size(),0);
        if (studio.models.empty() && !studio.materials) return;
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
                for (uint32_t j = m.first; j < m.first+m.count; ++j) {
                    const auto& vertex = vertices[indices[j]];
                    studio.glazed[k] |= uint8_t(((vertex.lamp >> 16) & 0xff) > 127);
                    studio.cutout[k] |= uint8_t((vertex.day >> 24) == Studio::leafFamily);
                }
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

    // Atlas de luz: confere antes de qualquer mudança. Com outra grade (zero mantém) ou com volume que ganhou outro
    // lugar, os texels dele têm de vir junto: nada é copiado do que havia.
    void checkLight(glm::uvec3 grid, std::span<const LightVolume> next, std::span<const VolumeField> fields) const {
        if (grid == glm::uvec3(0)) grid = header.grid;
        if (next.empty()) next = volumes;
        if (glm::any(glm::lessThan(grid,glm::uvec3(2))) || glm::any(glm::greaterThan(grid,glm::uvec3(4096,64,64))) ||
            next.size() > volumeLimit) throw std::runtime_error("Grade de luz das casas além do limite do atlas");
        std::array<bool,volumeLimit> sent{};
        for (const auto& field : fields) {
            if (field.volume >= next.size()) throw std::runtime_error("Luz de casa sem volume");
            const size_t row = size_t(next[field.volume].width)*next[field.volume].depth*24*4;
            if (!row || field.texels.empty() || field.texels.size() % row || field.texels.size()/row > grid.y)
                throw std::runtime_error("Luz de casa com tamanho diferente do volume");
            sent[field.volume] = true;
        }
        for (size_t i = 0; i < next.size(); ++i) {
            const auto& v = next[i];
            if (!std::isfinite(v.origin.x+v.origin.y) || v.width < 2 || v.depth < 2 || v.depth > grid.z ||
                v.width > grid.x || v.at > grid.x-v.width) throw std::runtime_error("Volume de luz fora do atlas");
            const bool stays = grid == header.grid && i < volumes.size() && v.at == volumes[i].at &&
                               v.width == volumes[i].width && v.depth == volumes[i].depth;
            if (!stays && !sent[i]) throw std::runtime_error("Falta a luz de um volume que mudou no atlas");
        }
    }
    void createLightImages(const GPU& gpu) {
        const auto grid = header.grid * glm::uvec3(1,1,24);
        irradiance.create(gpu, {grid.x,grid.y}, Format::eR8G8B8A8Unorm, Usage::eSampled | Usage::eTransferDst,
                          1, 1, false, grid.z);
        for (auto& image : bounce)
            image.create(gpu, {grid.x,grid.y}, Format::eR16G16B16A16Sfloat, Usage::eSampled | Usage::eTransferDst,
                         1, 1, false, header.grid.z*Bounce::slices);
    }
    // Atlas sem pré-cálculo: escuro até receber os volumes.
    void clearIrradiance(vk::CommandBuffer cmd) const {
        transition(cmd, irradiance.handle, irradiance.range, Layout::eUndefined, Layout::eTransferDstOptimal,
                   Stage::eNone, {}, Stage::eTransfer, Access::eTransferWrite);
        cmd.clearColorImage(irradiance.handle, Layout::eTransferDstOptimal,
                            vk::ClearColorValue{std::array{0.f,0.f,0.f,0.f}}, irradiance.range);
        transition(cmd, irradiance.handle, irradiance.range, Layout::eTransferDstOptimal, Layout::eShaderReadOnlyOptimal,
                   Stage::eTransfer, Access::eTransferWrite, Stage::eAllCommands, Access::eShaderSampledRead);
    }
    // Grava os texels novos no atlas, já legível; acima da altura que o volume trouxe, zero. O retorno vive até o
    // envio de `cmd` terminar.
    [[nodiscard]] std::unique_ptr<Buffer> writeFields(const GPU& gpu, vk::CommandBuffer cmd,
                                                     std::span<const VolumeField> fields) const {
        size_t bytes = 0;
        for (const auto& field : fields)
            bytes += size_t(volumes[field.volume].width)*header.grid.y*volumes[field.volume].depth*24*4;
        if (!bytes) return {};
        auto staging = std::make_unique<Buffer>(MemoryKind::Upload);
        staging->create(gpu,bytes,vk::BufferUsageFlagBits::eTransferSrc,
                        VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);
        std::memset(staging->mapped,0,bytes);
        std::vector<vk::BufferImageCopy> regions;
        size_t at = 0;
        for (const auto& field : fields) {
            const auto& v = volumes[field.volume];
            const size_t line = size_t(v.width)*4, height = field.texels.size()/(line*v.depth*24);
            const size_t slice = line*header.grid.y*v.depth;
            for (size_t z = 0; z < size_t(v.depth)*24; ++z)
                std::memcpy(static_cast<std::byte*>(staging->mapped)+at+z*line*header.grid.y,
                            field.texels.data()+z*line*height,line*height);
            for (uint32_t f = 0; f < 24; ++f)
                regions.push_back({.bufferOffset = at+f*slice, .imageSubresource = {Aspect::eColor,0,0,1},
                                   .imageOffset = {int(v.at),0,int(f*header.grid.z)},
                                   .imageExtent = {v.width,header.grid.y,v.depth}});
            at += 24*slice;
        }
        check(vmaFlushAllocation(staging->allocator,staging->memory,0,bytes));
        transition(cmd, irradiance.handle, irradiance.range, Layout::eShaderReadOnlyOptimal, Layout::eTransferDstOptimal,
                   Stage::eAllCommands, Access::eShaderSampledRead, Stage::eTransfer, Access::eTransferWrite);
        cmd.copyBufferToImage(staging->handle, irradiance.handle, Layout::eTransferDstOptimal, regions);
        transition(cmd, irradiance.handle, irradiance.range, Layout::eTransferDstOptimal, Layout::eShaderReadOnlyOptimal,
                   Stage::eTransfer, Access::eTransferWrite, Stage::eAllCommands, Access::eShaderSampledRead);
        return staging;
    }
    // Campos de rebote sem mudança sobre o pré-cálculo.
    void clearBounce(vk::CommandBuffer cmd, Layout from) const {
        for (const auto& image : bounce) {
            transition(cmd, image.handle, image.range, from, Layout::eTransferDstOptimal,
                       Stage::eAllCommands, {}, Stage::eTransfer, Access::eTransferWrite);
            cmd.clearColorImage(image.handle, Layout::eTransferDstOptimal,
                                vk::ClearColorValue{std::array{1.f,1.f,1.f,1.f}}, image.range);
            transition(cmd, image.handle, image.range, Layout::eTransferDstOptimal, Layout::eShaderReadOnlyOptimal,
                       Stage::eTransfer, Access::eTransferWrite, Stage::eAllCommands, Access::eShaderSampledRead);
        }
    }
    // Casas mudadas: grade (zero mantém), lugares no atlas (vazio mantém) e a luz refeita. Já conferidos; exige GPU
    // ociosa. Verdadeiro quando o atlas é outra imagem e os conjuntos de descritores precisam dela.
    bool relightHouses(const GPU& gpu, glm::uvec3 grid, std::span<const LightVolume> next,
                       std::span<const VolumeField> fields) {
        const bool regrid = grid != glm::uvec3(0) && grid != header.grid;
        if (regrid) header.grid = grid;
        if (!next.empty()) volumes.assign(next.begin(),next.end());
        if (regrid) createLightImages(gpu);
        auto cmd = gpu.allocate();
        cmd.begin({.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
        if (regrid) clearIrradiance(cmd);
        const auto staging = writeFields(gpu,cmd,fields);
        // Os rebotes anteriores foram medidos nas casas de antes.
        clearBounce(cmd,regrid ? Layout::eUndefined : Layout::eShaderReadOnlyOptimal);
        cmd.end();
        gpu.queue.submit(vk::SubmitInfo{.commandBufferCount = 1, .pCommandBuffers = &cmd});
        gpu.queue.waitIdle();
        gpu.device->freeCommandBuffers(*gpu.pool,cmd);
        return regrid;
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
    // Sem exterior, o mapa largo é um ponto.
    void createFarShadow(const GPU& gpu) {
        farExtent = sectors.active() ? farShadowSize : vk::Extent2D{1,1};
        for (auto& face : farFaces) face.reset();
        farShadow.create(gpu, farExtent, depthFormat,
                         Usage::eDepthStencilAttachment | Usage::eSampled | Usage::eTransferDst, 1, uint32_t(farFaces.size()));
        midStill.image.create(gpu, farExtent, depthFormat, Usage::eDepthStencilAttachment | Usage::eTransferSrc);
        for (uint32_t i = 0; i < farFaces.size(); ++i)
            farFaces[i] = gpu.device->createImageViewUnique({.image = farShadow.handle,
                .viewType = vk::ImageViewType::e2D, .format = depthFormat, .subresourceRange = {Aspect::eDepth,0,1,i,1}});
    }
    // O exterior nasceu depois da carga. Verdadeiro pede os conjuntos de descritores de novo.
    bool raiseFarShadow(const GPU& gpu) {
        if (!sectors.active() || farExtent == farShadowSize) return false;
        gpu.device->waitIdle();
        createFarShadow(gpu);
        auto cmd = gpu.allocate();
        cmd.begin({.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
        transition(cmd, farShadow.handle, farShadow.range, Layout::eUndefined, Layout::eShaderReadOnlyOptimal,
                   Stage::eNone, {}, Stage::eFragmentShader, Access::eShaderSampledRead);
        cmd.end();
        gpu.queue.submit(vk::SubmitInfo{.commandBufferCount = 1, .pCommandBuffers = &cmd});
        gpu.queue.waitIdle();
        gpu.device->freeCommandBuffers(*gpu.pool,cmd);
        resun();
        return true;
    }
    void dirtySun(const Bounds& b) {
        sun.include(b);
        if (sectors.active()) for (auto& map : sunFar) map.include(b);
    }
    // Quem se move na rua suja a sombra de perto e o mapa de 72 m, refeito um quadro em cada três. Quem some (`gone`) não
    // espera a vez.
    void dirtyMoving(const Bounds& b, glm::vec3 eye, bool gone = false) {
        sunStill.stale.include(b,sun.vp,sun.size);
        const float away = glm::distance(b.center,eye);
        if (away < 25.f) {
            dirtyFixed(b);
            dirtyLamp(b);
        }
        if (!sectors.active() || away >= movingShadow + 2.f) return;
        midStill.stale.include(b,sunFar[0].vp,sunFar[0].size);
        midDue |= gone || movingTurn == 0;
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
            if (part.own || !(part.count[WorldMesh::Opaque] || part.count[WorldMesh::Cutout])) continue;
            if (eye && sectors.active()) { dirtyMoving(part.bounds,*eye); continue; }
            dirtySun(part.bounds);
            dirtyLamp(part.bounds);
            dirtyFixed(part.bounds);
        }
    }

    // As peças residentes do veículo não ficam em repouso: caixas e sombras acompanham `rig`. Diz se alguma mudou.
    bool placeRig(glm::vec3 eye) {
        bool moved = false;
        for (size_t i = 0; i < batches.size(); ++i) {
            const Batch& b = batches[i];
            if (!b.rigged()) continue;
            const RigPose& pose = rig[b.motion-rigSlot];
            const glm::mat3 r = glm::mat3_cast(glm::quat(pose.turn.w,pose.turn.x,pose.turn.y,pose.turn.z));
            const Bounds next{r*b.center+glm::vec3(pose.at),
                              glm::abs(r[0])*b.half.x+glm::abs(r[1])*b.half.y+glm::abs(r[2])*b.half.z};
            if (glm::distance(next.center,bounds[i].center) < .002f && glm::distance(next.half,bounds[i].half) < .002f) continue;
            dirtyMoving(bounds[i],eye,true);
            bounds[i] = next;
            dirtyMoving(next,eye);
            moved = true;
        }
        return moved;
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
    void select(const glm::mat4& vp, glm::vec3 eye, vk::Extent2D size, float ground) {
        const float pixel = pixelSize(vp,float(size.width),float(size.height));
        const float deviation = studio.distances.detail*pixel;
        plantSpan = 4.f*pixel;
        const Frustum frustum(vp);
        camera.select(batches,bounds,frustum,eye,deviation,studio.distances.facade,
                      sectors.active() ? sectors.view() : FLT_MAX);
        if (sectors.active()) sectors.gather(frustum,camera,ground);
        camera.hide(bounds,levels,batches);
        if (sectors.active()) sectors.cull(camera,deviation);
        for (auto& item : studio.instances)
            item.level = settle(item.level,deviation*item.bounds.distance(eye)/item.transform.positionScale.w);
        for (auto& piece : studio.fleet)
            piece.level = settle(piece.level,deviation*piece.bounds.distance(eye)/piece.now.positionScale.w);
    }

    // Desenhada por gatherPlants e drawPlants no passe da câmera, não uma a uma.
    bool planted(const Studio::Instance& item) const {
        return (item.cardStart > 0 || item.id.starts_with("pcg/")) && !studio.glazed[item.model];
    }

    // Plantas que a câmera vê, já com nível, cartão e pose no SSBO do quadro. Vale para drawDepth e drawVisible.
    void gatherPlants(const Frustum& frustum, Buffer& plants) {
        plantItems.clear();
        for (const auto& item : studio.instances) {
            if (!planted(item) || item.hidden || !frustum.sees(item.bounds)) continue;
            const float away = item.bounds.distance(camera.eye);
            // Nada fica de pé onde o relevo já acabou.
            if (sectors.active() && away >= sectors.ground()) continue;
            // Com menos de quatro pixels de altura, só custa.
            if (2.f*item.bounds.half.y < plantSpan*away) continue;
            // Junto à lente vale a malha inteira: só ela passa em drawDepth, onde a folhagem se abre.
            const bool open = away < clearing && studio.cutout[item.model];
            float fade = 0;
            if (item.cardStart > 0 && !open) {
                const auto delta = camera.eye - item.bounds.center;
                const float horizontal = glm::length(glm::vec2(delta.x,delta.z));
                const float start = item.cardStart * item.transform.positionScale.w;
                // A vista de topo não tem representação em um atlas de azimutes; de longe, o achatamento passa.
                if (horizontal > start) {
                    const float steep = glm::clamp(horizontal/(2.f*start),1.f,3.f);
                    fade = glm::smoothstep(start,1.25f*start,horizontal) *
                           (1.f-glm::smoothstep(.4f*steep,.8f*steep,std::abs(delta.y)/horizontal));
                }
            }
            const float core = open ? item.core*item.transform.positionScale.w : -1.f;
            if (fade < 1) plantItems.push_back({&item,item.model,item.level,-fade,away,core});
            if (fade > 0) plantItems.push_back({&item,item.card,0,fade,away});
        }
        // Malhas inteiras, cartões inteiros e as duas metades da troca; em cada grupo, um intervalo por modelo e nível,
        // de perto para longe.
        std::sort(plantItems.begin(),plantItems.end(),[](const PlantDraw& a, const PlantDraw& b) {
            const auto group = [](float fade) { return fade == 0 ? 0 : fade == 1 ? 1 : fade < 0 ? 2 : 3; };
            return std::tuple(group(a.fade),a.level,a.model,a.away) < std::tuple(group(b.fade),b.level,b.model,b.away);
        });
        const size_t posed = std::min<size_t>(plantItems.size(),plantLimit);
        plantsWhole = 0;
        while (plantsWhole < posed && (plantItems[plantsWhole].fade == 0 || plantItems[plantsWhole].fade == 1)) ++plantsWhole;
        if (!posed) return;
        auto* poses = static_cast<Studio::Transform*>(plants.mapped);
        for (size_t i = 0; i < posed; ++i) poses[i] = plantItems[i].pose(camera.eye);
        check(vmaFlushAllocation(plants.allocator,plants.memory,0,posed*sizeof(Studio::Transform)));
    }

    // Um desenho por intervalo de mesmo modelo e nível, com a pose no SSBO; além de plantLimit, um por planta.
    uint32_t drawPlants(vk::CommandBuffer cmd, size_t start, size_t last) const {
        uint32_t triangles = 0;
        while (start < last) {
            const auto& head = plantItems[start];
            const auto mesh = studio.levels[head.model][head.level];
            size_t end = start + 1;
            if (start < plantLimit) {
                while (end < std::min<size_t>(last,plantLimit) && plantItems[end].model == head.model &&
                       plantItems[end].level == head.level) ++end;
                cmd.drawIndexed(mesh.count,uint32_t(end-start),mesh.first,0,plantBase+uint32_t(start));
            } else {
                const auto pose = head.pose(camera.eye);
                cmd.pushConstants(*layout,vk::ShaderStageFlagBits::eVertex,sizeof(glm::mat4),sizeof(pose),&pose);
                cmd.drawIndexed(mesh.count,1,mesh.first,0,2);
            }
            triangles += (mesh.count/3)*uint32_t(end-start);
            start = end;
        }
        return triangles;
    }

    // As plantas num mapa do sol, um desenho por modelo e nível. Onde a câmera já mostra o cartão, a sombra também sai
    // de um, virado para a luz: a malha inteira de milhares de árvores custava dezenas de milissegundos. `deviation`
    // como em drawVisible.
    void castPlants(vk::CommandBuffer cmd, const Frustum& frustum, SunPlants& plants, float deviation) {
        const auto& map = *plants.map;
        const glm::vec2 level(map.direction.x,map.direction.z);
        const float flat = glm::length(level);
        const bool cards = map.half > 0 && map.direction.y < cardSteep*flat;
        plantCasts.clear();
        // Levas da luz para trás: a planta da frente já encobre as outras, e o recorte por alfa delas nem é lido. Dentro
        // da leva, as de mesma malha se juntam.
        constexpr size_t wave = 64;
        for (const auto& item : studio.instances) {
            if (!planted(item) || item.hidden || 2.f*item.bounds.half.y < plants.least || !frustum.sees(item.bounds)) continue;
            const float scale = item.transform.positionScale.w;
            const float ahead = glm::dot(map.direction,item.bounds.center);
            const glm::vec2 away(item.bounds.center.x-map.eye.x,item.bounds.center.z-map.eye.z);
            // A distância em que gatherPlants termina a troca.
            if (cards && item.cardStart > 0 && (plants.distant || glm::length(away) > 1.25f*item.cardStart*scale))
                plantCasts.push_back({&item,item.card,0,true,ahead});
            else plantCasts.push_back({&item,item.model,coarsest(deviation/scale),false,ahead});
        }
        std::sort(plantCasts.begin(),plantCasts.end(),[](const PlantCast& a, const PlantCast& b) { return a.ahead > b.ahead; });
        for (size_t start = 0; start < plantCasts.size(); start += wave)
            std::sort(plantCasts.begin()+start,plantCasts.begin()+std::min(start+wave,plantCasts.size()),
                      [](const PlantCast& a, const PlantCast& b) {
                          return std::tuple(a.model,a.level) < std::tuple(b.model,b.level);
                      });
        const auto pose = [&](const PlantCast& plant) {
            if (!plant.card) return plant.item->transform;
            auto result = PlantDraw::facing(*plant.item,level/flat,1);
            // À frente do centro, como a copa que ele substitui: a própria planta segue na sombra dela. Andar na
            // direção da luz não muda a silhueta no mapa.
            const auto& half = plant.item->bounds.half;
            result.positionScale += glm::vec4(map.direction*(.5f*std::min(half.x,half.z)),0);
            return result;
        };
        const size_t posed = std::min<size_t>(plantCasts.size(),plantCastLimit-plants.used);
        const uint32_t first = plantLimit+plants.used;
        auto* poses = static_cast<Studio::Transform*>(plants.poses.mapped)+first;
        for (size_t i = 0; i < posed; ++i) poses[i] = pose(plantCasts[i]);
        if (posed) check(vmaFlushAllocation(plants.poses.allocator,plants.poses.memory,first*sizeof(Studio::Transform),
                                            posed*sizeof(Studio::Transform)));
        plants.used += uint32_t(posed);
        for (size_t start = 0, end; start < plantCasts.size(); start = end) {
            const auto& head = plantCasts[start];
            const auto mesh = studio.levels[head.model][head.level];
            end = start+1;
            if (start < posed) {
                while (end < posed && plantCasts[end].model == head.model && plantCasts[end].level == head.level) ++end;
                cmd.drawIndexed(mesh.count,uint32_t(end-start),mesh.first,0,plantBase+first+uint32_t(start));
            } else {
                const auto placed = pose(head);
                cmd.pushConstants(*layout,vk::ShaderStageFlagBits::eVertex,sizeof(glm::mat4),sizeof(placed),&placed);
                cmd.drawIndexed(mesh.count,1,mesh.first,0,2);
            }
        }
    }

    // Unir vizinhos visíveis sem criar uma lista de comandos por câmera.
    // A câmera principal também descarta os lotes cobertos pelas paredes.
    // Lâmpada, lanterna e sonda passam em `from` as paredes vistas do seu próprio centro.
    // `deviation` é o desvio tolerado a 1 m desse centro; no sol, sem `from`, a qualquer distância.
    bool drawVisible(vk::CommandBuffer cmd, const glm::mat4& vp, Pass pass, float deviation = 0,
                     const Visibility* from = nullptr, Buffer* plants = nullptr, bool closed = false,
                     Layer layer = Layer::All, SunPlants* casters = nullptr) {
        Frustum frustum(vp);
        auto allowed = [&](const Bounds& b) { return from ? deviation*b.distance(from->eye) : deviation; };
        Run run{cmd};
        // Só no passe de superfícies normal. Não reordenar nem unir lotes através de uma troca.
        Pass current = Pass::Surfaces;
        auto select = [&](Pass next) {
            if (current == next) return;
            run.flush();
            cmd.bindPipeline(vk::PipelineBindPoint::eGraphics,pipelines[next]);
            current = next;
        };
        bool wind = false;
        for (size_t i = 0; i < batches.size(); ++i) {
            if (batches[i].glass() || (pass == Pass::Surfaces ? camera.status[i] != Visibility::Visible :
                batches[i].skipped() || !frustum.sees(bounds[i]) || (from && from->covers(bounds[i])))) continue;
            if (!layered(layer,batches[i].motion == header.doors+3,batches[i].rigged())) continue;
            if (closed) select(opaqueAtlas[i] ? Pass::OpaqueAtlas : Pass::Settled);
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
        // Com `closed`, drawDepth já reuniu as plantas.
        if (plants && !closed) gatherPlants(frustum,*plants);
        for (const auto& item : studio.instances) {
            if (!layered(layer,false,false)) break;
            if (item.hidden || ((plants || casters) && planted(item)) || !frustum.sees(item.bounds)) continue;
            // Nada fica de pé onde o relevo já acabou.
            if (pass == Pass::Surfaces && sectors.active() && item.bounds.distance(camera.eye) >= sectors.ground()) continue;
            if (!bound) {
                cmd.bindVertexBuffers(0,vk::Buffer(models->handle),vk::DeviceSize(0));
                cmd.bindIndexBuffer(models->handle,studio.vertexBytes,vk::IndexType::eUint32);
                bound = true;
            }
            if (closed) select(studio.glazed[item.model] || studio.cutout[item.model] ? Pass::Surfaces : Pass::OpaqueModel);
            const auto mesh = studio.levels[item.model][pass == Pass::Surfaces ? item.level :
                coarsest(allowed(item.bounds)/item.transform.positionScale.w)];
            cmd.pushConstants(*layout,vk::ShaderStageFlagBits::eVertex,sizeof(glm::mat4),
                              sizeof(item.transform),&item.transform);
            cmd.drawIndexed(mesh.count,1,mesh.first,0,2);
        }
        select(Pass::Surfaces);
        if (casters && layered(layer,false,false) && !studio.instances.empty()) {
            if (!bound) {
                cmd.bindVertexBuffers(0,vk::Buffer(models->handle),vk::DeviceSize(0));
                cmd.bindIndexBuffer(models->handle,studio.vertexBytes,vk::IndexType::eUint32);
                bound = true;
            }
            castPlants(cmd,frustum,*casters,deviation);
        }
        // As sombras das lâmpadas e as sondas mantêm a silhueta 3D, acima; os cartões são da câmera e do sol.
        if (plants && !plantItems.empty()) {
            if (!bound) {
                cmd.bindVertexBuffers(0,vk::Buffer(models->handle),vk::DeviceSize(0));
                cmd.bindIndexBuffer(models->handle,studio.vertexBytes,vk::IndexType::eUint32);
                bound = true;
            }
            if (closed) select(Pass::Settled);
            camera.triangles += drawPlants(cmd,0,plantsWhole);
            select(Pass::Surfaces);
            camera.triangles += drawPlants(cmd,plantsWhole,plantItems.size());
        }
        // Peças da frota: só as à vista; no passe de sombra, nada além de 60 m do olho.
        const glm::vec3 eye = from ? from->eye : camera.eye;
        for (const auto& piece : studio.fleet) {
            if (!layered(layer,false,true)) break;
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
            if (!mesh || !layered(layer,false,true) || (i == 0 && pass != Pass::Shadows)) continue; // Os corpos têm drawActors.
            // Na sombra, só a faixa opaca; o recorte vai para Pass::ShadowsCutout.
            const bool surfaces = pass == Pass::Surfaces;
            const auto drawn = mesh->draw(cmd,i == 0 ? 3 : 4,WorldMesh::Opaque,
                pass == Pass::Shadows ? WorldMesh::Cutout : WorldMesh::Bands,frustum,surfaces ? &camera : from,false,
                i == 0 ? shadowEye(from) : nullptr);
            if (surfaces) camera.triangles += drawn/3;
            bound |= drawn > 0;
        }
        if (sectors.active() && pass == Pass::Surfaces) {
            // No diagnóstico de sobreposição o pipeline é outro e não deve mudar.
            SectorPass passSet{};
            if (closed) passSet = {pipelines[Pass::Surfaces],pipelines[Pass::SolidSurfaces],
                                   pipelines[Pass::OpaqueAtlas],pipelines[Pass::Settled],
                                   pipelines[Pass::PlainSector],pipelines[Pass::Dwelling]};
            sectors.draw(cmd,false,false,closed ? &frustum : nullptr,passSet);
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
    // O que não recorta sai um pouco afastado, e a própria superfície passa em eGreater: entre faces coincidentes
    // continua valendo a primeira desenhada. O que recorta sai exato e depois é sombreado em eEqual, sem escrita
    // (Settled): com escrita, o descarte adiaria o teste e as folhas encobertas seriam sombreadas. Lote, nível e
    // descarte de faces têm de ser iguais nos dois passes. As plantas inteiras seguem a regra do recorte.
    void drawDepth(vk::CommandBuffer cmd, const glm::mat4& vp, Buffer& plants) {
        cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, pipelines[Pass::Depth]);
        cmd.setCullMode(vk::CullModeFlagBits::eNone);
        bindGeometry(cmd);
        Run run{cmd};
        bool opaque = false;
        for (size_t i = 0; i < batches.size(); ++i) {
            if (camera.status[i] != Visibility::Visible || batches[i].glass()) continue;
            if (opaque != bool(opaqueAtlas[i])) {
                run.flush();
                opaque = !opaque;
                cmd.bindPipeline(vk::PipelineBindPoint::eGraphics,pipelines[opaque ? Pass::OpaqueDepth : Pass::Depth]);
            }
            run.add(levels[i][camera.level[i]]);
        }
        run.flush();
        const Frustum frustum(vp);
        gatherPlants(frustum,plants);
        if (opaque) cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, pipelines[Pass::Depth]);
        if (plantsWhole) {
            cmd.bindVertexBuffers(0,vk::Buffer(models->handle),vk::DeviceSize(0));
            cmd.bindIndexBuffer(models->handle,studio.vertexBytes,vk::IndexType::eUint32);
            drawPlants(cmd,0,plantsWhole);
            bindGeometry(cmd);
        }
        if (sectors.active()) {
            sectors.draw(cmd,true,false,&frustum,{pipelines[Pass::Depth],pipelines[Pass::SolidDepth],
                                                  pipelines[Pass::OpaqueDepth],pipelines[Pass::Depth]});
        }
    }

    // Há vidro da casa à vista? Evita abrir o passe transparente à toa.
    bool glassVisible() const {
        for (size_t i = 0; i < batches.size(); ++i)
            if (batches[i].glass() && camera.status[i] == Visibility::Visible) return true;
        return sectors.glassVisible();
    }

    // Passe transparente: vidro da casa, vidros com fundo opaco do bairro e instâncias Studio.
    bool drawBlend(vk::CommandBuffer cmd, const glm::mat4& vp) {
        bindGeometry(cmd);
        for (size_t i = 0; i < batches.size(); ++i) {
            if (!batches[i].glass() || camera.status[i] != Visibility::Visible) continue;
            cmd.drawIndexed(levels[i][0].count, 1, levels[i][0].first, 0, 1);
        }
        const bool sectorGlass = sectors.glassVisible();
        if (sectorGlass) sectors.draw(cmd,false,true);
        if (studio.instances.empty() || !models) return sectorGlass;
        Frustum frustum(vp);
        bool bound = false, drawn = sectorGlass;
        for (const auto& item : studio.instances) {
            if (item.hidden || !studio.glazed[item.model] || !frustum.sees(item.bounds)) continue;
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
              float nearest = 0, const glm::mat4* walls = nullptr, bool distant = false, Layer layer = Layer::All,
              const glm::mat4* lens = nullptr, SunPlants* casters = nullptr) {
        auto cull = lens ? *lens : vp;
        if (area.extent.width) {
            // O recorte só muda o teste dos lotes, não a projeção usada no desenho.
            glm::vec2 pixel = 2.f / glm::vec2(size.width,size.height);
            auto lo = glm::vec2(area.offset.x,area.offset.y) * pixel - 1.f;
            auto hi = lo + glm::vec2(area.extent.width,area.extent.height) * pixel;
            cull = glm::ortho(lo.x,hi.x,lo.y,hi.y,0.f,-1.f) * vp;
        } else area = vk::Rect2D{{0,0},size};
        vk::RenderingAttachmentInfo depth{.imageView = face, .imageLayout = Layout::eDepthStencilAttachmentOptimal,
            .loadOp = layer == Layer::Live || layer == Layer::Moving ? vk::AttachmentLoadOp::eLoad : vk::AttachmentLoadOp::eClear,
            .storeOp = vk::AttachmentStoreOp::eStore, .clearValue = vk::ClearDepthStencilValue{1.f, 0}};
        cmd.beginRendering({.renderArea = area, .layerCount = 1, .pDepthAttachment = &depth});
        viewport(cmd, size, area, nearest);
        cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, pipelines[Pass::Shadows]);
        bindGeometry(cmd);
        cmd.pushConstants(*layout, vk::ShaderStageFlagBits::eVertex, 0, sizeof(vp), &vp);
        bool wind = drawVisible(cmd, cull, Pass::Shadows,
            studio.distances.shadow()*pixelSize(vp,float(size.width),float(size.height)), from, nullptr, false, layer, casters);
        bool cutoutBound = false;
        const Frustum shadowFrustum(cull);
        if (sectors.active()) {
            // Peças menores que dois texels do mapa largo só fariam ruído.
            wind |= sectors.cast(cmd,shadowFrustum,distant,distant ? 2*pixelSize(vp,float(size.width),float(size.height)) : 0.f,
                                 from,false,{pipelines[Pass::Shadows],pipelines[Pass::SolidShadows]},layer,
                                 from ? pixelSize(vp,float(size.width),float(size.height)) : 0.f,
                                 studio.distances.shadow()*pixelSize(vp,float(size.width),float(size.height)));
            bindGeometry(cmd);
        }
        for (size_t i = 0; i < worldMeshes.size(); ++i) {
            const auto* mesh = worldMeshes[i];
            if (!mesh || !layered(layer,false,true) || std::ranges::none_of(mesh->parts,[](const auto& part) { return part.count[WorldMesh::Cutout] > 0; }))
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
            if (sectors.active()) {
                sectors.cast(cmd,close,false,0,nullptr,true,{},Layer::All,0,.004f);
                bindGeometry(cmd);
            }
        }
        cmd.endRendering();
        return wind;
    }

    // Refaz o que mudou nos mapas do sol. Sem exterior, um só mapa ajustado à cena; com ele,
    // o próximo acompanha a vista e os largos cobrem o resto do alcance. `cut`: a vista pulou e nenhum mapa espera a vez.
    // Diz se a iluminação dos mapas mudou de direção ou se algum mapa largo foi refeito.
    bool castSun(vk::CommandBuffer cmd, glm::vec3 direction, glm::vec3 eye, double time, bool cut, bool exact, Buffer& poses,
                 auto stamp) {
        SunPlants plants{poses};
        const bool windMoved = time != sunTime;
        sunTime = time;
        const auto view = glm::lookAt(direction, glm::vec3(0), glm::vec3(0,1,0));
        const auto extent = [&](const Bounds& box, float margin) {
            const glm::mat3 m{glm::abs(glm::vec3(view[0])),glm::abs(glm::vec3(view[1])),glm::abs(glm::vec3(view[2]))};
            const glm::vec3 center = view * glm::vec4(box.center,1), half = m*box.half + margin;
            return std::pair{center-half,center+half};
        };
        bool rotated = false;
        const auto update = [&](SunMap& map, const Image& image, vk::ImageView face, uint32_t layer, float half,
                                float drift, bool distant, SunStill* still) {
            const bool full = map.half != half || (exact ? map.direction != direction : map.lightMoved(direction)) ||
                (half > 0 && glm::any(glm::greaterThan(glm::abs(glm::vec2(map.vp*glm::vec4(eye,1))),glm::vec2(drift/half))));
            if (full) {
                glm::vec3 low(FLT_MAX), high(-FLT_MAX);
                const auto add = [&](const Bounds& box, float margin) {
                    const auto [a,b] = extent(box,margin);
                    low = glm::min(low,a);
                    high = glm::max(high,b);
                };
                for (const auto& box : bounds) add(box,.20f);
                map.half = half;
                if (half > 0) {
                    add(sectors.bounds,.20f);
                    // Na grade de texels, refazer o mapa em outro ponto não muda a borda das sombras.
                    const glm::vec2 texel = 2.f*half/glm::vec2(map.size.width,map.size.height);
                    const glm::vec2 center = glm::round(glm::vec2(view*glm::vec4(eye,1))/texel)*texel;
                    low = {center-half,low.z};
                    high = {center+half,high.z};
                }
                rotated |= map.direction != direction;
                map.eye = eye;
                map.orient(direction,high-low);
                map.vp = glm::ortho(low.x,high.x,low.y,high.y,-high.z,-low.z) * view;
                if (!distant) sunScale = {1.f/glm::vec2(high-low), high.z-low.z, 0.f};
            }
            const vk::Rect2D area = full ? vk::Rect2D{} : map.dirty.area(map.size);
            const bool altered = full || area.extent.width;
            const uint32_t mapIndex = distant ? layer+1 : 0;
            plants.map = &map;
            plants.distant = distant && !still;
            plants.least = distant ? 4.f*map.half/float(map.size.width) : 0.f; // Dois texels, como nos setores.
            if (still) {
                if (!distant && (full || windMoved)) restless();
                if (!altered && (still->stale.set.none() || (distant && !midDue))) return false;
                if (distant) midDue = false;
                still->stale.include(map.dirty,map.size);
                map.dirty = {};
                if (full) still->stale.set.set();
                stamp(mapIndex,uint32_t(still->stale.set.count())*(map.size.width/SunTiles::side)*(map.size.height/SunTiles::side));
                if (altered) castStill(cmd,map,*still,area,full,distant,plants);
                castLive(cmd,map,*still,image,face,layer,full,distant);
                stamp(mapIndex,0);
                return true;
            }
            if (!altered) return false;
            map.dirty = {};
            const auto pixels = full ? map.size.width*map.size.height : area.extent.width*area.extent.height;
            stamp(mapIndex,pixels);
            // CLEAR só afeta renderArea. Preservar os demais texels entre atualizações.
            const vk::ImageSubresourceRange range{Aspect::eDepth,0,1,layer,1};
            transition(cmd, image.handle, range, full ? Layout::eUndefined : Layout::eShaderReadOnlyOptimal,
                       Layout::eDepthStencilAttachmentOptimal,
                       Stage::eFragmentShader, Access::eShaderSampledRead, depthStages, Access::eDepthStencilAttachmentWrite);
            cast(cmd, face, map.size, map.vp, area, nullptr, 0, nullptr, distant, Layer::All, nullptr, &plants);
            transition(cmd, image.handle, range, Layout::eDepthStencilAttachmentOptimal, Layout::eShaderReadOnlyOptimal,
                       depthStages, Access::eDepthStencilAttachmentWrite, Stage::eFragmentShader, Access::eShaderSampledRead);
            stamp(mapIndex,0);
            return true;
        };
        const bool wide = sectors.active();
        update(sun,shadow,*shadow.view,0,wide ? sunHalf : 0.f,sunDrift,false,&sunStill);
        if (!wide) return rotated;
        // Girar todos no mesmo quadro somaria os picos. Só um quadro de espera, para um relógio acelerado não os parar.
        farWaited = rotated && !farWaited && !cut && !exact && sunFar[0].half > 0 && sunFar[1].half > 0;
        if (farWaited) return true;
        bool redone = false;
        // Um mapa largo por quadro; no primeiro e num corte, os dois.
        for (uint32_t i = 0; i < sunFar.size(); ++i) {
            const uint32_t k = (i+farTurn)%sunFar.size();
            const bool fresh = sunFar[k].half == 0;
            const auto [half,drift] = std::pair{sunFarHalf[k].x,sunFarHalf[k].y};
            if (update(sunFar[k],farShadow,*farFaces[k],k,half > 0 ? half : studio.exterior.view+drift,drift,true,
                       k == 0 ? &midStill : nullptr)) {
                redone = true;
                if (fresh || cut) continue;
                farTurn = k+1;
                break;
            }
        }
        return rotated || redone;
    }

    // Onde o tecido estava e onde está: a sombra dele sai de um lugar e entra no outro.
    void restless() {
        auto& [image,stale,cloth] = sunStill;
        stale.set |= cloth.set;
        cloth = {};
        const auto add = [&](const Bounds& b) { cloth.include(b,sun.vp,sun.size); };
        for (size_t i = 0; i < batches.size(); ++i) if (batches[i].motion == header.doors+3) add(bounds[i]);
        if (sectors.active()) sectors.eachWind(add);
        stale.set |= cloth.set;
    }

    // Refaz em `area` a cópia parada; vazia, o mapa todo.
    void castStill(vk::CommandBuffer cmd, const SunMap& map, const SunStill& still, vk::Rect2D area, bool full, bool distant,
                   SunPlants& plants) {
        const auto& image = still.image;
        transition(cmd, image.handle, image.range, full ? Layout::eUndefined : Layout::eTransferSrcOptimal,
                   Layout::eDepthStencilAttachmentOptimal, Stage::eTransfer, Access::eTransferRead,
                   depthStages, Access::eDepthStencilAttachmentRead | Access::eDepthStencilAttachmentWrite);
        cast(cmd, *image.view, map.size, map.vp, area, nullptr, 0, nullptr, distant, distant ? Layer::Fixed : Layer::Still,
             nullptr, &plants);
        transition(cmd, image.handle, image.range, Layout::eDepthStencilAttachmentOptimal, Layout::eTransferSrcOptimal,
                   depthStages, Access::eDepthStencilAttachmentWrite, Stage::eTransfer, Access::eTransferRead);
    }

    // Traz os quadrados velhos da cópia parada e desenha por cima o que se move.
    void castLive(vk::CommandBuffer cmd, const SunMap& map, SunStill& still, const Image& image, vk::ImageView face,
                  uint32_t layer, bool full, bool distant) {
        constexpr uint32_t side = SunTiles::side;
        const uint32_t w = map.size.width/side, h = map.size.height/side;
        std::array<vk::ImageCopy,side*side/2> rows;
        uint32_t count = 0;
        glm::uvec2 low(side), high(0);
        for (uint32_t y = 0; y < side; ++y)
            for (uint32_t x = 0; x < side; ++x) {
                if (!still.stale.set.test(y*side+x)) continue;
                const uint32_t from = x;
                while (x < side && still.stale.set.test(y*side+x)) ++x;
                const vk::Offset3D at{int32_t(from*w),int32_t(y*h),0};
                rows[count++] = vk::ImageCopy{{Aspect::eDepth,0,0,1},at,{Aspect::eDepth,0,layer,1},at,{(x-from)*w,h,1}};
                low = glm::min(low,{from,y});
                high = glm::max(high,{x,y+1});
            }
        still.stale = {};
        const vk::ImageSubresourceRange range{Aspect::eDepth,0,1,layer,1};
        transition(cmd, image.handle, range, full ? Layout::eUndefined : Layout::eShaderReadOnlyOptimal,
                   Layout::eTransferDstOptimal, Stage::eFragmentShader, Access::eShaderSampledRead,
                   Stage::eTransfer, Access::eTransferWrite);
        cmd.copyImage(still.image.handle,Layout::eTransferSrcOptimal,image.handle,Layout::eTransferDstOptimal,count,rows.data());
        transition(cmd, image.handle, range, Layout::eTransferDstOptimal, Layout::eDepthStencilAttachmentOptimal,
                   Stage::eTransfer, Access::eTransferWrite, depthStages,
                   Access::eDepthStencilAttachmentRead | Access::eDepthStencilAttachmentWrite);
        const vk::Rect2D area{{int32_t(low.x*w),int32_t(low.y*h)},{(high.x-low.x)*w,(high.y-low.y)*h}};
        cast(cmd, face, map.size, map.vp, area, nullptr, 0, nullptr, distant, distant ? Layer::Moving : Layer::Live);
        transition(cmd, image.handle, range, Layout::eDepthStencilAttachmentOptimal, Layout::eShaderReadOnlyOptimal,
                   depthStages, Access::eDepthStencilAttachmentWrite, Stage::eFragmentShader, Access::eShaderSampledRead);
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
    // Diz se alguma sombra mudou neste quadro.
    bool castFixed(vk::CommandBuffer cmd, const Room& room, glm::vec3 eye, const glm::mat4& viewProjection,
                   float dt, bool assign, bool cut, bool everywhere) {
        const auto wall = glm::perspective(glm::radians(90.f), 1.f, fixedNear, fixedFar);
        const auto placed = [&](int l) { return glm::vec4(glm::vec3(room.lights[l]),std::max(room.lightRadii[l],fixedNear)); };
        bool changed = false;
        auto draw = [&](size_t c, uint32_t selected) {
            changed = true;
            auto& cube = cubes[c];
            const auto center = glm::vec3(cube.place);
            const float close = cube.place.w;
            const auto projection = glm::perspective(glm::radians(90.f), 1.f, close, fixedFar);
            // Além do alcance da luz nada faz sombra que se veja.
            const auto within = glm::perspective(glm::radians(90.f), 1.f, close, std::clamp(cube.range,2.f*close,fixedFar));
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
                const auto lens = within * look;
                cast(cmd, *fixedFaces[layer], fixedSize, projection * look, {}, &light, nearest, &walls, false, Layer::All, &lens);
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
            if (cube.light < 0 || cube.drawn != 0x3f || cubeStrength[cube.light] == 1) continue;
            cubeStrength[cube.light] = std::min(1.f,cubeStrength[cube.light]+dt/.3f);
            changed = true;
        }
        return changed;
    }

    void reflectRoom(vk::CommandBuffer cmd, glm::vec3 center, glm::vec3 sky, bool indoors) {
        capture = {center,sky,0,indoors};
        while (capture.face < 6) reflectFace(cmd);
    }
    // Desenha a próxima face da captura em curso; a sexta a publica.
    void reflectFace(vk::CommandBuffer cmd) {
        const uint32_t i = capture.face++;
        transition(cmd, probeNext.handle, {Aspect::eColor,0,1,i,1}, Layout::eUndefined, Layout::eColorAttachmentOptimal,
                   Stage::eTransfer, Access::eTransferRead, Stage::eColorAttachmentOutput, Access::eColorAttachmentWrite);
        transition(cmd, probeDepth.handle, probeDepth.range, Layout::eUndefined, Layout::eDepthStencilAttachmentOptimal,
                   depthStages, Access::eDepthStencilAttachmentWrite, depthStages, Access::eDepthStencilAttachmentWrite);
        vk::RenderingAttachmentInfo depth{.imageView = *probeDepth.view, .imageLayout = Layout::eDepthStencilAttachmentOptimal,
            .loadOp = vk::AttachmentLoadOp::eClear, .storeOp = vk::AttachmentStoreOp::eDontCare,
            .clearValue = vk::ClearDepthStencilValue{1.f,0}};
        const auto& sky = capture.sky;
        vk::RenderingAttachmentInfo color{.imageView = *probeFaces[i], .imageLayout = Layout::eColorAttachmentOptimal,
            .loadOp = vk::AttachmentLoadOp::eClear, .storeOp = vk::AttachmentStoreOp::eStore,
            .clearValue = vk::ClearColorValue(sky.x,sky.y,sky.z,1.f)};
        light.gather(batches,bounds,capture.center,.025f,probeFar);
        viewport(cmd, probeSize);
        bindGeometry(cmd);
        cmd.beginRendering({.renderArea = {{0,0}, probeSize}, .layerCount = 1, .colorAttachmentCount = 1,
                            .pColorAttachments = &color, .pDepthAttachment = &depth});
        const auto vp = glm::perspective(glm::radians(90.f), 1.f, .025f, probeFar) *
                        glm::lookAt(capture.center, capture.center + cubeDirections[i], cubeUp[i]);
        const float texel = pixelSize(vp,probeSize.width,probeSize.height);
        cmd.pushConstants(*layout, vk::ShaderStageFlagBits::eVertex, 0, sizeof(vp), &vp);
        cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, pipelines[Pass::Probe]);
        drawVisible(cmd, vp, Pass::Probe, studio.distances.detail*texel, &light);
        if (sectors.active()) {
            // Menor que dois texels da sonda, não se vê no reflexo.
            sectors.cast(cmd,Frustum(vp),true,.08f,&light,false,{pipelines[Pass::Probe],pipelines[Pass::SolidProbe]},
                         Layer::All,texel,studio.distances.detail*texel);
            bindGeometry(cmd);
        }
        drawActors(cmd, vp, pipelines[Pass::ProbeActors], light);
        cmd.endRendering();
        if (capture.face < 6) return;
        probeCenter = capture.center;
        probeIndoors = capture.indoors;
        transition(cmd, probeNext.handle, probeNext.range, Layout::eColorAttachmentOptimal, Layout::eTransferSrcOptimal,
                   Stage::eColorAttachmentOutput, Access::eColorAttachmentWrite, Stage::eTransfer, Access::eTransferRead);
        transition(cmd, probe.handle, probe.range, Layout::eUndefined, Layout::eTransferDstOptimal,
                   Stage::eFragmentShader, Access::eShaderSampledRead, Stage::eTransfer, Access::eTransferWrite);
        constexpr vk::ImageSubresourceLayers faces{Aspect::eColor,0,0,6};
        cmd.copyImage(probeNext.handle,Layout::eTransferSrcOptimal,probe.handle,Layout::eTransferDstOptimal,
                      vk::ImageCopy{faces,{},faces,{},{probeSize.width,probeSize.height,1}});
        mipmaps(cmd, probe, probeSize, probe.range);
    }
    // Há carro ou gente em movimento perto o bastante para aparecer no reflexo.
    bool livelyAround(glm::vec3 eye) const {
        return std::ranges::any_of(studio.fleet,[&](const auto& piece) {
                   return piece.shown && piece.moved && piece.bounds.distance(eye) < probeFar; }) ||
               (worldMeshes[0] && std::ranges::any_of(worldMeshes[0]->parts,[&](const auto& part) {
                   return !part.own && part.bounds.distance(eye) < .5f*probeFar; }));
    }
    // Com a imagem menor que a saída, o viés negativo mantém o detalhe das texturas para a reconstrução.
    void createSurfaceSampler(const GPU& gpu, float bias) {
        surfaceSampler = gpu.device->createSamplerUnique({.magFilter = vk::Filter::eLinear, .minFilter = vk::Filter::eLinear,
            .mipmapMode = vk::SamplerMipmapMode::eLinear, .mipLodBias = bias, .anisotropyEnable = gpu.anisotropy,
            .maxAnisotropy = std::min(8.f, gpu.properties.limits.maxSamplerAnisotropy), .maxLod = vk::LodClampNone});
    }
    void load(const GPU& gpu, Room& room, EditMesh* edit, const char* path, const std::function<void()>& pump = {});
    void compile(const GPU& gpu, Format output, const std::function<void()>& pump = {});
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

struct RoomPackageLayout {
    std::size_t mesh, maps;
    std::uint32_t streamed;
    std::size_t thumbnails;
    glm::uvec3 grid;
    std::size_t volumeOffset, panorama, total, pagesOffset;
};

inline RoomPackageLayout readRoomPackagePrefix(std::istream& file, std::streamoff bytes, Header& header, Room& room,
                                               std::vector<Batch>& batches, std::vector<LightVolume>& volumes) {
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
    const size_t maps = header.resident * chainBytes(header.side,header.side);
    const auto streamed = header.layers - header.resident;
    const size_t thumbnails = streamed * TextureStream::smallBytes;
    const auto grid = header.grid * glm::uvec3(1,1,24);
    const size_t volumeOffset = mesh + 2*(maps + thumbnails);
    const size_t panorama = volumeOffset + size_t(grid.x)*grid.y*grid.z*4;
    const size_t total = panorama + 3 * chainBytes(valleySize.width,valleySize.height);
    vg10::Points cluePoints;
    const size_t collision = sizeof(cluePoints) + sizeof(room.stairs) + header.zones * sizeof(Zone) +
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
    if (!file.read(reinterpret_cast<char*>(cluePoints.data()), sizeof(cluePoints)) ||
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
    vg10::layout(room);
    vg10::readClues(room,cluePoints);
    readNavigation(file,room,header,volumes,navigationBytes);
    room.hasNavigation = true;
    return {mesh,maps,streamed,thumbnails,grid,volumeOffset,panorama,total,pagesOffset};
}

inline void Scene::load(const GPU& gpu, Room& room, EditMesh* edit, const char* path, const std::function<void()>& pump) {
    base = packagesDir();
    fs::path package = path ? fs::path(path) : base / "casa.vig";
    std::ifstream file(package, std::ios::binary | std::ios::ate);
    auto bytes = file.tellg();
    file.seekg(0);
    const auto [mesh,maps,streamed,thumbnails,grid,volumeOffset,panorama,total,pagesOffset] =
        readRoomPackagePrefix(file,bytes,header,room,batches,volumes);
    bounds.resize(header.batches);
    const vk::Extent2D tile{header.side, header.side}, small = TextureStream::smallSize;
    sectors.open(fs::path(package).replace_extension(".sectors"),uint64_t(bytes));
    if (pump) pump();
    camera.status.resize(header.batches);
    camera.level.resize(header.batches);
    camera.walls.reserve(std::ranges::count_if(batches, [](const Batch& b) { return b.flags & Batch::Occludes; }));
    light.walls.reserve(camera.walls.capacity());
    std::vector<MeshSource> sources;
    sources.reserve(batches.size());
    uint32_t end = 0;
    for (size_t i = 0; i < batches.size(); ++i) {
        auto& b = batches[i];
        if (b.end <= end || b.end % 3 || (b.motion > header.doors+3 && (!b.rigged() || b.motion >= rigSlot+rigSlots)) ||
            b.layer >= header.layers)
            throw std::runtime_error("Lote inválido");
        // O vento desloca cada vértice: menos vértices mudariam a dobra do tecido.
        sources.push_back({{end,b.end-end},b.glass() || b.motion == header.doors+3});
        end = b.end;
        bounds[i] = {b.center,b.reach()};
    }
    if (end != header.opaqueIndices) throw std::runtime_error("Lotes incompletos");

    Buffer staging{MemoryKind::Upload};
    // As malhas têm múltiplos de 4 bytes; os blocos BC7 exigem deslocamentos múltiplos de 16.
    const size_t start = (16 - mesh%16) % 16;
    // Memória com cache: a malha também é lida aqui.
    staging.create(gpu, start + total, vk::BufferUsageFlagBits::eTransferSrc,
                   VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);
    constexpr size_t block = 8 << 20;
    for (size_t offset = 0; offset < total; offset += block) {
        if (pump) pump();
        if (!file.read(static_cast<char*>(staging.mapped) + start + offset, std::min<size_t>(block,total-offset)))
            throw std::runtime_error("Falha lendo a casa");
    }
    auto* points = reinterpret_cast<const Vertex*>(static_cast<const char*>(staging.mapped) + start);
    auto* indices = reinterpret_cast<const uint32_t*>(points + header.vertices);
    rigLow.fill(glm::vec3(FLT_MAX));
    rigHigh.fill(glm::vec3(-FLT_MAX));
    for (const Vertex& v : std::span(points,header.vertices))
        if (const uint32_t slot = (v.night >> 24)-rigSlot; slot < maxRig) {
            rigLow[slot] = glm::min(rigLow[slot],v.position);
            rigHigh[slot] = glm::max(rigHigh[slot],v.position);
        }
    // Os níveis reduzidos só reutilizam índices da malha original. Basta um vértice de folha
    // (surface_families.slang) ou de outro atlas para manter o lote inteiro no shader geral.
    opaqueAtlas.resize(batches.size());
    for (size_t i = 0; i < batches.size(); ++i) {
        const auto [first,count] = sources[i].range;
        opaqueAtlas[i] = !batches[i].glass() && std::all_of(indices+first,indices+first+count,[&](uint32_t index) {
            if (index >= header.vertices) throw std::runtime_error("Índice de vértice inválido no lote");
            const auto& v = points[index];
            return (v.day >> 24) != 10 && v.layer <= atlasLayerLimit-1;
        });
    }
    auto reduced = simplify({points,header.vertices},{indices,header.indices},sources);
    if (pump) pump();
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
        studio.load(room,batches,sectors,package.replace_extension(".studio"));
        checkLight(studio.grid,studio.volumes,studio.fields);
        if (!studio.volumes.empty()) volumes = studio.volumes;
        uploadModels(gpu);
    }
    if (pump) pump();
    check(vmaFlushAllocation(staging.allocator, staging.memory, 0, start + total));
    geometry.create(gpu, mesh + simplerBytes, vk::BufferUsageFlagBits::eTransferDst |
                    vk::BufferUsageFlagBits::eVertexBuffer | vk::BufferUsageFlagBits::eIndexBuffer);
    const auto usage = Usage::eSampled | Usage::eTransferDst;
    const uint32_t mips = std::bit_width(header.side);
    // Camadas que o `.studio` acrescenta ou troca sobre o atlas do pacote.
    const auto extra = std::exchange(studio.textures,nullptr);
    AtlasPatch patch{header.layers};
    if (extra) patch = parseAtlas([&](uint64_t at, void* out, uint64_t bytes) { return extra->read(at,out,bytes); },
                                  extra->size(),header.layers);
    // Na autoria surgem camadas com a cena aberta: reserva vagas e miniaturas para elas.
    const uint32_t under = std::max(header.layers,patch.total) - header.resident;
    const uint32_t thumbs = edit ? std::min((under+63)/32*32,atlasLayerLimit-header.resident) : under;
    if (thumbs > gpu.properties.limits.maxImageArrayLayers)
        throw std::runtime_error("A placa não aceita as " + std::to_string(thumbs) + " camadas do atlas");
    stream.slots.assign(TextureStream::capacity(gpu,edit ? std::max(under,TextureStream::least) : under),0);
    const uint32_t slots = header.resident + uint32_t(stream.slots.size());
    albedo.create(gpu, tile, Format::eBc7SrgbBlock, usage, mips, slots);
    normals.create(gpu, tile, Format::eBc7UnormBlock, usage, mips, slots);
    TextureStream::createSmall(gpu,smallColor,smallNormal,thumbs);
    valley.create(gpu, valleySize, Format::eBc7SrgbBlock, usage, std::bit_width(valleySize.width), 3);
    // O `.studio` pode trazer outra grade; a do arquivo continua valendo para ler casa.vig.
    const bool regrid = studio.grid != glm::uvec3(0) && studio.grid != header.grid;
    if (regrid) header.grid = studio.grid;
    createLightImages(gpu);
    shadow.create(gpu, shadowSize, depthFormat, Usage::eDepthStencilAttachment | Usage::eSampled | Usage::eTransferDst);
    sunStill.image.create(gpu, shadowSize, depthFormat, Usage::eDepthStencilAttachment | Usage::eTransferSrc);
    lampShadow.create(gpu, lampSize, depthFormat, Usage::eDepthStencilAttachment | Usage::eSampled, 1, 6, true);
    // Casas em setores entram e saem com a cena aberta: reserva como o editor, para as luzes que surgirem.
    cubes.resize(edit || !room.motionSlots.empty() ? cubeLimit : std::clamp(room.lights.size(),size_t(1),cubeLimit));
    fixedFaces.resize(6 * cubes.size());
    fixedShadow.create(gpu, fixedSize, depthFormat, Usage::eDepthStencilAttachment | Usage::eSampled, 1, uint32_t(fixedFaces.size()), true);
    for (uint32_t i = 0; i < fixedFaces.size(); ++i)
        fixedFaces[i] = gpu.device->createImageViewUnique({.image = fixedShadow.handle,
            .viewType = vk::ImageViewType::e2D, .format = depthFormat, .subresourceRange = {Aspect::eDepth,0,1,i,1}});
    createFarShadow(gpu);
    probe.create(gpu, probeSize, hdrFormat, usage | Usage::eTransferSrc, std::bit_width(probeSize.width), 6, true);
    probeNext.create(gpu, probeSize, hdrFormat, Usage::eTransferSrc | Usage::eColorAttachment, 1, 6);
    probeDepth.create(gpu, probeSize, depthFormat, Usage::eDepthStencilAttachment);
    exposure.create(gpu, sizeof(float), vk::BufferUsageFlagBits::eStorageBuffer);
    for (uint32_t i = 0; i < lampFaces.size(); ++i) {
        lampFaces[i] = gpu.device->createImageViewUnique({.image = lampShadow.handle,
            .viewType = vk::ImageViewType::e2D, .format = depthFormat, .subresourceRange = {Aspect::eDepth,0,1,i,1}});
        probeFaces[i] = gpu.device->createImageViewUnique({.image = probeNext.handle,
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

    highTextures.open(gpu,package,uint64_t(bytes),header.layers);
    stream.open(gpu,std::make_shared<AtlasSource>(std::move(file),pagesOffset,streamed*TextureStream::pairBytes),
                header.resident,header.layers);
    if (room.heightGrid) stream.regions(room.heightGrid->soilRows());
    auto cmd = gpu.allocate();
    cmd.begin({.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
    highTextures.initialize(cmd);
    stream.publish(cmd); // Os passes de sombra leem a tabela antes do primeiro pedido de página.
    for (const Image* image : {&smallColor,&smallNormal})
        transition(cmd,image->handle,image->range,Layout::eUndefined,Layout::eShaderReadOnlyOptimal,
                   Stage::eNone,{},Stage::eFragmentShader,Access::eShaderSampledRead);
    cmd.copyBuffer(staging.handle, geometry.handle, vk::BufferCopy{start, 0, mesh});
    if (simplerBytes) cmd.copyBuffer(simpler.handle, geometry.handle, vk::BufferCopy{0, mesh, simplerBytes});
    for (const Image* atlas : {&albedo,&normals}) {
        auto empty = atlas->range;
        empty.baseArrayLayer = header.resident;
        empty.layerCount = uint32_t(stream.slots.size());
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
    if (regrid) clearIrradiance(cmd);
    else {
        transition(cmd, irradiance.handle, irradiance.range, Layout::eUndefined, Layout::eTransferDstOptimal,
                   Stage::eNone, {}, Stage::eTransfer, Access::eTransferWrite);
        vk::BufferImageCopy volume{.bufferOffset = start + volumeOffset, .imageSubresource = {Aspect::eColor,0,0,1},
                                   .imageExtent = {grid.x,grid.y,grid.z}};
        cmd.copyBufferToImage(staging.handle, irradiance.handle, Layout::eTransferDstOptimal, volume);
        transition(cmd, irradiance.handle, irradiance.range, Layout::eTransferDstOptimal, Layout::eShaderReadOnlyOptimal,
                   Stage::eTransfer, Access::eTransferWrite, Stage::eVertexShader, Access::eShaderSampledRead);
    }
    clearBounce(cmd,Layout::eUndefined);
    const auto houseLight = writeFields(gpu,cmd,studio.fields);
    vk::MemoryBarrier2 vertices{.srcStageMask = Stage::eTransfer, .srcAccessMask = Access::eTransferWrite,
        .dstStageMask = Stage::eVertexInput, .dstAccessMask = Access::eIndexRead | Access::eVertexAttributeRead};
    cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &vertices});
    cmd.end();
    gpu.queue.submit(vk::SubmitInfo{.commandBufferCount = 1, .pCommandBuffers = &cmd});
    gpu.queue.waitIdle();
    gpu.device->freeCommandBuffers(*gpu.pool, cmd);
    studio.fields = {};
    if (extra) {
        (void)stream.patch(gpu,patch,extra,albedo,normals,smallColor,smallNormal); // Já no tamanho final.
        highTextures.replace(gpu,patch,extra);
    }
    sectors.editable = edit != nullptr;
    sectors.limit(gpu,studio.exterior);
}
}
