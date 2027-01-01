#include "renderer.hpp"
#include "pipeline.hpp"
#include "climate_sky.hpp"
#include "weather_cover.hpp"
#include "../world/weather_exposure.hpp"
#include "../diagnostics/profile.hpp"
#include "../diagnostics/trace.hpp"
#include "../actors/actors.hpp"
#include "../physics/rubble.hpp"
#include "bloom.hpp"
#include "defocus.hpp"
#include "deform.hpp"
#include "../world/city.hpp"
#include "../world/world_delta.hpp"
#include "fog.hpp"
#include "rays.hpp"
#include "upscale.hpp"
#include <glm/gtc/packing.hpp>
#include <glm/gtc/quaternion.hpp>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <imgui.h>
#include <backends/imgui_impl_vulkan.h>
#include <array>
#include <cstdio>
#include <map>

namespace venn {
namespace {
using glm::vec3;
#include "../../scene/daylight.slang"
vec3 sunFor(const Room& room, const Header& header, int period) {
    return sunDirection(room.hour,period,header.sun[2]);
}
constexpr vk::ImageSubresourceRange colorRange{Aspect::eColor, 0, 1, 0, 1};
constexpr auto render = Stage::eColorAttachmentOutput;
constexpr auto write = Access::eColorAttachmentWrite;
constexpr auto sampled = Layout::eShaderReadOnlyOptimal;
constexpr uint32_t stamps = 5;

float halton(uint32_t i, uint32_t base) {
    float step = 1, value = 0;
    for (; i; i /= base) {
        step /= float(base);
        value += step*float(i%base);
    }
    return value;
}

float gust(float t, float rain) {
    return (.16f + .84f*rain) * (.55f*std::sin(1.61f*t) +
        .29f*std::sin(2.73f*t + .7f) + .16f*std::sin(.59f*t - .42f));
}

void readable(vk::CommandBuffer cmd, const Image& image, vk::PipelineStageFlags2 readers = Stage::eFragmentShader) {
    const bool depth = image.range.aspectMask == Aspect::eDepth;
    transition(cmd, image.handle, image.range,
               depth ? Layout::eDepthStencilAttachmentOptimal : Layout::eColorAttachmentOptimal,
               sampled, depth ? depthStages : render, depth ? Access::eDepthStencilAttachmentWrite : write,
               readers, Access::eShaderSampledRead);
}

vk::RenderingAttachmentInfo colorTarget(vk::CommandBuffer cmd, const Image& image, bool clear = false) {
    transition(cmd, image.handle, image.range, Layout::eUndefined, Layout::eColorAttachmentOptimal,
               Stage::eFragmentShader, Access::eShaderSampledRead, render, write);
    return {.imageView = *image.view, .imageLayout = Layout::eColorAttachmentOptimal,
            .loadOp = clear ? vk::AttachmentLoadOp::eClear : vk::AttachmentLoadOp::eDontCare,
            .storeOp = vk::AttachmentStoreOp::eStore};
}

// Os uniforms de movimento são indexados pelo byte do vértice. Com casas em setores, cada pose lógica (portas e os
// dois objetos) vai ao slot estável dela.
decltype(View::motion) slotted(const Room& room, const decltype(View::motion)& logical) {
    if (room.motionSlots.empty()) return logical;
    decltype(View::motion) out;
    out.fill({1,0,0,0});
    for (size_t i = 0; i < std::min(room.motionSlots.size(),logical.size()); ++i)
        if (const uint32_t slot = room.motionSlots[i]; slot && slot < windSlot) out[slot-1] = logical[i];
    return out;
}

constexpr int centreSide = 5; // A mediana de alguns pixels ignora um fio de cabelo ou uma fresta.

// Copia a profundidade no meio da vista; `depth` entra e sai legível.
void measure(const GPU& gpu, vk::CommandBuffer cmd, const Image& depth, vk::Extent2D size, std::unique_ptr<Buffer>& out) {
    if (!out) {
        out = std::make_unique<Buffer>();
        out->create(gpu, centreSide*centreSide*sizeof(float), vk::BufferUsageFlagBits::eTransferDst,
                    VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);
    }
    constexpr auto readers = Stage::eFragmentShader | Stage::eComputeShader;
    transition(cmd, depth.handle, depth.range, sampled, Layout::eTransferSrcOptimal,
               readers, {}, Stage::eTransfer, Access::eTransferRead);
    vk::BufferImageCopy region{.imageSubresource = {Aspect::eDepth,0,0,1},
        .imageOffset = {int(size.width-centreSide)/2,int(size.height-centreSide)/2,0}, .imageExtent = {centreSide,centreSide,1}};
    cmd.copyImageToBuffer(depth.handle, Layout::eTransferSrcOptimal, out->handle, region);
    vk::MemoryBarrier2 host{.srcStageMask = Stage::eTransfer, .srcAccessMask = Access::eTransferWrite,
        .dstStageMask = Stage::eHost, .dstAccessMask = Access::eHostRead};
    cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &host});
    transition(cmd, depth.handle, depth.range, Layout::eTransferSrcOptimal, sampled,
               Stage::eTransfer, {}, readers, Access::eShaderSampledRead);
}

DebugVertex* segment(DebugVertex* out, vec3 a, vec3 b, vec3 color) {
    *out++ = {a,color};
    *out++ = {b,color};
    return out;
}

DebugVertex* wireBox(DebugVertex* out, vec3 center, vec3 x, vec3 y, vec3 z, vec3 color) {
    vec3 corners[8];
    for (unsigned i = 0; i < 8; ++i)
        corners[i] = center + (i & 1 ? x : -x) + (i & 2 ? y : -y) + (i & 4 ? z : -z);
    for (unsigned i = 0; i < 8; ++i)
        for (unsigned axis : {1u,2u,4u})
            if (!(i & axis)) out = segment(out,corners[i],corners[i|axis],color);
    return out;
}

constexpr uint32_t effectStamps = EffectCount+1, shadowStamps = effectStamps+2*ShadowTrace::maps;

struct Frame {
    vk::CommandBuffer cmd;
    vk::UniqueSemaphore acquired;
    vk::UniqueFence submitted;
    Deform::Target characters;
    WorldMesh debris{MemoryKind::Destruction};
    vk::UniqueQueryPool timestamps;
    ShadowTrace shadowTrace;
    Buffer uniforms{MemoryKind::Upload}, lights{MemoryKind::Upload}, plants{MemoryKind::Upload};
    std::unique_ptr<Buffer> weatherCover;
    size_t weatherCoverCapacity = 0;
    uint64_t weatherCoverVersion = 0;
    vk::DescriptorSet set;
    Image beam{MemoryKind::Shadows};
    Image depth, radiance, surfaces, pigments, lit, history;
    Image motion; // Só com DLSS.
    Bloom bloom;
    Fog::Target fog;
    Defocus::Target defocus;
    std::unique_ptr<Buffer> centre; // Profundidade no meio da vista, para a CPU.
    bool measured = false;
    bool detailed = false; // Marcas gravadas por passe neste quadro; a leitura espera exatamente essas.
    std::unique_ptr<Buffer> wires;
    size_t wireCapacity = 0;
    bool used = false, beamReady = false;
    glm::mat4 cachedBeam{0.f};
    double beamTime = -1;

    void createBuffers(const GPU& gpu) {
        constexpr auto written = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
        uniforms.create(gpu, sizeof(Uniforms), vk::BufferUsageFlagBits::eUniformBuffer, written);
        lights.create(gpu, ScreenLights::bytes, vk::BufferUsageFlagBits::eStorageBuffer, written);
        plants.create(gpu, (plantLimit+plantCastLimit)*sizeof(Studio::Transform), vk::BufferUsageFlagBits::eStorageBuffer, written);
        weatherCover = std::make_unique<Buffer>(MemoryKind::Upload);
        weatherCoverCapacity = sizeof(uint32_t);
        weatherCover->create(gpu, weatherCoverCapacity, vk::BufferUsageFlagBits::eStorageBuffer, written);
    }

    void uploadWeatherCover(const GPU& gpu, std::span<const uint32_t> words, uint64_t version) {
        if (words.empty() || version == weatherCoverVersion) return;
        const size_t bytes = words.size_bytes();
        if (bytes > weatherCoverCapacity) {
            weatherCoverCapacity = std::max(bytes, 2 * weatherCoverCapacity);
            auto next = std::make_unique<Buffer>(MemoryKind::Upload);
            next->create(gpu, weatherCoverCapacity, vk::BufferUsageFlagBits::eStorageBuffer,
                         VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);
            weatherCover = std::move(next);
            vk::DescriptorBufferInfo buffer{weatherCover->handle, 0, VK_WHOLE_SIZE};
            vk::WriteDescriptorSet write{.dstSet = set, .dstBinding = weatherCoverBinding, .descriptorCount = 1,
                .descriptorType = vk::DescriptorType::eStorageBuffer, .pBufferInfo = &buffer};
            gpu.device->updateDescriptorSets(write, {});
        }
        std::memcpy(weatherCover->mapped, words.data(), bytes);
        check(vmaFlushAllocation(weatherCover->allocator, weatherCover->memory, 0, bytes));
        weatherCoverVersion = version;
    }

    void resize(const GPU& gpu, vk::Extent2D extent, vk::Extent2D output, bool reconstruct) {
        constexpr auto usage = Usage::eColorAttachment | Usage::eSampled;
        depth.create(gpu, extent, depthFormat, Usage::eDepthStencilAttachment | Usage::eSampled | Usage::eTransferSrc);
        radiance.create(gpu, extent, hdrFormat, usage);
        surfaces.create(gpu, extent, materialFormat, usage);
        pigments.create(gpu, extent, materialFormat, usage);
        lit.create(gpu, extent, hdrFormat, usage);
        history.create(gpu, output, historyFormat, reconstruct ? usage | Usage::eStorage | Usage::eTransferDst : usage);
        if (reconstruct) motion.create(gpu, extent, Format::eR16G16Sfloat, usage);
        else motion.reset();
        bloom.resize(gpu, extent);
        defocus.reset();
    }

    void describe(const GPU& gpu, const Scene& scene, const Deform* deform, const Image& previous,
                  const ClimateSky* climate) const {
        const vk::DescriptorImageInfo images[] = {
            {*scene.surfaceSampler, *scene.albedo.view, sampled},
            {*scene.surfaceSampler, *scene.normals.view, sampled},
            {*scene.depthSampler, *scene.shadow.view, sampled},
            {*scene.depthSampler, *scene.lampShadow.view, sampled},
            {*scene.depthSampler, *beam.view, sampled},
            {*scene.linearSampler, *radiance.view, sampled},
            {*scene.pointSampler, *surfaces.view, sampled},
            {*scene.pointSampler, *pigments.view, sampled},
            {*scene.pointSampler, *depth.view, sampled},
            {*scene.pointSampler, *lit.view, sampled},
            {*scene.linearSampler, *previous.view, sampled},
            {*scene.probeSampler, *scene.probe.view, sampled},
            {*scene.pointSampler, *scene.shadow.view, sampled},
            {*scene.pointSampler, *scene.lampShadow.view, sampled},
            {*scene.pointSampler, *beam.view, sampled}};
        static_assert(std::size(images) == textureCount);
        vk::DescriptorBufferInfo buffer{uniforms.handle, 0, sizeof(Uniforms)};
        vk::DescriptorBufferInfo exposure{scene.exposure.handle, 0, sizeof(float)};
        vk::DescriptorImageInfo irradiance{*scene.linearSampler, *scene.irradiance.view, sampled};
        vk::DescriptorImageInfo valley{*scene.surfaceSampler, *scene.valley.view, sampled};
        vk::DescriptorImageInfo climateImages[] = {
            climate ? vk::DescriptorImageInfo{*climate->sampler, *climate->sky.view, sampled} : valley,
            climate ? vk::DescriptorImageInfo{*climate->sampler, *climate->hdr.view, sampled} : valley};
        vk::DescriptorImageInfo smallColor{*scene.surfaceSampler, *scene.smallColor.view, sampled};
        vk::DescriptorImageInfo smallNormal{*scene.surfaceSampler, *scene.smallNormal.view, sampled};
        vk::DescriptorImageInfo models[] = {
            {*scene.surfaceSampler,scene.modelColor.handle ? *scene.modelColor.view : *scene.smallColor.view,sampled},
            {*scene.surfaceSampler,scene.modelNormal.handle ? *scene.modelNormal.view : *scene.smallNormal.view,sampled}};
        const bool dressed = deform && deform->color;
        vk::DescriptorImageInfo cast[] = {
            {*scene.surfaceSampler,dressed ? *deform->color->view : *scene.smallColor.view,sampled},
            {*scene.surfaceSampler,dressed ? *deform->normal->view : *scene.smallNormal.view,sampled}};
        vk::DescriptorImageInfo volume[] = {{*scene.probeSampler, *fog.air.view, Layout::eGeneral},
                                            {*scene.probeSampler, *fog.light.view, Layout::eGeneral},
                                            {*scene.pointSampler, *fog.opaque.view, sampled}};
        vk::DescriptorImageInfo bloomImage{*scene.linearSampler, bloom.view(), sampled};
        vk::DescriptorImageInfo fixedImage{*scene.depthSampler, *scene.fixedShadow.view, sampled};
        vk::DescriptorImageInfo bounce[] = {{*scene.linearSampler, *scene.bounce[0].view, sampled},
                                            {*scene.linearSampler, *scene.bounce[1].view, sampled}};
        vk::DescriptorBufferInfo lists[] = {{lights.handle, 0, ScreenLights::lightBytes},
                                            {lights.handle, ScreenLights::lightBytes, VK_WHOLE_SIZE}};
        vk::DescriptorImageInfo farImage{*scene.depthSampler, *scene.farShadow.view, sampled};
        vk::DescriptorBufferInfo poses{plants.handle, 0, VK_WHOLE_SIZE};
        vk::DescriptorBufferInfo materials{scene.stream.table.handle,0,VK_WHOLE_SIZE};
        vk::DescriptorBufferInfo cover{weatherCover->handle,0,VK_WHOLE_SIZE};
        vk::DescriptorImageInfo high[4];
        for (size_t t = 0; t < 2; ++t) {
            const auto& color = scene.highTextures.color(t);
            const auto& normal = scene.highTextures.normal(t);
            high[2*t] = {*scene.surfaceSampler,color.handle ? *color.view : *scene.smallColor.view,sampled};
            high[2*t+1] = {*scene.surfaceSampler,normal.handle ? *normal.view : *scene.smallNormal.view,sampled};
        }
        vk::WriteDescriptorSet writes[] = {
            {.dstSet = set, .descriptorCount = textureCount,
             .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = images},
            {.dstSet = set, .dstBinding = textureCount, .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eUniformBuffer, .pBufferInfo = &buffer},
            {.dstSet = set, .dstBinding = textureCount+1, .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eStorageBuffer, .pBufferInfo = &exposure},
            {.dstSet = set, .dstBinding = textureCount+2, .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = &irradiance},
            {.dstSet = set, .dstBinding = textureCount+3, .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = &valley},
            {.dstSet = set, .dstBinding = textureCount+4, .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = &smallColor},
            {.dstSet = set, .dstBinding = textureCount+5, .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = &smallNormal},
            {.dstSet = set, .dstBinding = textureCount+6, .descriptorCount = 2,
             .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = models},
            {.dstSet = set, .dstBinding = textureCount+8, .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = &bloomImage},
            {.dstSet = set, .dstBinding = textureCount+9, .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = &fixedImage},
            {.dstSet = set, .dstBinding = textureCount+10, .descriptorCount = 2,
             .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = bounce},
            {.dstSet = set, .dstBinding = textureCount+12, .descriptorCount = 2,
             .descriptorType = vk::DescriptorType::eStorageBuffer, .pBufferInfo = lists},
            {.dstSet = set, .dstBinding = textureCount+14, .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = &farImage},
            {.dstSet = set, .dstBinding = textureCount+15, .descriptorCount = 2,
             .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = cast},
            {.dstSet = set, .dstBinding = textureCount+17, .descriptorCount = 3,
             .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = volume},
            {.dstSet = set, .dstBinding = textureCount+20, .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eStorageBuffer, .pBufferInfo = &poses},
            {.dstSet = set, .dstBinding = textureCount+21, .descriptorCount = 4,
             .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = high},
            {.dstSet = set, .dstBinding = textureCount+25, .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eStorageBuffer, .pBufferInfo = &materials},
            {.dstSet = set, .dstBinding = textureCount+26, .descriptorCount = 2,
             .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = climateImages},
            {.dstSet = set, .dstBinding = weatherCoverBinding, .descriptorCount = 1,
             .descriptorType = vk::DescriptorType::eStorageBuffer, .pBufferInfo = &cover}};
        gpu.device->updateDescriptorSets(writes, {});
    }
};
struct Surface {
    vk::Image image;
    vk::UniqueImageView view;
    // O semáforo de apresentação só retorna ao adquirir a mesma imagem.
    vk::UniqueSemaphore rendered;
};

// Compara o que o chamador anota com a passada anterior; o que não mudou não é copiado.
struct Watch {
    std::vector<std::byte> bytes;
    size_t at = 0;
    bool changed = false;
    void put(const void* data, size_t size) {
        if (!size) return;
        if (at+size > bytes.size()) {
            bytes.resize(at+size);
            changed = true;
        }
        if (std::memcmp(bytes.data()+at,data,size) != 0) {
            std::memcpy(bytes.data()+at,data,size);
            changed = true;
        }
        at += size;
    }
    template<class T> void put(const T& value) { put(&value,sizeof(T)); }
    template<class T> void put(std::span<const T> values) { put(values.data(),values.size_bytes()); }
    // Fecha a passada e diz se algo mudou.
    bool take() {
        if (at != bytes.size()) {
            bytes.resize(at);
            changed = true;
        }
        at = 0;
        return std::exchange(changed,false);
    }
};

// Cena real renderizada fora da swapchain para a vigilância (prévia/monitor).
struct Feed {
    bool ready = false, submitted = false;
    vk::Extent2D extent{};
    Frame frame;
    Image color;
    Buffer readback;
    vk::UniqueDescriptorPool descriptors;
};

// Textura RGBA8 reutilizável exibida pelo ImGui como ImTextureID.
struct FeedTexture {
    Image image{MemoryKind::Interface};
    vk::DescriptorSet set{};
    vk::Extent2D extent{};
    std::unique_ptr<Buffer> pending; // Pixels à espera do próximo quadro.
};
}

struct Renderer::State {
    SDL_Window* window;
    std::shared_ptr<GPU> device;
    GPU& gpu;
    Upscaler upscaler{gpu};
    // A referência de Exploration continua válida quando só o pacote gráfico muda.
    Room packageRoom;
    std::shared_ptr<Room> residence;
    Room& currentRoom() { return residence ? *residence : packageRoom; }
    const Room& currentRoom() const { return residence ? *residence : packageRoom; }
    void publishFracture(std::vector<uint32_t>& hidden, std::vector<SectorLot>& concealed,
                         std::shared_ptr<WorldMesh> next) noexcept;
    std::unique_ptr<Scene> active = std::make_unique<Scene>();
    std::optional<ClimateSky> climate;
    WeatherCover weatherCover;
    // Cada página só é guardada na primeira passagem, mesmo que o pincel volte pelo mesmo caminho.
    struct BrushPage {
        uint32_t width, depth;
        std::vector<float> heights;
        std::vector<HeightGrid::Paint> paint;
    };
    std::map<std::pair<uint32_t,uint32_t>,BrushPage> brushPages;
    std::vector<float> brushBefore;
    const bool shadowTracing = shadowTraceEnabled();
    bool profiling = shadowTracing, detailing = false;
#ifdef VIGILIA_DEVELOPMENT
    fs::file_time_type packageTime;
#endif
    EditMesh* edit;
    const Actors* actors;
    const Rubble* rubble{};
    std::vector<uint32_t> fractured;
    std::vector<SectorLot> lots; // Fratura em casas de setor; aplicada antes do próximo quadro.
    bool lotsChanged = false;
    std::array<Frame, 2> frames;
    vk::UniqueSwapchainKHR chain;
    std::array<Image, 2> offscreen; // Sem superfície, substitui a swapchain: um alvo por quadro em voo.
    std::vector<Surface> targets;
    vk::SurfaceFormatKHR format;
    vk::PresentModeKHR mode = vk::PresentModeKHR::eFifo, unlocked = vk::PresentModeKHR::eFifo;
    vk::Extent2D extent{}, windowSize{};
    vk::Extent2D inner{}; // Tamanho em que a cena é desenhada; igual a extent sem DLSS.
    vk::Extent2D shown{}; // Saída da cena: a janela, ou a área que o editor mostra numa imagem.
    Upscale upscale = Upscale::Off, requested = Upscale::Off; // Pedido ao DLSS; `upscale` cai se o SDK não puder.
    bool framed = false; // A cena vai para `screen` e o ImGui a mostra.
    Image screen;
    Image mirrorDepth; // Só existe depois do primeiro espelho com corpo à vista.
    vk::DescriptorSet sceneSet{}; // Quinto conjunto do pool da interface, apontando para `screen`.
    bool edited = false; // A geometria mudou neste quadro.
    uint32_t serial = 0;
    bool readback, rebuild = true, gui = false;
    bool historyReady = false;
    uint64_t lastFrame = 0;
    View previous{};
    // Último movimento das palhetas: depois que param, a água volta.
    struct Wipers { float at = 0, direction = 1; double moved = -1e9; } wipers;
    double probeTime = -1;
    uint32_t probePending{}; // ProbeCause: o que mudou depois da última captura da sonda.
    Watch probeInputs;       // O que a sonda lê, como estava no último quadro.
    struct { glm::vec3 diffuse{0.f}; uint64_t at{}; } probeSky; // Difusa e tempo de apresentação da última captura principal; o relógio do mundo pode parar.
    // Corpos e escombros que as sombras já viram, e o olho de onde os viram.
    struct { Watch bodies, rubble; glm::vec3 eye{FLT_MAX}; int settle{}; } stirred;
    float outdoors = 1; // Zero dentro de um cômodo; muda aos poucos na porta.
    // Luzes e acabamento no último reflexo do editor.
    struct { std::vector<glm::vec4> lights, colors, cones; FinishData finish; } probed;
    glm::vec3 streamedFrom{FLT_MAX}; // De onde os setores foram pedidos no quadro anterior.
    double packageMs{}, pipelinesMs{};
    // Luz indireta conforme cada casa está agora: o último estado pedido e a troca entre os dois campos.
    struct Reaction {
        struct House {
            std::unique_ptr<Bounce> solver; // Só perto da vista.
            Bounce::Scene reference;
            std::vector<Bounce::Lamp> lamps, lit;
            std::vector<Body> leaves, posed;
            glm::vec3 daylight{};
            std::array<glm::vec3,3> suns{};
            bool stale = true;              // Os corpos mudaram desde o último pedido.
            Bounce::Field field;            // Último resultado, para igualar as duas imagens.
            uint32_t version = 0;
            std::array<uint32_t,2> written{};
            std::array<glm::vec2,2> least{};
        };
        std::vector<House> houses;          // Uma por volume do pacote.
        std::array<glm::vec3,3> suns{};
        std::vector<Body> bodies;
        std::vector<uint8_t> removed;
        std::vector<NavSlab> slabs;
        int shown = 0;
        float blend = 1;
        bool ready = false, moving = false;
    } reaction;
    std::unique_ptr<Buffer> structure;
    std::string structurePath;
    uint32_t structureVertices = 0;
    // Recursos de vigilância criados só no primeiro uso, sem custo sem câmera.
    std::unique_ptr<Feed> feed;
    std::optional<Deform> deform; // Só existe com elenco.
    std::optional<Fog> fog;
    std::optional<Defocus> defocus;
    std::unique_ptr<Rays> rays; // Só existe com a opção ligada.
    std::string raysReason;     // Vazio quando a placa sabe consultar raios.
    vk::UniqueDescriptorSetLayout uiFeedLayout;
    vk::UniqueDescriptorPool uiFeedPool;
    vk::UniqueSampler uiFeedSampler;
    std::array<FeedTexture, 8> uiFeed{};
    // Recursos fora de uso na CPU, com o quadro cuja conclusão os libera.
    std::vector<std::pair<uint32_t, std::shared_ptr<void>>> retired;

    State(SDL_Window* win, std::shared_ptr<GPU> graphics, bool capture, EditMesh* editor, const char* package,
          const Actors* cast, const std::function<void()>& pump)
        : window(win), device(std::move(graphics)), gpu(*device), edit(editor), actors(cast), readback(capture) {
        if (!gpu.rays) raysReason = "Esta placa de vídeo ou o driver não oferece consulta de raios (VK_KHR_ray_query).";
        if (gpu.surface) {
            auto formats = gpu.physical.getSurfaceFormatsKHR(*gpu.surface);
            auto found = std::ranges::find_if(formats, [](auto f) {
                return (f.format == Format::eB8G8R8A8Unorm || f.format == Format::eR8G8B8A8Unorm) &&
                       f.colorSpace == vk::ColorSpaceKHR::eSrgbNonlinear;
            });
            if (found == formats.end()) throw std::runtime_error("Superfície sem formato RGBA/BGRA UNORM");
            format = *found;
            const auto modes = gpu.physical.getSurfacePresentModesKHR(*gpu.surface);
            for (auto m : {vk::PresentModeKHR::eImmediate, vk::PresentModeKHR::eMailbox}) {
                if (std::ranges::find(modes, m) != modes.end()) { mode = unlocked = m; break; }
            }
        } else {
            format = {Format::eB8G8R8A8Unorm, vk::ColorSpaceKHR::eSrgbNonlinear};
            mode = unlocked = vk::PresentModeKHR::eImmediate;
        }
        auto& scene = *active;
        auto start = SDL_GetTicksNS();
        if (pump) pump();
        scene.load(gpu,packageRoom,edit,package,pump);
        if (auto catalog = ClimateCatalog::open(scene.base)) climate.emplace(gpu,std::move(*catalog));
        auto loaded = SDL_GetTicksNS();
        if (pump) pump();
        scene.createBindings(gpu);
        scene.compile(gpu,format.format,pump);
        if (pump) pump();
        fog.emplace(gpu,*scene.sets);
        defocus.emplace(gpu,hdrFormat);
        packageMs = (loaded-start)*1e-6;
        pipelinesMs = (SDL_GetTicksNS()-loaded)*1e-6;
#ifdef VIGILIA_DEVELOPMENT
        packageTime = fs::last_write_time(package ? fs::path(package) : scene.base / "casa.vig");
#endif
        if (actors) deform.emplace(gpu);
        if (!edit) prepareReaction();
        for (auto& f : frames) {
            if (pump) pump();
            f.cmd = gpu.allocate();
            f.acquired = gpu.device->createSemaphoreUnique({});
            f.submitted = gpu.device->createFenceUnique({});
            f.timestamps = gpu.device->createQueryPoolUnique({.queryType = vk::QueryType::eTimestamp, .queryCount = shadowTracing ? shadowStamps : effectStamps});
            f.createBuffers(gpu);
            f.set = gpu.device->allocateDescriptorSets({.descriptorPool = *scene.descriptors,
                .descriptorSetCount = 1, .pSetLayouts = &*scene.sets}).front();
            f.beam.create(gpu, beamSize, depthFormat, Usage::eDepthStencilAttachment | Usage::eSampled);
        }
        feedLayout();
        resize(pixelSize());
    }
    ~State() {
        vkDeviceWaitIdle(*gpu.device);
        if (gui) ImGui_ImplVulkan_Shutdown();
    }
    vk::Extent2D pixelSize() const;
    bool resize(vk::Extent2D size);
    void retarget();
    float surfaceBias() const { return upscale != Upscale::Off ? std::log2(float(inner.width)/shown.width) : 0.f; }
    void describeFrames(bool prepareSampler = true);
    void installPackage(std::unique_ptr<Scene>& next);
    // Depois de mexer nos setores: reserva, reflexos, envio, sombras e histórico. `before`: a caixa anterior.
    void refreshSectors(std::span<const int32_t> remap, const Bounds& before);
    void dress(); // Leva à GPU o elenco que entrou em cena, se ele mudou. Antes de gravar um quadro.
    void reconstruct(Frame& frame, const View& view, const Uniforms& data, float dt);
    Uniforms camera(const View& view, float dt, vk::Extent2D area = {}) const;
    Frustum streamingLens(glm::vec3 eye, const View& view) const {
        auto projection = glm::perspective(glm::radians(active->header.fov),float(inner.width)/inner.height,
                                           cameraNear,cameraFar);
        projection[0][0] *= view.zoom;
        projection[1][1] *= view.zoom;
        return Frustum(projection * glm::lookAt(eye,eye+view.forward,vec3(0,1,0)));
    }
    void uploadEdits(vk::CommandBuffer cmd);
    void feedLayout(); // Layout, pool e amostrador das texturas da interface.
    uint32_t prepareWires(Frame& frame, const View& view);
    void prepareStructure(const char* path);
    void encode(Frame& frame, vk::Image target, vk::ImageView targetView, const View& view, bool panel,
                Buffer* capture, vk::Extent2D area = {}, bool present = true, bool feedFrame = false);
    Feed& prepareFeed(vk::Extent2D size);
    void uploadFeeds(vk::CommandBuffer cmd);
    float sectorScale() const { return active->studio.exterior.detail*active->studio.distances.facade/Distances{}.facade; }
    void prepareReaction();
    static void prepareReaction(const Room& room, const Scene& scene, Reaction& reaction);
    void react(vk::CommandBuffer cmd, const View& view);
    void mirrorBodies(vk::CommandBuffer cmd, Frame& frame, const Uniforms& data, const View& view, vk::Extent2D vp);
};

struct Renderer::Draft {
    struct Placement { size_t index; Studio::Transform transform; Bounds bounds; };
    std::vector<Placement> models;
    std::vector<uint32_t> hidden;
    std::vector<SectorLot> lots;
    std::shared_ptr<WorldMesh> remnants;
    const Rubble* rubble{};
    State::Reaction reaction;
    std::unique_ptr<Scene> package;
    Renderer* source{};
    float samplerBias{};
};

Scene& Renderer::scene() { return draft && draft->package ? *draft->package : *state->active; }
const Scene& Renderer::scene() const { return draft && draft->package ? *draft->package : *state->active; }

vk::Extent2D Renderer::State::pixelSize() const {
    int w, h;
    if (!SDL_GetWindowSizeInPixels(window, &w, &h)) throw std::runtime_error(SDL_GetError());
    return {uint32_t(w), uint32_t(h)};
}

bool Renderer::State::resize(vk::Extent2D size) {
    vk::SurfaceCapabilitiesKHR caps{.currentExtent = size};
    if (gpu.surface) caps = gpu.physical.getSurfaceCapabilitiesKHR(*gpu.surface);
    if (!size.width || !size.height || !caps.currentExtent.width || !caps.currentExtent.height) return false;
    const auto oldExtent = extent;
    const auto oldCount = targets.size();
    windowSize = size;
    extent = caps.currentExtent;
    if (extent.width == UINT32_MAX) {
        extent.width = std::clamp(size.width, caps.minImageExtent.width, caps.maxImageExtent.width);
        extent.height = std::clamp(size.height, caps.minImageExtent.height, caps.maxImageExtent.height);
    }
    gpu.device->waitIdle();
    vk::ImageUsageFlags usage = Usage::eColorAttachment;
    if (readback) usage |= Usage::eTransferSrc;
    auto count = uint32_t(offscreen.size());
    std::vector<vk::Image> images;
    if (gpu.surface) {
        // Reter duas imagens em voo mesmo quando o compositor segura a atual e a próxima.
        count = std::max(caps.minImageCount, mode == vk::PresentModeKHR::eFifo ? 3u : 5u);
        if (caps.maxImageCount) count = std::min(count, caps.maxImageCount);
        if ((caps.supportedUsageFlags & usage) != usage) throw std::runtime_error("Superfície sem suporte à captura");
        auto next = gpu.device->createSwapchainKHRUnique({.surface = *gpu.surface, .minImageCount = count,
            .imageFormat = format.format, .imageColorSpace = format.colorSpace, .imageExtent = extent,
            .imageArrayLayers = 1, .imageUsage = usage, .preTransform = caps.currentTransform,
            .compositeAlpha = vk::CompositeAlphaFlagBitsKHR::eOpaque, .presentMode = mode,
            .clipped = true, .oldSwapchain = chain.get()});
        targets.clear();
        chain = std::move(next);
        images = gpu.device->getSwapchainImagesKHR(*chain);
    } else {
        targets.clear();
        for (auto& image : offscreen) {
            image.create(gpu, extent, format.format, usage);
            images.push_back(image.handle);
        }
    }
    for (const auto image : images) {
        auto view = gpu.device->createImageViewUnique({.image = image, .viewType = vk::ImageViewType::e2D,
                                                      .format = format.format, .subresourceRange = colorRange});
        targets.push_back({image, std::move(view), gpu.device->createSemaphoreUnique({})});
    }
    rebuild = false;
    std::printf("Vulkan | %ux%u | %s\n", extent.width, extent.height,
                gpu.surface ? vk::to_string(mode).c_str() : "Sem tela");
    // Com a área do editor, o próximo quadro decide o tamanho da cena.
    if (extent != oldExtent && !framed) {
        shown = extent;
        retarget();
    }
    if (gui && targets.size() == oldCount) return true;
    if (gui) {
        ImGui_ImplVulkan_Shutdown();
        gui = false;
    }
    ImGui_ImplVulkan_InitInfo init{};
    init.ApiVersion = VK_API_VERSION_1_3;
    init.Instance = *gpu.instance;
    init.PhysicalDevice = gpu.physical;
    init.Device = *gpu.device;
    init.QueueFamily = gpu.family;
    init.Queue = gpu.queue;
    init.MinImageCount = count;
    init.ImageCount = uint32_t(targets.size());
    init.DescriptorPoolSize = IMGUI_IMPL_VULKAN_MINIMUM_IMAGE_SAMPLER_POOL_SIZE;
    init.UseDynamicRendering = true;
    VkFormat color = VkFormat(format.format);
    init.PipelineRenderingCreateInfo = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                                        .colorAttachmentCount = 1, .pColorAttachmentFormats = &color};
    init.CheckVkResultFn = check;
    gui = ImGui_ImplVulkan_Init(&init);
    if (!gui) throw std::runtime_error("Falha ao iniciar ImGui/Vulkan");
    return true;
}

// Recria os alvos da cena no tamanho pedido pelo modo de reconstrução. Exige GPU ociosa.
void Renderer::State::retarget() {
    upscaler.release();
    inner = upscaler.inner(upscale,shown);
    if (!inner.width) {
        upscale = Upscale::Off;
        inner = shown;
    }
    screen.reset();
    if (framed) {
        screen.create(gpu,shown,format.format,Usage::eColorAttachment | Usage::eSampled);
        vk::DescriptorImageInfo imageInfo{*uiFeedSampler, *screen.view, sampled};
        vk::WriteDescriptorSet write{.dstSet = sceneSet, .dstBinding = 0, .descriptorCount = 1,
            .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = &imageInfo};
        gpu.device->updateDescriptorSets(write, {});
    }
    for (auto& f : frames) {
        f.resize(gpu,inner,shown,upscale != Upscale::Off);
        fog->resize(gpu,f.fog,inner);
    }
    if (rays) rays->resize(inner);
    mirrorDepth.reset();
    for (size_t i = 0; i < frames.size(); ++i) fog->describe(gpu,frames[i].fog,frames[1-i].fog);
    describeFrames();
    historyReady = false;
}

void Renderer::State::describeFrames(bool prepareSampler) {
    // Com menos pixels internos, as texturas precisam da nitidez da saída.
    const bool rebuilt = upscale != Upscale::Off;
    if (prepareSampler) active->createSurfaceSampler(gpu,surfaceBias());
    for (size_t i = 0; i < frames.size(); ++i)
        frames[i].describe(gpu,*active,deform ? &*deform : nullptr,frames[rebuilt ? i : 1-i].history,
                           climate ? &*climate : nullptr);
}

// Quanto o veículo levou a câmera junto: na cabine em movimento isso não é corte.
static vec3 carriedBy(const View& view, const View& previous) {
    return view.vehicle.present && previous.vehicle.present ?
        vec3(view.vehicle.position-previous.vehicle.position) : vec3(0);
}

Uniforms Renderer::State::camera(const View& view, float dt, vk::Extent2D area) const {
    const auto& room = currentRoom();
    const auto& scene = *active;
    const auto size = area.width ? area : inner;
    const auto output = area.width ? area : shown;
    const bool rebuilt = !area.width && upscale != Upscale::Off;
    constexpr glm::vec3 up(0,1,0);
    // Halton (2,3) centrado no pixel.
    constexpr glm::vec2 steps[] = {
        {0,-1.f/6}, {-.25f,1.f/6}, {.25f,-7.f/18}, {-.375f,-1.f/18},
        {.125f,5.f/18}, {-.125f,-5.f/18}, {.375f,1.f/18}, {-.4375f,7.f/18}};
    const bool temporal = (view.temporal || rebuilt) && view.debug == 0;
    // Quanto menos pixels internos, mais posições cobrem cada pixel da saída.
    const float ratio = float(output.width)/size.width;
    const uint32_t phases = rebuilt ? uint32_t(std::ceil(8*ratio*ratio)) : uint32_t(std::size(steps));
    const uint32_t phase = temporal ? serial % phases : 0;
    const glm::vec2 jitter = !temporal ? glm::vec2(0) :
        rebuilt ? glm::vec2(halton(phase+1,2),halton(phase+1,3)) - .5f : steps[phase];
    auto projection = glm::perspective(glm::radians(scene.header.fov), float(size.width)/size.height, cameraNear, cameraFar);
    // Z invertido: 1 no plano próximo, 0 no distante.
    projection[2][2] = cameraNear/(cameraFar-cameraNear);
    projection[3][2] = cameraNear*cameraFar/(cameraFar-cameraNear);
    projection[0][0] *= view.zoom;
    projection[1][1] *= view.zoom;
    projection[1][1] *= -1;
    if (temporal) {
        projection[2][0] += 2.f * jitter.x / size.width;
        projection[2][1] += 2.f * jitter.y / size.height;
    }
    // A matriz da lente parte da base do pacote para não perder precisão longe da origem.
    const vec3 renderBase(room.frame.global());
    const vec3 eyeLocal = view.eye - renderBase;
    const auto localVP = projection * glm::lookAt(eyeLocal, eyeLocal + view.forward, up);
    auto vp = localVP;
    vp[3] -= localVP * glm::vec4(renderBase,0.f);
    // Poses do quadro anterior e câmera levada pelo veículo; `encode` já gravou `scene.rig` deste quadro.
    const VehicleProfile* drive = room.drive ? &*room.drive : nullptr;
    std::array<RigPose,rigSlots> rigBefore;
    bool rigStill = true;
    for (size_t i = 0; i < rigSlots; ++i) {
        rigBefore[i] = vehiclePose(room.vehicle,drive,i,previous.vehicle);
        const glm::vec4 turn = scene.rig[i].turn-rigBefore[i].turn, at = scene.rig[i].at-rigBefore[i].at;
        rigStill = rigStill && glm::dot(turn,turn) < 1e-8f && glm::dot(at,at) < 1e-6f;
    }
    const vec3 carried = carriedBy(view,previous);
    const bool sameCamera = historyReady && view.sameHistory(previous);
    bool reuse = sameCamera && temporal && previous.temporal && previous.debug == 0 && view.lamp == previous.lamp &&
        view.circuits == previous.circuits && view.flashlight == previous.flashlight && view.shadows == previous.shadows &&
        view.bulbOffset == previous.bulbOffset && view.indirect == previous.indirect && view.ao == previous.ao &&
        view.reflections == previous.reflections && view.atmosphere == previous.atmosphere &&
        view.motion == previous.motion && rigStill && view.vehicle.headlights == previous.vehicle.headlights &&
        glm::distance(view.eye, previous.eye) < .45f && glm::dot(view.forward,previous.forward) > .95f;
    // O histórico acumula no centro do pixel. Usar a mesma fase nas duas
    // projeções remove o deslocamento subpixel do movimento da câmera.
    bool still = reuse && !reaction.moving && view.eye == previous.eye && view.forward == previous.forward &&
        view.zoom == previous.zoom;
    auto before = projection;
    before[0][0] *= previous.zoom/view.zoom;
    before[1][1] *= previous.zoom/view.zoom;
    const vec3 previousLocal = previous.eye - renderBase;
    const auto back = before * glm::lookAt(previousLocal, previousLocal + previous.forward, up);
    // Corte de câmera ou geometria trocada recomeça a reconstrução.
    const bool continuous = rebuilt && sameCamera && !edited && previous.debug == 0 &&
        glm::distance(view.eye-carried, previous.eye) < .45f && glm::dot(view.forward,previous.forward) > .95f;
    const auto previousVP = rebuilt ? (continuous ? back : localVP) : reuse && !still ? back : glm::mat4(1.f);
    // Manter a mão dentro do raio de colisão, mesmo encostado à parede.
    auto right = glm::normalize(glm::cross(view.forward,up));
    const auto torch = view.torch.value_or(View::Torch{view.eye + .16f*right - .18f*up,
                                                       view.eye + (3.f/view.zoom)*view.forward});
    const glm::vec3 beam = torch.from;
    glm::mat4 flashVP(1.f);
    if (view.flashlight) {
        flashVP = glm::perspective(glm::radians(61.f), 1.f, .04f, 15.f) *
                  glm::lookAt(beam, torch.to, up);
    }
    float t = float(view.time);
    float wind = gust(t,view.rain);
    const auto* zone = room.zone(eyeLocal);
    glm::vec3 center = view.eye, half(0);
    if (zone) {
        auto middle = (zone->low+zone->high)*.5f, size = (zone->high-zone->low)*.5f;
        center = {middle.x+renderBase.x,zone->floor+1.42f,middle.y+renderBase.z};
        half = {size.x,1.42f,size.y};
    }
    Uniforms data{vp, glm::mat4(glm::inverse(glm::dmat4(localVP))), previousVP, scene.sun.vp,
        {scene.sunFar[0].vp,scene.sunFar[1].vp}, flashVP,
        {view.eye, view.exposure}, {scene.header.lamp + view.bulbOffset * up, float(view.lamp && room.mainLight >= 0)},
        {scene.sun.direction, float(view.shadows)}, {beam, float(view.flashlight)},
        {view.indirect, view.ao, view.reflections, view.atmosphere},
        {size.width, size.height, phase, still ? 2.f : float(reuse)},
        {-projection[2][2], projection[3][2], -scene.lampProjection[2][2], scene.lampProjection[3][2]},
        {t, projection[0][0], -projection[1][1], wind},
        {dt, view.autoExposure, !sameCamera || !previous.autoExposure || previous.debug != 0, temporal}, {center, 0.f},
        {view.daylight, view.lightning},
        {view.rain, view.wetness, float(view.time != previous.time), std::abs(view.lightning - previous.lightning)},
        slotted(room,view.motion), scene.sunScale, {half,0.f},
        // O véu de distância acompanha o alcance.
        {scene.sectors.active() ? scene.sectors.view() : 0.f,
         .0017f*scene.sectors.range().view/scene.sectors.view(),streetLevel(view),
         area.width ? float(!zone) : outdoors}, scene.lights.grid()};
    data.localVP = localVP;
    data.renderBase = glm::vec4(renderBase,0.f);
    // Palhetas e painel do veículo.
    const float dark = std::min(1.f,view.daylight.z + .6f*view.daylight.y);
    data.cabin = {wipers.at, wipers.direction, 1.f-glm::smoothstep(.2f,3.5f,float(view.time-wipers.moved)),
                  view.vehicle.power ? .35f*dark : 0.f};
    for (size_t i = 0, used = 0; i < std::min(room.vehicle.size(),maxRig) && used < maxWipers; ++i) {
        const VehiclePart& part = room.vehicle[i];
        if (part.kind != VehiclePart::Wiper || part.angle == 0 || scene.rigLow[i].x > scene.rigHigh[i].x) continue;
        data.wiperPivot[used] = {part.pivot, wiperReach(part,scene.rigLow[i],scene.rigHigh[i])};
        data.wiperAxis[used++] = {part.axis, part.angle};
    }
    data.finish = scene.studio.finish;
    data.finish.flags.z |= data.finish.flags.y << 2;
    for (const auto& [at, normal, radius] : view.pools) {
        if (size_t(data.finish.flags.y) == std::size(data.finish.decals)) break;
        data.finish.decals[data.finish.flags.y++] = {{at,radius},{normal,0.f},{.055f,.004f,.003f,.9f}};
    }
    // Ao sobrevoar o mapa no editor, a névoa da rua não ocupa a coluna inteira até a câmera.
    // Limite o véu no alcance ampliado, sem alterar a atmosfera da cena nem a vista ao nível do chão.
    if (view.farther > 0 && data.exterior.x > 0) {
        const float reach = scene.sectors.range().view;
        const float aerial = glm::smoothstep(0.f, reach, view.farther);
        const float rate = .25f / (data.exterior.x * (1.f + view.rain) * data.finish.haze.w);
        data.exterior.y = glm::mix(data.exterior.y, std::min(data.exterior.y, rate), aerial);
    }
    if (data.finish.flags.w) data.weather.y = std::min(1.f,data.weather.y*data.finish.exterior.z);
    const float earlier = float(previous.time);
    data.previousMotion = slotted(room,continuous ? previous.motion : view.motion);
    for (size_t i = 0; i < rigSlots; ++i) {
        const RigPose& now = scene.rig[i];
        const RigPose& was = continuous ? rigBefore[i] : now;
        data.rigTurn[i] = now.turn;
        data.rigAt[i] = now.at;
        data.previousRigTurn[i] = was.turn;
        data.previousRigAt[i] = was.at;
    }
    data.previousAir = continuous ? glm::vec4(earlier,gust(earlier,previous.rain),previous.rain,0)
                                  : glm::vec4(t,wind,view.rain,1);
    if (view.climate) {
        const auto& local = *view.climate;
        data.localClimate = {local.surfaceWater,local.visibility,0,1};
        data.localWind = {local.wind.x,local.wind.y,local.gust,1};
    }
    if (!continuous) data.previousLocalWind = data.localWind;
    else if (previous.climate) {
        const auto& earlierClimate = *previous.climate;
        data.previousLocalWind = {earlierClimate.wind.x,earlierClimate.wind.y,earlierClimate.gust,1};
    }
    data.output = {output.width,output.height,jitter};
    data.clearing = view.clearing;
    data.dustFeet = view.dustFeet;
    data.dustMotion = view.dustMotion;
    data.dustBreach = view.dustBreach;
    const float streetBloom = data.exterior.x > 0 ? data.finish.air.w * data.exterior.w : 0.f;
    const float glow = view.bloom ? Bloom::intensity : .12f*streetBloom;
    data.bloom = {glow, glow > 0 ? 1.f : 0.f, view.bloom ? Bloom::threshold : .95f, Bloom::scatter};
    data.debug.x = view.debug;
    data.debug.z = view.lamp && view.mains;
    if (!view.mains) data.lamp.w = 0;
    data.bounce = {view.body ? 1.f : 0.f,0,reaction.shown ? reaction.blend : 1-reaction.blend,0};
    data.debug.y = int(scene.volumes.size());
    for (size_t i = 0; i < scene.volumes.size(); ++i) {
        const auto& v = scene.volumes[i];
        const auto least = i < reaction.houses.size() ? glm::mix(reaction.houses[i].least[!reaction.shown],
            reaction.houses[i].least[reaction.shown],reaction.blend) : glm::vec2(0);
        data.volumes[i] = {v.at,v.width,scene.header.grid.y,v.depth};
        data.volumeLight[i] = {v.origin,least};
    }
    data.lampColor = room.mainLight < 0 ? glm::vec4(venn::tungsten,0) : room.lightColors[room.mainLight];
    return data;
}

void Renderer::State::uploadEdits(vk::CommandBuffer cmd) {
    auto& scene = *active;
    vk::MemoryBarrier2 wait{.srcStageMask = Stage::eVertexInput, .srcAccessMask = Access::eVertexAttributeRead,
        .dstStageMask = Stage::eTransfer, .dstAccessMask = Access::eTransferWrite};
    cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &wait});
    for (auto range : edit->uploads) {
        auto offset = range.vertex * sizeof(Vertex);
        auto bytes = range.vertices * sizeof(Vertex);
        auto* data = reinterpret_cast<const std::byte*>(edit->vertices.data()+range.vertex);
        // vkCmdUpdateBuffer copia no máximo 64 KiB por chamada, em múltiplos de quatro.
        for (size_t i = 0; i < bytes; i += 65536)
            cmd.updateBuffer(scene.geometry.handle, offset+i, std::min<size_t>(bytes-i,65536), data+i);
        for (uint32_t i = range.batch; i < range.batch + range.count; ++i) {
            auto& b = scene.batches[i];
            scene.bounds[i] = {b.center,b.half};
        }
        if (rays) rays->touch(range.batch,range.count);
    }
    edit->uploads.clear();
    vk::MemoryBarrier2 ready{.srcStageMask = Stage::eTransfer, .srcAccessMask = Access::eTransferWrite,
        .dstStageMask = Stage::eVertexInput, .dstAccessMask = Access::eVertexAttributeRead};
    cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &ready});
    scene.resun();
    scene.relight();
    probeTime = -1;
    for (auto& f : frames) f.beamTime = -1;
    previous.temporal = false;
    edited = true;
}

void Renderer::State::prepareStructure(const char* path) {
    if (!path || !*path) throw std::runtime_error("O modo structure requer --overlay da planta vinculada");
    if (structurePath == path) return;
    std::ifstream file(path);
    std::string magic;
    uint32_t count = 0;
    if (!(file >> magic >> count) || magic != "VIGILIA-LINES-1" || !count || count % 2 || count > 1000000)
        throw std::runtime_error("Overlay estrutural ausente ou inválido");
    auto buffer = std::make_unique<Buffer>();
    size_t size = count * sizeof(DebugVertex);
    buffer->create(gpu, size, vk::BufferUsageFlagBits::eVertexBuffer,
                   VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);
    auto* vertices = static_cast<DebugVertex*>(buffer->mapped);
    for (uint32_t i = 0; i < count; ++i) {
        DebugVertex vertex;
        auto& p = vertex.position;
        auto& c = vertex.color;
        if (!(file >> p.x >> p.y >> p.z >> c.r >> c.g >> c.b) ||
            !std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) ||
            glm::any(glm::lessThan(c,vec3(0))) || glm::any(glm::greaterThan(c,vec3(1))) ||
            !std::isfinite(c.r) || !std::isfinite(c.g) || !std::isfinite(c.b))
            throw std::runtime_error("Vértice inválido no overlay estrutural");
        vertices[i] = vertex;
    }
    if ((file >> std::ws).peek() != std::char_traits<char>::eof())
        throw std::runtime_error("Dados excedentes no overlay estrutural");
    check(vmaFlushAllocation(buffer->allocator,buffer->memory,0,size));
    if (structure) gpu.device->waitIdle();
    structure = std::move(buffer);
    structurePath = path;
    structureVertices = count;
}

// A simulação usa corpos locais; o desenho e a luz indireta usam coordenadas do pacote.
static Body packageBody(const Room& room, size_t i) {
    auto body = room.bodies[i];
    const vec3 base(room.frame.global());
    body.center += glm::vec2(base.x,base.z);
    return body;
}

static const std::vector<NavSlab>& packageSlabs(const Room& room, std::vector<NavSlab>& storage) {
    const vec3 base(room.frame.global());
    if (base.x == 0.f && base.z == 0.f) return room.slabs;
    storage = room.slabs;
    for (auto& slab : storage) {
        slab.low += glm::vec2(base.x,base.z);
        slab.high += glm::vec2(base.x,base.z);
    }
    return storage;
}

uint32_t Renderer::State::prepareWires(Frame& frame, const View& view) {
    const auto& room = currentRoom();
    const auto& scene = *active;
    const size_t needed = view.debug == 9 ? 24 * size_t(scene.camera.hidden) :
                          24 * (room.bodies.size()-1) + 12;
    if (!needed) return 0;
    if (needed > frame.wireCapacity) {
        frame.wires = std::make_unique<Buffer>();
        frame.wireCapacity = std::max(needed,2 * frame.wireCapacity);
        frame.wires->create(gpu, frame.wireCapacity * sizeof(DebugVertex), vk::BufferUsageFlagBits::eVertexBuffer,
                            VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);
    }
    auto* start = static_cast<DebugVertex*>(frame.wires->mapped);
    auto* out = start;
    if (view.debug == 9) {
        for (size_t i = 0; i < scene.bounds.size(); ++i) {
            if (scene.camera.status[i] != Visibility::Occluded) continue;
            const auto& b = scene.bounds[i];
            out = wireBox(out,b.center,{b.half.x,0,0},{0,b.half.y,0},{0,0,b.half.z},{1,.25,.09});
        }
    } else {
        for (int i = 0; i < int(room.bodies.size()); ++i) {
            if (!room.collides(i)) continue;
            const auto body = packageBody(room,i);
            auto center = body.center, axis = body.axis;
            bool moving = i < room.movingEnd();
            if (moving) {
                const auto& pose = view.motion[i];
                glm::mat2 rotation(glm::vec2(pose.x,pose.y),glm::vec2(-pose.y,pose.x));
                center = rotation * center + glm::vec2(pose.z,pose.w);
                axis = rotation * axis;
            }
            out = wireBox(out,{center.x,(body.bottom+body.top)*.5f,center.y},
                          {axis.x*body.half.x,0,axis.y*body.half.x},
                          {0,(body.top-body.bottom)*.5f,0},{-axis.y*body.half.y,0,axis.x*body.half.y},
                          moving ? vec3(1,.52,.10) : vec3(.12,.82,1));
        }
        // A exploração sobe uma rampa de 0 a 3 m, não os degraus da malha; sem escada, não há rampa.
        if (room.stairs != glm::vec4(0)) {
            const vec3 base(room.frame.global());
            const auto [left,right,first,last] = std::array{room.stairs.x+base.x,room.stairs.y+base.x,
                                                            room.stairs.z+base.z,room.stairs.w+base.z};
            constexpr vec3 ramp(.65,1,.22);
            out = segment(out,{left,0,first},{left,3,last},ramp);
            out = segment(out,{right,0,first},{right,3,last},ramp);
            for (int i = 0; i < 4; ++i) {
                float t = float(i)/3.f, z = std::lerp(first,last,t);
                out = segment(out,{left,3*t,z},{right,3*t,z},ramp);
            }
        }
    }
    check(vmaFlushAllocation(frame.wires->allocator,frame.wires->memory,0,size_t(out-start)*sizeof(DebugVertex)));
    return uint32_t(out-start);
}

// Folhas e objetos móveis se movem e não entraram na luz pré-calculada; camadas e acabamentos sem volume, também não.
void Renderer::State::prepareReaction() {
    prepareReaction(currentRoom(),*active,reaction);
}

void Renderer::State::prepareReaction(const Room& room, const Scene& scene, Reaction& r) {
    r.houses.resize(scene.volumes.size());
    r.bodies.clear();
    const auto same = [](const auto& a, const auto& b) {
        return a.size() == b.size() && std::memcmp(a.data(),b.data(),a.size()*sizeof(Body)) == 0;
    };
    std::vector<NavSlab> slabStorage;
    const auto& slabs = packageSlabs(room,slabStorage);
    for (size_t v = 0; v < r.houses.size(); ++v) {
        auto& house = r.houses[v];
        Bounce::Scene reference;
        for (size_t i = size_t(room.movingEnd()); i < scene.studio.baseBodies; ++i) {
            if (!room.collides(int(i))) continue;
            const auto body = packageBody(room,i);
            if (scene.holds(v,body)) reference.bodies.push_back(body);
        }
        reference.slabs = scene.held(v,slabs);
        for (const auto& lamp : room.bakedLamps)
            if (scene.holds(v,lamp.position,7)) {
                reference.lamps.push_back({lamp.position,lamp.power,lamp.radius,{venn::tungsten,7}});
                if (&lamp == &room.bakedLamps.front()) reference.lamps.back().dome = true;
            }
        if (house.solver && same(reference.bodies,house.reference.bodies) && reference.slabs == house.reference.slabs &&
            reference.lamps == house.reference.lamps) continue;
        house.reference = std::move(reference);
        house.solver.reset();
        house.stale = true;
    }
}

void Renderer::State::react(vk::CommandBuffer cmd, const View& view) {
    const auto& room = currentRoom();
    auto& scene = *active;
    auto& r = reaction;
    r.moving = false;
    if (r.houses.empty()) return;
    const std::array suns{sunFor(room,scene.header,0),sunFor(room,scene.header,1),sunFor(room,scene.header,2)};
    const bool bodies = room.bodies.size() != r.bodies.size() || room.removed != r.removed || room.slabs != r.slabs ||
        std::memcmp(room.bodies.data(),r.bodies.data(),room.bodies.size()*sizeof(Body)) != 0;
    if (bodies) {
        r.bodies = room.bodies;
        r.removed = room.removed;
        r.slabs = room.slabs;
        for (auto& house : r.houses) house.stale = true;
    }
    // Só a casa em que a vista está, e as vizinhas dela, acompanham as mudanças; as outras guardam a última luz.
    constexpr float close = 14, away = 30;
    Reaction::House* here = nullptr;
    float nearest = FLT_MAX;
    for (size_t v = 0; v < r.houses.size(); ++v) {
        auto& house = r.houses[v];
        const float distance = r.houses.size() == 1 ? 0 : scene.box(v).distance(view.eye);
        if (distance > (house.solver ? away : close)) {
            house.solver.reset();
            continue;
        }
        if (!house.solver) {
            std::array<Bounce::Period,3> periods;
            for (int i = 0; i < 3; ++i) periods[i] = {skyColor(i),sunColor(i),scene.header.sun[i]};
            const auto& volume = scene.volumes[v];
            house.solver = std::make_unique<Bounce>(glm::uvec3(volume.width,scene.header.grid.y,volume.depth),
                glm::vec3(volume.origin.x,0,volume.origin.y),periods,house.reference);
            house.stale = true;
        }
        if (distance < nearest) {
            nearest = distance;
            here = &house;
        }
        house.lit.clear();
        for (int i = 0; i < int(room.lights.size()); ++i) {
            const float level = room.lit(view,i);
            const bool main = i == room.mainLight;
            const vec3 place = main ? scene.header.lamp : vec3(room.lights[i]);
            if (level <= 0 || !scene.holds(v,place,room.lightColors[i].w)) continue;
            house.lit.push_back({place,room.lights[i].w*level*room.lightBounce[i],
                                 main && !room.bakedLamps.empty() ? room.bakedLamps[0].radius : room.lightRadii[i],
                                 room.lightColors[i],room.lightCones[i],main});
        }
        house.posed.clear();
        for (int i = 0; i < room.movingEnd(); ++i) {
            if (!room.collides(i)) continue;
            auto body = packageBody(room,i);
            if (!scene.holds(v,body)) continue;
            const auto pose = view.motion[i];
            const glm::mat2 rotation(pose.x,pose.y,-pose.y,pose.x);
            body.center = rotation*body.center + glm::vec2(pose.z,pose.w);
            body.axis = rotation*body.axis;
            house.posed.push_back(body);
        }
        const bool turned = house.posed.size() != house.leaves.size() ||
            std::memcmp(house.posed.data(),house.leaves.data(),house.posed.size()*sizeof(Body)) != 0;
        if (!house.stale && !turned && house.lit == house.lamps && house.suns == suns &&
            glm::distance(view.daylight,house.daylight) <= .02f) continue;
        house.stale = false;
        house.lamps = house.lit;
        house.leaves = house.posed;
        house.daylight = view.daylight;
        house.suns = suns;
        std::vector<NavSlab> slabStorage;
        const auto& slabs = packageSlabs(room,slabStorage);
        Bounce::Scene now{.slabs = scene.held(v,slabs), .leaves = house.leaves, .lamps = house.lamps,
                          .daylight = view.daylight, .toSun = suns};
        for (int i = room.movingEnd(); i < int(room.bodies.size()); ++i) {
            if (!room.collides(i)) continue;
            const auto body = packageBody(room,i);
            if (scene.holds(v,body)) now.bodies.push_back(body);
        }
        house.solver->request(std::move(now));
    }
    // O primeiro campo chega com a imagem; os seguintes, sem parar o quadro.
    const bool first = !r.ready && !historyReady;
    if (first && here) here->solver->wait();
    if (r.blend < 1) {
        r.blend = std::min(1.f,r.blend + float((SDL_GetTicksNS()-lastFrame)*1e-9)/.15f);
        r.moving = true;
        if (r.blend == 1) probeTime = -1;
        return;
    }
    bool arrived = false;
    if (r.suns != suns) {
        r.suns = suns;
        // Longe da vista não há solver. Retire só a correção solar anterior, sem apagar a das lâmpadas.
        for (auto& house : r.houses) {
            if (house.solver || !house.version) continue;
            std::fill_n(house.field.texels.begin(),house.field.texels.size()/2,glm::packHalf4x16(glm::vec4(1)));
            ++house.version;
            arrived = true;
        }
    }
    for (auto& house : r.houses) {
        if (!house.solver) continue;
        if (auto field = house.solver->take()) {
            house.field = std::move(*field);
            ++house.version;
            arrived = true;
        }
    }
    if (!arrived) return;
    // A imagem que vai entrar recebe também o que a outra casa ganhou na troca anterior.
    const int target = !r.shown;
    auto& image = scene.bounce[target];
    std::vector<vk::BufferImageCopy> regions;
    size_t bytes = 0;
    for (size_t v = 0; v < r.houses.size(); ++v) {
        const auto& house = r.houses[v];
        if (house.written[target] == house.version) continue;
        const auto& volume = scene.volumes[v];
        const size_t slice = size_t(volume.width)*scene.header.grid.y*volume.depth*sizeof(uint64_t);
        for (uint32_t f = 0; f < Bounce::slices; ++f)
            regions.push_back({.bufferOffset = bytes+f*slice, .imageSubresource = {Aspect::eColor,0,0,1},
                               .imageOffset = {int(volume.at),0,int(f*scene.header.grid.z)},
                               .imageExtent = {volume.width,scene.header.grid.y,volume.depth}});
        bytes += slice*Bounce::slices;
    }
    auto staging = std::make_shared<Buffer>(MemoryKind::Upload);
    staging->create(gpu,bytes,vk::BufferUsageFlagBits::eTransferSrc,
                    VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);
    auto* dest = static_cast<std::byte*>(staging->mapped);
    for (auto& house : r.houses) {
        if (house.written[target] != house.version) {
            const size_t size = house.field.texels.size()*sizeof(uint64_t);
            std::memcpy(dest,house.field.texels.data(),size);
            dest += size;
            house.written[target] = house.version;
        }
        house.least[target] = house.field.floor;
    }
    check(vmaFlushAllocation(staging->allocator,staging->memory,0,bytes));
    transition(cmd,image.handle,image.range,sampled,Layout::eTransferDstOptimal,
               Stage::eVertexShader,Access::eShaderSampledRead,Stage::eTransfer,Access::eTransferWrite);
    cmd.copyBufferToImage(staging->handle,image.handle,Layout::eTransferDstOptimal,regions);
    transition(cmd,image.handle,image.range,Layout::eTransferDstOptimal,sampled,
               Stage::eTransfer,Access::eTransferWrite,Stage::eVertexShader,Access::eShaderSampledRead);
    retired.emplace_back(serial,std::move(staging));
    r.shown = target;
    r.blend = first ? 1.f : 0.f;
    r.moving = r.ready = true;
    if (first) probeTime = -1;
}

// Vetores de movimento e DLSS. Os corpos que se movem sozinhos cobrem o movimento da câmera.
void Renderer::State::reconstruct(Frame& frame, const View& view, const Uniforms& data, float dt) {
    auto& scene = *active;
    auto cmd = frame.cmd;
    if (view.debug != 0) {
        transition(cmd, frame.history.handle, frame.history.range, Layout::eUndefined, sampled,
                   Stage::eFragmentShader, {}, Stage::eFragmentShader, Access::eShaderSampledRead);
        return;
    }
    static constexpr std::array<float,24> placement{};
    auto bind = [&] {
        cmd.bindDescriptorSets(vk::PipelineBindPoint::eGraphics, *scene.layout, 0, frame.set, {});
        cmd.pushConstants(*scene.layout,vk::ShaderStageFlagBits::eVertex,0,sizeof(placement),placement.data());
    };
    auto moved = colorTarget(cmd, frame.motion);
    cmd.beginRendering({.renderArea = {{0,0}, inner}, .layerCount = 1,
                        .colorAttachmentCount = 1, .pColorAttachments = &moved});
    viewport(cmd, inner);
    bind();
    cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, scene.pipelines[Pass::Motion]);
    cmd.draw(3,1,0,0);
    cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, scene.pipelines[Pass::Moving]);
    scene.bindGeometry(cmd);
    Run run{cmd};
    for (size_t i = 0; i < scene.batches.size(); ++i) {
        const auto& batch = scene.batches[i];
        if (scene.camera.status[i] == Visibility::Visible && !batch.glass() && batch.motion > 0)
            run.add(scene.levels[i][scene.camera.level[i]]);
    }
    run.flush();
    if (scene.sectors.active()) scene.sectors.drawMoving(cmd);
    const auto& now = frame.characters;
    const auto& old = frames[(serial + 1) % 2].characters;
    const Frustum frustum(data.viewProjection);
    cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, scene.pipelines[Pass::MovingActors]);
    for (size_t i = 0; i < now.bodies.size(); ++i) {
        const auto& body = now.bodies[i];
        const auto& part = now.mesh.parts[i];
        if (!body.id || !frustum.sees(part.bounds) || scene.camera.covers(part.bounds)) continue;
        const auto match = std::ranges::find_if(old.bodies, [&](const auto& b) {
            return b.id == body.id && b.source == body.source && b.count == body.count;
        });
        if (match == old.bodies.end()) continue;
        cmd.bindVertexBuffers(0,{vk::Buffer(now.posed.handle),vk::Buffer(old.posed.handle)},
            {vk::DeviceSize(body.target*sizeof(Vertex)),vk::DeviceSize(match->target*sizeof(Vertex))});
        cmd.bindIndexBuffer(now.mesh.buffer.handle,0,vk::IndexType::eUint32);
        // Os índices contam a partir da saída do quadro inteiro.
        for (size_t band = 0; band < WorldMesh::Bands; ++band)
            if (const auto count = part.count[band]-part.unseen[band]) cmd.drawIndexed(count,1,part.first[band],-int(body.target),0);
    }
    cmd.endRendering();
    readable(cmd, frame.motion, Stage::eFragmentShader | Stage::eComputeShader);
    vk::MemoryBarrier2 depthReady{.srcStageMask = depthStages, .srcAccessMask = Access::eDepthStencilAttachmentWrite,
        .dstStageMask = Stage::eComputeShader, .dstAccessMask = Access::eShaderSampledRead};
    cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &depthReady});
    transition(cmd, frame.history.handle, frame.history.range, Layout::eUndefined, Layout::eGeneral,
               Stage::eFragmentShader, {}, Stage::eComputeShader, Access::eShaderStorageWrite);
    upscaler.evaluate(cmd, {{frame.lit,hdrFormat,inner}, {frame.depth,depthFormat,inner},
        {frame.motion,Format::eR16G16Sfloat,inner}, {frame.history,historyFormat,shown},
        -glm::vec2(data.output.z,data.output.w), data.previousAir.w > 0, dt*1000});
    transition(cmd, frame.history.handle, frame.history.range, Layout::eGeneral, sampled,
               Stage::eComputeShader, Access::eShaderStorageWrite, Stage::eFragmentShader, Access::eShaderSampledRead);
    // O DLSS troca descritores e constantes.
    bind();
}

// Sem raios, o espelho mostra a sonda do cômodo, onde quem joga não aparece. Aqui os corpos são desenhados de novo,
// rebatidos no plano do vidro, por cima da imagem já iluminada.
void Renderer::State::mirrorBodies(vk::CommandBuffer cmd, Frame& frame, const Uniforms& data, const View& view, vk::Extent2D vp) {
    const auto& room = currentRoom();
    auto& scene = *active;
    const auto* mesh = scene.worldMeshes[0];
    if (!mesh) return;
    const Mirror* chosen = nullptr;
    float nearest = FLT_MAX;
    const Frustum frustum(data.viewProjection);
    for (const auto& m : room.mirrors) {
        const vec3 away = view.eye-m.center;
        const float distance = glm::dot(away,away);
        if (distance >= nearest || glm::dot(m.normal,away) <= 0 || !frustum.sees({m.center,glm::abs(m.side)+glm::abs(m.up)})) continue;
        chosen = &m;
        nearest = distance;
    }
    if (!chosen) return;
    // O retângulo da tela que contém o vidro; um canto atrás do olho pede a tela toda.
    glm::vec2 low(1), high(-1);
    for (const float x : {-1.f,1.f})
        for (const float y : {-1.f,1.f}) {
            const glm::vec4 corner = data.viewProjection*glm::vec4(chosen->center+x*chosen->side+y*chosen->up,1);
            const bool behind = corner.w < .05f;
            low = behind ? glm::vec2(-1) : glm::min(low,glm::vec2(corner)/corner.w);
            high = behind ? glm::vec2(1) : glm::max(high,glm::vec2(corner)/corner.w);
        }
    low = glm::clamp(low,-1.f,1.f);
    high = glm::clamp(high,-1.f,1.f);
    const glm::vec2 full(vp.width,vp.height), from = glm::floor((low*.5f+.5f)*full), to = glm::ceil((high*.5f+.5f)*full);
    if (to.x <= from.x || to.y <= from.y) return;
    const vk::Rect2D area{{int32_t(from.x),int32_t(from.y)},{uint32_t(to.x-from.x),uint32_t(to.y-from.y)}};
    const vec3 n = glm::normalize(chosen->normal);
    const glm::vec4 plane(n,-glm::dot(n,chosen->center));
    glm::mat4 flip(1);
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) flip[i][j] -= 2*n[i]*n[j];
    flip[3] = glm::vec4(-2*plane.w*n,1);
    glm::mat4 seen = data.viewProjection*flip;
    // A profundidade é a distância ao vidro: cresce com a do olho e corta quem está atrás dele.
    for (int i = 0; i < 4; ++i) seen[i].z = .5f*plane[i];
    glm::mat4 crop(1);
    const glm::vec2 fit = 2.f/glm::max(high-low,glm::vec2(1e-4f));
    crop[0][0] = fit.x;
    crop[1][1] = fit.y;
    crop[3] = glm::vec4(-(low+high)*.5f*fit,0,1);
    const Frustum cropped(crop*seen);
    // A parede não está neste passe: só entra quem está no mesmo cômodo, com folga no vão da porta.
    const Bounds home{vec3(data.probeCenter),vec3(data.probeExtent)+.3f};
    const Bounds* within = vec3(data.probeExtent) == vec3(0) ? nullptr : &home;
    if (std::ranges::none_of(mesh->parts,[&](const auto& part) { return cropped.sees(part.bounds); })) return;
    if (!mirrorDepth.handle) mirrorDepth.create(gpu,vp,depthFormat,Usage::eDepthStencilAttachment);
    transition(cmd, mirrorDepth.handle, mirrorDepth.range, Layout::eUndefined, Layout::eDepthStencilAttachmentOptimal,
               depthStages, Access::eDepthStencilAttachmentWrite, depthStages, Access::eDepthStencilAttachmentWrite);
    vk::MemoryBarrier2 ready{.srcStageMask = render, .srcAccessMask = write,
        .dstStageMask = render, .dstAccessMask = write | Access::eColorAttachmentRead};
    cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &ready});
    vk::RenderingAttachmentInfo color{.imageView = *frame.lit.view, .imageLayout = Layout::eColorAttachmentOptimal,
        .loadOp = vk::AttachmentLoadOp::eLoad, .storeOp = vk::AttachmentStoreOp::eStore};
    vk::RenderingAttachmentInfo depth{.imageView = *mirrorDepth.view, .imageLayout = Layout::eDepthStencilAttachmentOptimal,
        .loadOp = vk::AttachmentLoadOp::eClear, .storeOp = vk::AttachmentStoreOp::eDontCare,
        .clearValue = vk::ClearDepthStencilValue{1.f,0}};
    cmd.beginRendering({.renderArea = area, .layerCount = 1, .colorAttachmentCount = 1,
                        .pColorAttachments = &color, .pDepthAttachment = &depth});
    viewport(cmd, vp);
    cmd.setScissor(0,area);
    scene.drawMirrored(cmd,seen,cropped,within);
    cmd.endRendering();
}

void Renderer::State::encode(Frame& frame, vk::Image target, vk::ImageView targetView, const View& localView,
                             bool panel, Buffer* capture, vk::Extent2D area, bool present, bool feedFrame) {
    const auto& room = currentRoom();
    const vec3 base(room.frame.global());
    // Malhas e luzes da casa ficam no espaço global; a vista local ganha a base só quando ela existe.
    std::optional<View> shifted;
    if (glm::dot(base,base) != 0.f) {
        shifted = localView;
        shifted->shiftPoints(base,room.doors);
    }
    const View& view = shifted ? *shifted : localView;
    auto& scene = *active;
    bool coverAvailable = false;
    if (view.climate) {
        weatherCover.update(room);
        const auto words = weatherCover.words();
        coverAvailable = !words.empty();
        frame.uploadWeatherCover(gpu, words, weatherCover.version());
    }
    // O veículo deste quadro: poses para o desenho, os raios e a câmera, e os faróis dele.
    const VehicleProfile* drive = room.drive ? &*room.drive : nullptr;
    for (size_t i = 0; i < rigSlots; ++i) scene.rig[i] = vehiclePose(room.vehicle,drive,i,view.vehicle);
    if (view.time < wipers.moved) wipers.moved = -1e9; // Relógio voltou: partida reaberta.
    if (const float at = view.vehicle.wiper; at != wipers.at)
        wipers = {at, at > wipers.at ? 1.f : -1.f, view.time};
    const vec3 carried = carriedBy(view,previous);
    if (drive && room.vehicleLights >= 0) {
        auto& lit = currentRoom();
        const glm::quat turn = view.vehicle.rotation;
        for (size_t i = 0; i < drive->headlights.size(); ++i) {
            const size_t index = size_t(room.vehicleLights)+i;
            const vec3 place = view.vehicle.present ? vec3(view.vehicle.position)+turn*drive->headlights[i]
                                                    : drive->origin+drive->headlights[i];
            lit.lights[index] = glm::vec4(place,view.vehicle.headlights ? 9.f : 0.f);
            lit.lightCones[index] = glm::vec4(glm::normalize(turn*vec3(1,-.105f,0)),lit.lightCones[index].w);
        }
    }
    const auto vp = area.width ? area : inner;
    const auto output = area.width ? area : shown;
    const bool rebuilt = !feedFrame && upscale != Upscale::Off;
    // A cena vai para `screen` quando o editor a mostra numa imagem; feeds têm alvo próprio.
    const bool toScreen = framed && !area.width;
    const vk::Image sceneImage = toScreen ? vk::Image(screen.handle) : target;
    const vk::ImageView sceneView = toScreen ? *screen.view : targetView;
    // Tamanho do alvo de apresentação, do feed ou da janela: usado pela interface e pela captura.
    const auto surface = area.width ? area : extent;
    auto& overdraw = scene.pipelines.values[size_t(Pass::Overdraw)];
    auto& debugLines = scene.pipelines.values[size_t(Pass::DebugLines)];
    const bool countOverdraw = view.debug == 8;
    if (countOverdraw && !overdraw) overdraw = scene.createPipeline(gpu,Pass::Overdraw);
    if ((view.debug == 9 || view.debug == 11 || view.debug == 12) && !debugLines)
        debugLines = scene.createPipeline(gpu,Pass::DebugLines);
    if (rebuilt)
        for (auto pass : {Pass::Motion,Pass::Moving,Pass::MovingActors,Pass::Reconstructed})
            if (auto& pipeline = scene.pipelines.values[size_t(pass)]; !pipeline)
                pipeline = scene.createPipeline(gpu,pass,format.format);
    if (view.debug == 12) prepareStructure(view.overlay);
    auto cmd = frame.cmd;
    cmd.reset();
    cmd.begin({.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
    const bool traceShadows = shadowTracing && !feedFrame;
    const bool detailed = frame.detailed = profiling || detailing;
    cmd.resetQueryPool(*frame.timestamps, 0, traceShadows ? shadowStamps : detailed ? effectStamps : stamps);
    if (traceShadows) frame.shadowTrace = {};
    auto mark = [&](Effect effect, uint32_t group = 0) {
        if (detailed || group)
            cmd.writeTimestamp2(Stage::eBottomOfPipe, *frame.timestamps, detailed ? uint32_t(effect)+1 : group);
    };
    cmd.writeTimestamp2(Stage::eBottomOfPipe, *frame.timestamps, 0);
    if (edit && !edit->uploads.empty()) uploadEdits(cmd);
    if (actors || rubble) {
        Span span(Slice::Geometry);
        if (deform) deform->record(gpu,cmd,*actors,frame.characters,base);
        scene.movingTurn = uint32_t(serial%3);
        if (rubble) frame.debris.upload(gpu,rubble->vertices(),rubble->indices(),Rubble::maxVertices,Rubble::maxIndices,base);
        const WorldMesh* next[] = {deform ? &frame.characters.mesh : nullptr, rubble ? &frame.debris : nullptr};
        // Sombras e sonda só se refazem pelo que mudou. O feed olha de outro ponto e sempre suja.
        bool stir[] = {true,true};
        if (!feedFrame) {
            if (deform) {
                auto& seen = stirred.bodies;
                seen.put(base);
                seen.put(actors->indexRevision());
                for (const auto& body : actors->bodies()) {
                    seen.put(body.deformation);
                    seen.put(body.bands);
                    seen.put(body.bounds);
                    seen.put(body.unseen);
                    seen.put(body.own);
                }
                seen.put(actors->palette());
            }
            if (rubble) {
                stirred.rubble.put(base);
                stirred.rubble.put(rubble->vertices());
            }
            // Uma malha que acaba de entrar conta como mudança, mesmo com os mesmos dados.
            const bool posed = stirred.bodies.take() || (!scene.worldMeshes[0] && next[0]);
            const bool fallen = stirred.rubble.take() || (!scene.worldMeshes[1] && next[1]);
            if (posed || fallen) probePending |= ProbeBodies;
            // O mapa de 72 m só aceita quem se move num quadro em cada três: três quadros cobrem a vez de todos.
            if (posed || view.eye != stirred.eye) stirred.settle = 3;
            stirred.eye = view.eye;
            stir[0] = stirred.settle > 0;
            if (stir[0]) --stirred.settle;
            stir[1] = fallen;
        }
        for (auto i : {0,1}) if (stir[i]) scene.dirty(scene.worldMeshes[i],i == 0 ? &view.eye : nullptr);
        scene.worldMeshes[0] = next[0];
        scene.worldMeshes[1] = next[1];
        for (auto i : {0,1}) if (stir[i]) scene.dirty(scene.worldMeshes[i],i == 0 ? &view.eye : nullptr);
    }
    mark(Characters);
    frame.bloom.prepare(cmd);
    fog->prepare(cmd,frame.fog);
    if (!feedFrame) fog->prepare(cmd,frames[(serial+1)%2].fog); // Histórico da névoa.
    if (!feedFrame) uploadFeeds(cmd);
    if (!feedFrame && !rebuilt && !historyReady) {
        auto& previousImage = frames[(serial + 1) % 2].history;
        transition(cmd, previousImage.handle, previousImage.range, Layout::eUndefined, sampled,
                   Stage::eNone, {}, Stage::eFragmentShader, Access::eShaderSampledRead);
    }
    cmd.bindDescriptorSets(vk::PipelineBindPoint::eGraphics, *scene.layout, 0, frame.set, {});
    // Até os lotes da casa usam o shader de instâncias. Inicializar o bloco
    // também nos quadros que reaproveitam todas as sombras e reflexões.
    static constexpr std::array<float,24> placement{};
    cmd.pushConstants(*scene.layout,vk::ShaderStageFlagBits::eVertex,0,sizeof(placement),placement.data());
    // A direção da fonte acompanha o período a cada quadro. Para o movimento
    // pequeno do linho, limitar o custo dos mapas, em especial das seis faces.
    auto stale = [&](double time, double hz) { return view.time < time || view.time - time >= 1. / hz; };
    bool moving = view.motion != previous.motion;
    if (moving) {
        scene.place(view.motion,previous.motion);
        for (auto& f : frames) f.beamTime = -1;
    }
    // As peças residentes mudam de lugar com o chassi; nas casas em setores só giram em torno do pivô.
    if (drive && scene.placeRig(view.eye))
        for (auto& f : frames) f.beamTime = -1;
    for (size_t i = 0; !drive && i < std::min(room.vehicle.size(),maxRig); ++i) {
        if (partAngle(room.vehicle[i],view.vehicle) == partAngle(room.vehicle[i],previous.vehicle)) continue;
        const Bounds box{room.vehicle[i].pivot,glm::vec3(rigReach)};
        scene.dirtySun(box);
        scene.dirtyLamp(box);
        scene.dirtyFixed(box);
        for (auto& f : frames) f.beamTime = -1;
    }
    // No editor, tirar o ajuste de posição devolve o abajur ao lugar do modelo.
    // Com casas em setores, a casa principal pode ter mudado de lugar ou saído: vale a luz dela na cena.
    const vec3 bulb = scene.studio.finish.flags.z & 2 ? vec3(scene.studio.finish.lamp) :
        !room.motionSlots.empty() && room.mainLight >= 0 ? vec3(room.lights[room.mainLight]) :
        edit ? edit->lamp : scene.header.lamp;
    if (scene.header.lamp != bulb) {
        scene.header.lamp = bulb;
        scene.lampTime = -1;
    }
    if (!feedFrame) react(cmd,view);
    auto weights = view.daylight;
    auto direction = glm::normalize(weights.x*sunFor(room,scene.header,0) + weights.y*sunFor(room,scene.header,1) +
                                    weights.z*sunFor(room,scene.header,2));
    const auto now = SDL_GetTicksNS();
    float dt = std::min(.1f, float((now - lastFrame)*1e-9));
    lastFrame = now;
    // A vista pulou: nada entra ou sai aos poucos.
    const bool jumped = !historyReady || !view.sameHistory(previous) || glm::distance(view.eye,previous.eye) > 2.f;
    if (scene.sectors.active() && !feedFrame) {
        Span span(Slice::Streaming);
        scene.sectors.pose(slotted(room,view.motion));
        scene.sectors.stream(cmd,view.eye,sectorScale(),dt,serial,jumped,streamingLens(view.eye,view),
                             view.eye-previous.eye);
        for (const auto& box : scene.sectors.changed) {
            scene.dirtySun(box);
            scene.dirtyLamp(box);
            scene.dirtyFixed(box);
        }
        if (!scene.sectors.changed.empty()) probePending |= ProbeSectors;
        scene.sectors.changed.clear();
    }
    mark(SectorStreaming);
    const auto stampMap = [&](uint32_t map, uint32_t pixels) {
        if (!traceShadows) return;
        if (pixels) frame.shadowTrace.pixels[map] = pixels;
        cmd.writeTimestamp2(Stage::eBottomOfPipe, *frame.timestamps, effectStamps+2*map+uint32_t(pixels == 0));
    };
#ifdef VIGILIA_DEVELOPMENT
    static const bool exactSun = [] {
        const char* value = std::getenv("VIGILIA_SOMBRAS_SOL_EXATAS");
        const bool exact = value && std::strcmp(value,"1") == 0;
        if (exact || shadowTraceEnabled())
            std::fprintf(stderr,"[sombras solares] política: %s\n",exact ? "exata (controle)" : "meio texel");
        return exact;
    }();
#else
    constexpr bool exactSun = false;
#endif
    const bool lightMoved = exactSun ? direction != scene.sun.direction : scene.sun.lightMoved(direction);
    if (exactSun && lightMoved) probePending |= ProbeShadows;
    if (scene.sectors.active() || lightMoved ||
        (view.shadows && (moving || !previous.shadows || stale(scene.sunTime,60)))) {
        if (scene.castSun(cmd, direction, view.eye, view.time, jumped && !feedFrame,exactSun,frame.plants,stampMap))
            probePending |= ProbeShadows;
    }
    if (traceShadows) for (uint32_t map = 0; map < ShadowTrace::maps; ++map)
        if (!frame.shadowTrace.pixels[map]) {
            cmd.writeTimestamp2(Stage::eBottomOfPipe, *frame.timestamps, effectStamps+2*map);
            cmd.writeTimestamp2(Stage::eBottomOfPipe, *frame.timestamps, effectStamps+2*map+1);
        }
    mark(Sun);
    if (!feedFrame) {
        const float outside = room.zone(localView.eye) ? 0.f : 1.f, step = dt/1.2f;
        outdoors = jumped ? outside : std::clamp(outside,outdoors-step,outdoors+step);
    }
    auto data = camera(view, dt, area);
    if (view.climate) data.localClimate.z = coverAvailable;
    if (climate) {
        if (!feedFrame) climate->record(gpu,cmd,view,dt,serial,uint32_t(frames.size()));
        const auto sample = climate->sample();
        data.climateState = sample.state;
        data.climateSlots = sample.slots;
        data.climateLight = sample.light;
        data.climateLight.w = view.climate ? view.climate->moonLight : 0.f;
    }
    data.sun = {direction,float(view.shadows)}; // A luz é contínua; só os mapas têm tolerância de meio texel.
    float ground = FLT_MAX;
    if (const auto& grid = room.heightGrid; grid && scene.sectors.active() && scene.camera.horizon.enabled) {
        const glm::dvec2 under(view.eye.x,view.eye.z);
        // Sem a página, espera por ela sem segurar o quadro: até lá só valem as cristas à frente.
        if (grid->availability(under) != HeightGrid::Availability::Ready) grid->prefetch(under);
        else if (const auto floor = grid->sample(under)) ground = floor->height;
    }
    // Alcance das rampas de plantShown, em shadow.vert.slang.
    scene.clearing = view.clearing.w > 0 ?
        std::max(2.f,glm::distance(view.eye,vec3(view.clearing))+.9f) : 0.f;
    scene.select(data.viewProjection,view.eye,output,ground);
    scene.lights.choose(room,view,Frustum(data.viewProjection),scene.sectors.active() ? scene.sectors.view() : FLT_MAX,dt,jumped);
    {
        Span span(Slice::Streaming);
        const auto visible = [&](auto&& want) {
            auto request = [&](const auto& batch, const Bounds& bounds) {
                want(batch.layer,bounds);
                const uint32_t count = batch.flags >> 24;
                if (!count) return;
                const auto d = glm::max(glm::abs(bounds.center-view.eye)-bounds.half,vec3(0));
                if (glm::dot(d,d) > 64.f) return;
                const uint32_t first = (batch.flags >> 16) & 255;
                for (uint32_t j = 0; j < count; ++j) want(first+j,bounds);
            };
            for (size_t i = 0; i < scene.batches.size(); ++i) {
                if (scene.camera.status[i] == Visibility::Visible) request(scene.batches[i],scene.bounds[i]);
            }
            for (const auto& s : scene.sectors.seen) {
                const auto& b = scene.sectors.batch(s.batch);
                request(b,{b.center,b.half});
            }
        };
        scene.streamTextures(cmd,data,view.eye,!feedFrame,visible);
    }
    mark(Streaming);
    if (scene.lampTime < 0 || (data.lamp.w > 0 && view.shadows &&
        (moving || view.bulbOffset != scene.cachedBulb || stale(scene.lampTime,30))))
        scene.castLamp(cmd, view.bulbOffset, view.time);
    mark(MainLamp);
    const bool traced = rays && view.rays && view.reflections && !feedFrame && !countOverdraw;
    if (view.shadows && scene.castFixed(cmd, room, view.eye, data.viewProjection, dt, !feedFrame, jumped, traced))
        probePending |= ProbeShadows;
    scene.lights.write(room,view.eye,scene.cubeOf,scene.cubeStrength,view.shadows,frame.lights);
    data.lightGrid = scene.lights.grid();
    mark(Lamp);
    if (view.flashlight && view.shadows && (frame.cachedBeam != data.flashVP || stale(frame.beamTime,60))) {
        frame.cachedBeam = data.flashVP;
        frame.beamTime = view.time;
        transition(cmd, frame.beam.handle, frame.beam.range, Layout::eUndefined, Layout::eDepthStencilAttachmentOptimal,
                   Stage::eNone, {}, depthStages, Access::eDepthStencilAttachmentWrite);
        const auto from = glm::inverse(data.flashVP) * glm::vec4(0,0,1,0);
        scene.light.gather(scene.batches,scene.bounds,glm::vec3(from)/from.w,.06f,15.f);
        scene.cast(cmd, *frame.beam.view, beamSize, data.flashVP, {}, &scene.light);
        readable(cmd, frame.beam);
    } else if (!frame.beamReady) {
        transition(cmd, frame.beam.handle, frame.beam.range, Layout::eUndefined, sampled,
                   Stage::eNone, {}, Stage::eFragmentShader, Access::eShaderSampledRead);
    }
    frame.beamReady = true;
    mark(Beam);
    // A sonda não inclui a lanterna. O que muda aos poucos entra uma face por quadro, a 8 Hz com movimento por perto e a
    // 2 Hz na rua parada; trocas de efeito, de cômodo e o ataque de um relâmpago refazem as seis na hora.
    bool flash = view.lightning != previous.lightning;
    const bool indoors = glm::vec3(data.probeExtent) != glm::vec3(0);
    const float travelled = indoors ? 0.f : glm::distance(view.eye,scene.probeCenter);
    bool changedRoom = indoors != scene.probeIndoors || travelled > 10.f ||
        (indoors && glm::vec3(data.probeCenter) != scene.probeCenter);
    // No editor o relógio fica parado: corte de hora ou clima e edição de luz ou acabamento refazem o reflexo.
    bool cut = !view.sameHistory(previous) || glm::distance(view.daylight,previous.daylight) > .1f || std::abs(view.rain-previous.rain) > .1f;
    if (edit && (room.lights != probed.lights || room.lightColors != probed.colors || room.lightCones != probed.cones ||
                 std::memcmp(&data.finish,&probed.finish,sizeof(data.finish)) != 0)) {
        probed = {room.lights,room.lightColors,room.lightCones,data.finish};
        cut = true;
    }
    // Com o relógio parado, nenhuma captura periódica corrige: o que a sonda lê e mudou pede a sua.
    if (!feedFrame) {
        auto& seen = probeInputs;
        seen.put(data.lamp);
        seen.put(data.sun);
        seen.put(data.effects);
        seen.put(data.air.x); // Tempo e rajada; o resto de `air` é a lente.
        seen.put(data.air.w);
        seen.put(data.daylight);
        seen.put(data.climateState.w);
        seen.put(data.localClimate.x);
        seen.put(data.localWind);
        seen.put(view.climate ? weatherCover.version() : uint64_t{0});
        seen.put(glm::vec3(data.weather.x,data.weather.y,data.weather.w));
        seen.put(data.motion);
        for (const auto& pose : scene.rig) { seen.put(pose.turn); seen.put(pose.at); }
        seen.put(data.exterior);
        seen.put(data.debug);
        seen.put(data.finish);
        seen.put(data.lampColor);
        seen.put(data.bounce);
        seen.put(data.volumeLight.data(),scene.volumes.size()*sizeof(data.volumeLight[0]));
        for (const auto& item : scene.lights.lit()) {
            seen.put(item.power);
            seen.put(room.lights[item.light]);
            seen.put(room.lightColors[item.light]);
            seen.put(room.lightCones[item.light]);
        }
        seen.put(scene.stream.uploads);
        seen.put(scene.stream.evictions);
        seen.put(scene.highTextures.uploads);
        seen.put(scene.highTextures.evictions);
        if (seen.take()) probePending |= ProbeInputs;
    }
    uint32_t cause = probeTime < 0 ? uint32_t(ProbeForced) : 0u;
    if (view.reflections) {
        if (changedRoom || cut || !previous.reflections || view.lamp != previous.lamp ||
            view.circuits != previous.circuits || view.shadows != previous.shadows || view.indirect != previous.indirect ||
            view.ao != previous.ao || (view.lamp && view.bulbOffset != previous.bulbOffset)) cause |= ProbeState;
        if (travelled > 3.f) cause |= ProbeTravel;
        if (stale(probeTime,moving ? 16 : indoors || scene.livelyAround(view.eye) ? 8 : 2)) cause |= ProbeCadence;
        if (flash && (view.lightning == 0 || stale(probeTime,30))) cause |= ProbeLightning;
        if (!feedFrame && view.time == previous.time) {
            cause |= probePending;
            // A difusa varia com o calendário parado; comparar com a última captura, não com o quadro anterior.
            if (data.climateState.w != 0.f && glm::vec3(data.climateLight) != probeSky.diffuse) {
                if (data.climateState.x == data.climateState.y) cause |= ProbeInputs;
                else if (now - probeSky.at >= SDL_NS_PER_SECOND / (moving ? 16u : 8u)) cause |= ProbeCadence;
            }
        }
    }
    // Com o relógio parado, só o deslocamento da vista pode esperar as seis faces.
    const bool whole = feedFrame || (cause & (ProbeForced | ProbeState | ProbeLightning)) ||
                       (view.time == previous.time && cause != ProbeTravel);
    auto& probing = scene.capture;
    if (!view.reflections && !cause) probing.face = 6;
    if (!whole && probing.face < 6) cause = 0; // A captura em curso termina antes de outra começar.
    // As faces desenhadas em quadros seguidos partem do mesmo ponto.
    if (!cause && !feedFrame && probing.face < 6 && !indoors) data.probeCenter = {probing.center,data.probeCenter.w};
    std::memcpy(frame.uniforms.mapped, &data, sizeof(data));
    check(vmaFlushAllocation(frame.uniforms.allocator, frame.uniforms.memory, 0, sizeof(data)));
    if (cause) {
        probeTime = view.time;
        // A imagem da interface usa a mesma reserva: a captura interrompida recomeça no próximo quadro.
        probePending = feedFrame ? probePending | (probing.face < 6 ? ProbeInputs : 0u) : 0u;
        if (traceShadows) frame.shadowTrace.probeCause = cause;
        const auto sky = data.climateState.w != 0.f ? glm::vec3(data.climateLight) :
            (weights.x*skyColor(0) + weights.y*skyColor(1) + weights.z*skyColor(2)) *
                glm::mix(vec3(1),vec3(.46,.56,.68),view.rain);
        const auto gain = data.finish.flags.w ? data.finish.exterior.x : 1.f;
        const vec3 center(data.probeCenter), open = gain * (sky + view.lightning * vec3(2.15,3.25,5.1));
        if (whole) scene.reflectRoom(cmd,center,open,indoors);
        else probing = {center,open,0,indoors};
        if (!feedFrame) probeSky = {glm::vec3(data.climateLight),now};
    }
    if (!feedFrame && probing.face < 6) scene.reflectFace(cmd);
    mark(Probe,1);

    transition(cmd, frame.depth.handle, frame.depth.range, Layout::eUndefined, Layout::eDepthStencilAttachmentOptimal,
               Stage::eNone, {}, depthStages, Access::eDepthStencilAttachmentWrite);
    vk::RenderingAttachmentInfo buffers[] = {colorTarget(cmd,frame.radiance,true),
        colorTarget(cmd,frame.surfaces,true), colorTarget(cmd,frame.pigments,true)};
    vk::RenderingAttachmentInfo depth{.imageView = *frame.depth.view, .imageLayout = Layout::eDepthStencilAttachmentOptimal,
        .loadOp = vk::AttachmentLoadOp::eClear, .storeOp = vk::AttachmentStoreOp::eStore,
        .clearValue = vk::ClearDepthStencilValue{0.f,0}};
    vk::RenderingInfo info{.renderArea = {{0,0}, vp}, .layerCount = 1,
        .colorAttachmentCount = 3, .pColorAttachments = buffers, .pDepthAttachment = &depth};
    if (!countOverdraw) {
        cmd.beginRendering({.renderArea = info.renderArea, .layerCount = 1, .pDepthAttachment = &depth});
        viewport(cmd, vp);
        scene.drawDepth(cmd, data.viewProjection, frame.plants);
        cmd.endRendering();
        vk::MemoryBarrier2 near{.srcStageMask = depthStages, .srcAccessMask = Access::eDepthStencilAttachmentWrite,
            .dstStageMask = depthStages,
            .dstAccessMask = Access::eDepthStencilAttachmentRead | Access::eDepthStencilAttachmentWrite};
        cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &near});
        cmd.pushConstants(*scene.layout,vk::ShaderStageFlagBits::eVertex,0,sizeof(placement),placement.data());
        depth.loadOp = vk::AttachmentLoadOp::eLoad;
    }
    cmd.beginRendering(info);
    viewport(cmd, vp);
    if (!countOverdraw) {
        // Antes da casa, que já tem a profundidade: ela não sombreia o que um corpo encobre.
        scene.drawActors(cmd,data.viewProjection,scene.pipelines[Pass::Actors],scene.camera);
        cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, scene.pipelines[Pass::Surfaces]);
        cmd.setCullMode(vk::CullModeFlagBits::eNone);
        scene.bindGeometry(cmd);
        scene.drawVisible(cmd, data.viewProjection, Pass::Surfaces, 0, nullptr, &frame.plants, true);
    }
    cmd.endRendering();
    mark(Materials);
    const bool foggy = view.debug == 0 && view.atmosphere, paned = scene.header.indices > scene.header.opaqueIndices,
        glazed = paned || (scene.sectors.active() && scene.sectors.panesVisible());
    if (view.debug == 0 && glazed) fog->keepOpaque(cmd,frame.depth,frame.fog,vp);
    // O vidro altera a profundidade e o material, preservando a radiância do fundo.
    if (!countOverdraw && glazed) {
        vk::MemoryBarrier2 keep{.srcStageMask = depthStages | render,
            .srcAccessMask = Access::eDepthStencilAttachmentWrite | write,
            .dstStageMask = depthStages | render,
            .dstAccessMask = Access::eDepthStencilAttachmentRead | Access::eDepthStencilAttachmentWrite |
                             Access::eColorAttachmentRead | write};
        cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &keep});
        depth.loadOp = buffers[1].loadOp = buffers[2].loadOp = vk::AttachmentLoadOp::eLoad;
        info.colorAttachmentCount = 2;
        info.pColorAttachments = buffers+1;
        cmd.beginRendering(info);
        cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, scene.pipelines[Pass::Glass]);
        if (paned) cmd.drawIndexed(scene.header.indices-scene.header.opaqueIndices,1,scene.header.opaqueIndices,0,0);
        if (scene.sectors.active()) scene.sectors.drawPanes(cmd);
        cmd.endRendering();
    }
    readable(cmd, frame.depth);
    readable(cmd, frame.radiance);
    readable(cmd, frame.surfaces);
    readable(cmd, frame.pigments);
    mark(Glass,2);
    if (foggy) {
        if (feedFrame) frame.fog.written = UINT32_MAX;
        fog->survey(room,scene.studio.ambients,localView.motion,localView.eye,feedFrame);
        const bool continues = !feedFrame && historyReady && view.sameHistory(previous) && data.meter.w > 0 && view.lamp == previous.lamp &&
            view.mains == previous.mains && view.circuits == previous.circuits && view.shadows == previous.shadows &&
            view.flashlight == previous.flashlight && glm::distance(view.eye-carried,previous.eye) < .45f &&
            glm::dot(view.forward,previous.forward) > .95f &&
            bool(view.climate) == bool(previous.climate) &&
            (!view.climate || (std::abs(view.climate->visibility-previous.climate->visibility) <= 25.f &&
                weatherExposed(room,localView.eye) == weatherExposed(room,previous.eye-base)));
        fog->record(cmd,frame.set,data,frame.fog,continues ? &frames[(serial+1)%2].fog : nullptr,serial,glazed,feedFrame);
    }
    mark(FogPass);
    if (traced) rays->record(cmd,scene,view,actors,deform ? &frame.characters : nullptr,frame.set,serial);
    mark(Reflection);

    auto lit = colorTarget(cmd, frame.lit, countOverdraw);
    info.pDepthAttachment = nullptr;
    info.colorAttachmentCount = 1;
    info.pColorAttachments = &lit;
    cmd.beginRendering(info);
    if (countOverdraw) {
        cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, *overdraw);
        scene.bindGeometry(cmd);
        scene.drawVisible(cmd, data.viewProjection, Pass::Surfaces, 0, nullptr, &frame.plants);
        scene.drawActors(cmd,data.viewProjection,{},scene.camera);
        if (scene.header.indices > scene.header.opaqueIndices)
            cmd.drawIndexed(scene.header.indices-scene.header.opaqueIndices,1,scene.header.opaqueIndices,0,1);
    } else {
        if (traced) rays->light(cmd,serial);
        else cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, scene.pipelines[Pass::Lighting]);
        cmd.draw(3,1,0,0);
    }
    cmd.endRendering();
    if (view.body && !room.mirrors.empty() && view.reflections && view.debug == 0 && !traced &&
        !countOverdraw && !feedFrame) {
        mirrorBodies(cmd,frame,data,view,vp);
        cmd.pushConstants(*scene.layout,vk::ShaderStageFlagBits::eVertex,0,sizeof(placement),placement.data());
    }
    mark(Lighting);
    const bool televisionDrawn = view.debug == 0 && !countOverdraw && !view.televisions.empty();
    if (televisionDrawn) {
        vk::MemoryBarrier2 litReady{.srcStageMask = render, .srcAccessMask = write,
            .dstStageMask = render, .dstAccessMask = write | Access::eColorAttachmentRead};
        cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &litReady});
        transition(cmd, frame.depth.handle, frame.depth.range, sampled,
                   Layout::eDepthStencilAttachmentOptimal, Stage::eFragmentShader, Access::eShaderSampledRead,
                   depthStages, Access::eDepthStencilAttachmentRead | Access::eDepthStencilAttachmentWrite);
        vk::RenderingAttachmentInfo tvColor{.imageView = *frame.lit.view,
            .imageLayout = Layout::eColorAttachmentOptimal, .loadOp = vk::AttachmentLoadOp::eLoad,
            .storeOp = vk::AttachmentStoreOp::eStore};
        vk::RenderingAttachmentInfo tvDepth{.imageView = *frame.depth.view,
            .imageLayout = Layout::eDepthStencilAttachmentOptimal, .loadOp = vk::AttachmentLoadOp::eLoad,
            .storeOp = vk::AttachmentStoreOp::eStore};
        vk::RenderingInfo television{.renderArea = {{0,0}, vp}, .layerCount = 1,
            .colorAttachmentCount = 1, .pColorAttachments = &tvColor, .pDepthAttachment = &tvDepth};
        cmd.beginRendering(television);
        cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, scene.pipelines[Pass::Television]);
        for (const auto& screen : view.televisions) {
            const std::array<glm::vec4,3> block{glm::vec4{screen.center,screen.powered ? 1.f : 0.f},
                glm::vec4{screen.right,screen.bulge},glm::vec4{screen.up,float(screen.channel)}};
            cmd.pushConstants(*scene.layout,vk::ShaderStageFlagBits::eVertex,0,sizeof(block),block.data());
            cmd.draw(6*8*8,1,0,0);
        }
        // Os passes seguintes leem Placement no mesmo intervalo.
        cmd.pushConstants(*scene.layout,vk::ShaderStageFlagBits::eVertex,0,sizeof(placement),placement.data());
        cmd.endRendering();
        readable(cmd, frame.depth);
    }
    {
        vk::MemoryBarrier2 litReady{.srcStageMask = render, .srcAccessMask = write,
            .dstStageMask = render, .dstAccessMask = write | Access::eColorAttachmentRead};
        cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &litReady});
    }
    lit.loadOp = vk::AttachmentLoadOp::eLoad;
    cmd.beginRendering(info);
    if (view.debug == 0 && view.atmosphere) {
        cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, scene.pipelines[Pass::Dust]);
        cmd.draw(6,dust::breachFirst,0,0); // 3072 ambiente + 512 lanterna
    } else if (view.debug == 9 || view.debug == 11 || view.debug == 12) {
        uint32_t vertices = view.debug == 12 ? structureVertices : prepareWires(frame,view);
        if (vertices) {
            const auto& buffer = view.debug == 12 ? *structure : *frame.wires;
            cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, *debugLines);
            cmd.bindVertexBuffers(0,vk::Buffer(buffer.handle),vk::DeviceSize(0));
            cmd.draw(vertices,1,0,0);
        }
    }
    cmd.endRendering();
    if (view.debug == 0 && !countOverdraw && (!scene.studio.instances.empty() || scene.glassVisible())) {
        // O lit precisa estar visível para o blend sobre o HDR já formado.
        vk::MemoryBarrier2 litReady{.srcStageMask = render, .srcAccessMask = write,
            .dstStageMask = render, .dstAccessMask = write | Access::eColorAttachmentRead};
        cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &litReady});
        transition(cmd, frame.depth.handle, frame.depth.range, sampled,
                   Layout::eDepthStencilAttachmentOptimal, Stage::eFragmentShader, Access::eShaderSampledRead,
                   depthStages, Access::eDepthStencilAttachmentRead | Access::eDepthStencilAttachmentWrite);
        vk::RenderingAttachmentInfo litLoad{.imageView = *frame.lit.view,
            .imageLayout = Layout::eColorAttachmentOptimal, .loadOp = vk::AttachmentLoadOp::eLoad,
            .storeOp = vk::AttachmentStoreOp::eStore};
        vk::RenderingAttachmentInfo depthLoad{.imageView = *frame.depth.view,
            .imageLayout = Layout::eDepthStencilAttachmentOptimal, .loadOp = vk::AttachmentLoadOp::eLoad,
            .storeOp = vk::AttachmentStoreOp::eStore};
        vk::RenderingInfo transparent{.renderArea = {{0,0}, vp}, .layerCount = 1,
            .colorAttachmentCount = 1, .pColorAttachments = &litLoad, .pDepthAttachment = &depthLoad};
        cmd.beginRendering(transparent);
        cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, scene.pipelines[Pass::Blend]);
        scene.drawBlend(cmd, data.viewProjection);
        cmd.endRendering();
        readable(cmd, frame.depth);
    }
    if (view.debug == 0 && !countOverdraw && view.atmosphere) {
        // Sem alvo de profundidade: dust.frag lê o depthMap e apaga o que está atrás.
        vk::MemoryBarrier2 litReady{.srcStageMask = render, .srcAccessMask = write,
            .dstStageMask = render, .dstAccessMask = write | Access::eColorAttachmentRead};
        cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &litReady});
        cmd.beginRendering(info);
        cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, scene.pipelines[Pass::DustCloud]);
        cmd.draw(6,dust::breachInstances,0,dust::breachFirst); // 30*8 partículas
        cmd.endRendering();
    }
    readable(cmd, frame.lit, Stage::eFragmentShader | Stage::eComputeShader);
    mark(Dust,3);

    if (view.debug == 0 && view.autoExposure) {
        // O estado de adaptação é único para os dois quadros em voo.
        vk::MemoryBarrier2 adapt{.srcStageMask = Stage::eFragmentShader | Stage::eComputeShader,
            .srcAccessMask = Access::eShaderStorageRead | Access::eShaderStorageWrite,
            .dstStageMask = Stage::eComputeShader,
            .dstAccessMask = Access::eShaderStorageRead | Access::eShaderStorageWrite};
        cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &adapt});
        cmd.bindPipeline(vk::PipelineBindPoint::eCompute, scene.pipelines[Pass::Meter]);
        cmd.bindDescriptorSets(vk::PipelineBindPoint::eCompute, *scene.layout, 0, frame.set, {});
        cmd.dispatch(1,1,1);
        vk::MemoryBarrier2 expose{.srcStageMask = Stage::eComputeShader, .srcAccessMask = Access::eShaderStorageWrite,
            .dstStageMask = Stage::eFragmentShader, .dstAccessMask = Access::eShaderStorageRead};
        cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &expose});
    }
    mark(Meter);
    frame.measured = view.gauge && view.debug == 0 && !feedFrame;
    if (frame.measured) measure(gpu,cmd,frame.depth,vp,frame.centre);
    if (view.debug == 0 && view.focus.aperture > 0) {
        // Lente fina: o raio do desfoque varia com 1/distância, que é linear na profundidade guardada.
        const float a = data.projection.x, b = data.projection.y;
        const float reach = view.focus.aperture*data.air.z*float(vp.height)/8;
        const float turn = data.meter.w > 0 ? float(serial*3%8)/8*glm::radians(60.f) : 0.f;
        defocus->record(gpu,cmd,frame.defocus,frame.lit,frame.depth,vp,
            {{reach/view.focus.distance+reach*a/b,-reach/b}, {}, std::min(float(vp.height)/120,float(Defocus::block)),
             float(view.focus.front), turn});
        cmd.bindDescriptorSets(vk::PipelineBindPoint::eGraphics, *scene.layout, 0, frame.set, {});
        viewport(cmd, vp);
    }
    mark(DefocusPass);
    if (view.debug == 0 && data.bloom.y > 0.f) {
        frame.bloom.record(cmd, *frame.lit.view, vp, frame.uniforms.handle, scene.exposure.handle);
        // O bloom tem layout e área próprios; a resolução volta aos da cena.
        cmd.bindDescriptorSets(vk::PipelineBindPoint::eGraphics, *scene.layout, 0, frame.set, {});
        viewport(cmd, vp);
    }
    mark(BloomPass);
    if (rebuilt) reconstruct(frame,view,data,dt);

    transition(cmd, sceneImage, colorRange, Layout::eUndefined, Layout::eColorAttachmentOptimal,
               toScreen ? render | Stage::eFragmentShader : render, {}, render, write);
    vk::RenderingAttachmentInfo outputs[2] = {
        {.imageView = sceneView, .imageLayout = Layout::eColorAttachmentOptimal,
         .loadOp = vk::AttachmentLoadOp::eDontCare, .storeOp = vk::AttachmentStoreOp::eStore}};
    if (!rebuilt) outputs[1] = colorTarget(cmd, frame.history);
    info.renderArea = vk::Rect2D{{0,0}, output};
    info.pColorAttachments = outputs;
    info.colorAttachmentCount = rebuilt ? 1 : 2;
    cmd.beginRendering(info);
    viewport(cmd, output);
    cmd.bindPipeline(vk::PipelineBindPoint::eGraphics, scene.pipelines[rebuilt ? Pass::Reconstructed : Pass::Resolve]);
    cmd.draw(3,1,0,0);
    cmd.endRendering();
    if (!rebuilt) readable(cmd, frame.history);
    previous = view;
    historyReady = true;
    if (!feedFrame) edited = false;
    if (panel) {
        if (toScreen) {
            // A cena já está em `screen`: a swapchain é limpa e a imagem entra pelo ImGui.
            transition(cmd, screen.handle, colorRange, Layout::eColorAttachmentOptimal, sampled,
                       render, write, Stage::eFragmentShader, Access::eShaderRead);
            transition(cmd, target, colorRange, Layout::eUndefined, Layout::eColorAttachmentOptimal,
                       render, {}, render, write);
            outputs[0] = {.imageView = targetView, .imageLayout = Layout::eColorAttachmentOptimal,
                .loadOp = vk::AttachmentLoadOp::eClear, .storeOp = vk::AttachmentStoreOp::eStore};
        } else {
            transition(cmd, target, colorRange, Layout::eColorAttachmentOptimal, Layout::eColorAttachmentOptimal,
                       render, write, render, write | Access::eColorAttachmentRead);
            outputs[0].loadOp = vk::AttachmentLoadOp::eLoad;
        }
        info.renderArea = vk::Rect2D{{0,0}, surface};
        info.colorAttachmentCount = 1;
        cmd.beginRendering(info);
        ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), cmd);
        cmd.endRendering();
    }
    mark(Resolve,4);
    if (capture) {
        transition(cmd, target, colorRange, Layout::eColorAttachmentOptimal, Layout::eTransferSrcOptimal,
                   render, write, Stage::eTransfer, Access::eTransferRead);
        vk::BufferImageCopy region{.imageSubresource = {Aspect::eColor,0,0,1}, .imageExtent = {surface.width,surface.height,1}};
        cmd.copyImageToBuffer(target, Layout::eTransferSrcOptimal, capture->handle, region);
        vk::MemoryBarrier2 host{.srcStageMask = Stage::eTransfer, .srcAccessMask = Access::eTransferWrite,
            .dstStageMask = Stage::eHost, .dstAccessMask = Access::eHostRead};
        cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &host});
        if (present) transition(cmd, target, colorRange, Layout::eTransferSrcOptimal, Layout::ePresentSrcKHR,
                   Stage::eTransfer, Access::eTransferRead, Stage::eNone, {});
    } else if (present) {
        transition(cmd, target, colorRange, Layout::eColorAttachmentOptimal, Layout::ePresentSrcKHR,
                   render, write, Stage::eNone, {});
    }
    cmd.end();
}

Renderer::Renderer(SDL_Window* window, std::shared_ptr<GPU> gpu, bool capture, EditMesh* edit,
                   const char* package, const Actors* actors, const std::function<void()>& pump)
    : state(std::make_shared<State>(window,std::move(gpu),capture,edit,package,actors,pump)) {
    auto& data = state->active->header;
    initial = {data.eye, glm::normalize(data.target - data.eye)};
    initial.motion.fill({1,0,0,0});
    metrics.adapter = state->gpu.properties.deviceName.data();
    metrics.triangles = data.indices / 3;
    metrics.width = state->extent.width;
    metrics.height = state->extent.height;
    metrics.innerWidth = state->inner.width;
    metrics.innerHeight = state->inner.height;
    refreshMemory();
}
Renderer::~Renderer() = default;

Renderer::Renderer(Renderer& source, const Room& authored)
    : state(source.state), draft(std::make_shared<Draft>()), residence(std::make_shared<Room>(authored)) {
    // A malha anterior ainda pode estar em voo. Não alocar na barreira de publicação.
    if (state->active->remnants) state->retired.reserve(state->retired.size()+1);
    for (const auto& thing : authored.things)
        if (thing.placed) placeModel(thing.id,thing.at,thing.yaw,thing.scale);
}

Renderer::Renderer(Renderer& source, const char* package)
    : state(source.state), draft(std::make_shared<Draft>()), residence(std::make_shared<Room>()) {
    draft->source = &source;
    draft->package = std::make_unique<Scene>();
    draft->package->load(state->gpu,*residence,nullptr,package);
    draft->samplerBias = state->surfaceBias();
    if (draft->samplerBias != 0.f) draft->package->createSurfaceSampler(state->gpu,draft->samplerBias);
    State::prepareReaction(*residence,*draft->package,draft->reaction);
    const auto& data = draft->package->header;
    initial = {data.eye, glm::normalize(data.target-data.eye)};
    initial.motion.fill({1,0,0,0});
    metrics.triangles = data.indices/3;
}

void Renderer::preparePublication() {
    if (!draft || !draft->package) return;
    state->gpu.device->waitIdle();
    const float bias = state->surfaceBias();
    if (bias != draft->samplerBias) {
        draft->package->createSurfaceSampler(state->gpu,bias);
        draft->samplerBias = bias;
    }
}

void Renderer::publishWorld() noexcept {
    const bool package = bool(draft->package);
    if (package) {
        state->installPackage(draft->package);
        state->reaction = std::move(draft->reaction);
        draft->source->initial = initial;
        draft->source->metrics.triangles = metrics.triangles;
    }
    auto& scene = *state->active;
    state->residence = residence;
    for (const auto& model : draft->models) {
        auto& item = scene.studio.instances[model.index];
        item.transform = model.transform;
        item.bounds = model.bounds;
    }
    state->rubble = draft->rubble;
    scene.worldMeshes[1] = nullptr;
    state->publishFracture(draft->hidden,draft->lots,std::move(draft->remnants));
    if (package) state->describeFrames(false);
    draft.reset();
}

const std::string& Renderer::upscaleUnavailable() const { return state->upscaler.unavailable(); }
const std::string& Renderer::raysUnavailable() const { return state->raysReason; }

const Room& Renderer::room() const { return residence ? *residence : state->currentRoom(); }
std::span<const RoomAir> Renderer::ambients() const { return scene().studio.ambients; }
float Renderer::outdoorEcho() const { return scene().studio.echo; }

Room& Renderer::world() { return residence ? *residence : state->currentRoom(); }

void Renderer::syncSoil() {
    state->active->stream.regions(world().heightGrid->soilRows());
}

void Renderer::apply(const WorldDelta& delta) {
    auto& s = *state;
    auto& scene = *s.active;
    Room& room = world();
    // Tudo é conferido antes da primeira escrita; os setores, que também podem recusar, vão primeiro.
    const bool ground = !delta.heights.empty() || delta.roads || delta.waters || delta.layout || delta.palette;
    if (ground && !room.heightGrid) throw std::runtime_error("Delta de terreno sem grade de alturas: refaça o preparo");
    if (delta.layout) room.heightGrid->check(*delta.layout);
    for (const auto& rect : delta.heights)
        room.heightGrid->check(rect,delta.layout ? &*delta.layout : nullptr,
                               delta.palette ? std::optional(delta.palette->size()) : std::nullopt);
    if (!delta.textures.empty()) scene.checkTextures(delta.textures);
    checkRoom(room,scene.studio.baseBodies,delta);
    const auto* housing = delta.housing;
    if (housing) scene.checkLight(housing->grid,housing->volumes,housing->fields);
    auto& sectors = scene.sectors;
    const Bounds before = sectors.bounds;
    const bool geometry = !delta.sectors.empty() || !delta.removed.empty();
    std::vector<int32_t> remap;
    if (geometry) remap = sectors.apply(delta.sectors,delta.removed);
    if (ground) {
        // A grade nasce mutável no Studio; a sala só a expõe como leitura.
        auto& grid = const_cast<HeightGrid&>(*room.heightGrid);
        if (delta.layout) grid.resize(*delta.layout);
        if (delta.palette) grid.repalette(*delta.palette);
        for (const auto& rect : delta.heights) grid.patch(rect);
        syncSoil();
        if (delta.roads) grid.replaceRoads(*delta.roads);
        if (delta.waters) grid.waters = *delta.waters;
    }
    applyRoom(room,scene.studio.baseBodies,delta);
    if (housing || !delta.textures.empty()) {
        s.gpu.device->waitIdle();
        bool describe = false;
        if (!delta.textures.empty()) {
            describe = scene.applyTextures(s.gpu,delta.textures);
            scene.resun();
        }
        if (housing) {
            describe |= scene.relightHouses(s.gpu,housing->grid,housing->volumes,housing->fields);
            const bool reacting = !s.edit || !s.reaction.houses.empty();
            s.reaction = {};
            if (reacting) s.prepareReaction();
        }
        if (describe) s.describeFrames();
        scene.relight();
        s.probeTime = -1;
        for (auto& f : s.frames) f.beamTime = -1;
        s.historyReady = false;
    }
    if (geometry) s.refreshSectors(remap,before);
}

void Renderer::preview(const HeightRect& rect) {
    auto& s = *state;
    Room& room = world();
    if (!room.heightGrid) throw std::runtime_error("Pincel sem grade de alturas");
    room.heightGrid->check(rect);
    auto& grid = const_cast<HeightGrid&>(*room.heightGrid);
    constexpr uint32_t side = 32;
    for (uint32_t j = rect.z/side*side; j < rect.z+rect.depth; j += side)
        for (uint32_t i = rect.x/side*side; i < rect.x+rect.width; i += side) {
            auto [it,inserted] = s.brushPages.try_emplace(std::pair{i,j});
            if (!inserted) continue;
            auto& page = it->second;
            page.width = std::min(side,grid.nx-i+1);
            page.depth = std::min(side,grid.nz-j+1);
            const size_t count = page.width*page.depth;
            if (!rect.heights.empty()) page.heights.resize(count);
            if (!rect.paint.empty()) page.paint.resize(count);
            for (uint32_t z = 0; z < page.depth; ++z) {
                if (!page.heights.empty())
                    grid.readHeightRow(i,j+z,std::span(page.heights).subspan(z*page.width,page.width));
                if (!page.paint.empty())
                    std::copy_n(grid.paint.data()+size_t(j+z)*(grid.nx+1)+i,page.width,page.paint.data()+z*page.width);
            }
        }
    auto& before = s.brushBefore;
    before.resize(rect.heights.empty() ? 0 : size_t(rect.width)*rect.depth);
    if (!before.empty()) for (uint32_t z = 0; z < rect.depth; ++z)
        grid.readHeightRow(rect.x,rect.z+z,std::span(before).subspan(size_t(z)*rect.width,rect.width));
    grid.patch(rect);
    if (!rect.paint.empty()) s.active->stream.regions(grid.soilRows());
    auto& sectors = s.active->sectors;
    if (!sectors.active()) return;
    const Bounds box = sectors.bounds;
    s.refreshSectors(sectors.sculpt(grid,rect,before),box);
}

void Renderer::revertPreview() {
    auto& s = *state;
    if (s.brushPages.empty()) return;
    auto& grid = const_cast<HeightGrid&>(*world().heightGrid);
    for (const auto& [at,page] : s.brushPages)
        grid.patch({at.first,at.second,page.width,page.depth,std::as_bytes(std::span(page.heights)),
                    std::as_bytes(std::span(page.paint))});
    s.brushPages.clear();
    grid.reslot();
    s.active->stream.regions(grid.soilRows());
    auto& sectors = s.active->sectors;
    const Bounds box = sectors.bounds;
    if (auto remap = sectors.revertSculpt(); !remap.empty()) s.refreshSectors(remap,box);
}

void Renderer::State::refreshSectors(std::span<const int32_t> remap, const Bounds& before) {
    auto& scene = *active;
    auto& sectors = scene.sectors;
    if (rays) {
        gpu.device->waitIdle();
        rays->renumber(remap);
    }
    if (sectors.active()) {
        if (sectors.resized(scene.studio.exterior)) {
            gpu.device->waitIdle();
            sectors.limit(gpu,scene.studio.exterior);
        }
        if (scene.raiseFarShadow(gpu)) describeFrames();
        // O que a vista pede chega antes do próximo quadro: não há buraco entre o bloco velho e o novo.
        if (streamedFrom != vec3(FLT_MAX)) {
            if (auto transfer = sectors.settle(gpu,streamedFrom,sectorScale(),serial))
                retired.emplace_back(serial,std::move(transfer));
            if (rays) rays->arrive(scene,streamedFrom);
        }
    }
    for (const auto& box : sectors.changed) {
        scene.dirtySun(box);
        scene.dirtyLamp(box);
        scene.dirtyFixed(box);
    }
    sectors.changed.clear();
    // A profundidade do sol acompanha a caixa do exterior.
    if (before.center != sectors.bounds.center || before.half != sectors.bounds.half) scene.resun();
    for (auto& f : frames) f.beamTime = -1;
    probePending |= ProbeSectors;
    previous.temporal = false;
    edited = true;
}

void Renderer::dynamics(const Rubble* rubble) {
    if (draft) { draft->rubble = rubble; return; }
    state->rubble = rubble;
    if (!rubble && state->active->worldMeshes[1]) {
        state->active->dirty(state->active->worldMeshes[1]);
        state->active->worldMeshes[1] = nullptr;
        state->probePending |= ProbeBodies;
    }
}

void Renderer::placeModel(std::string_view id, vec3 position, float yaw, float scale) {
    auto& s = *state;
    auto& scene = this->scene();
    auto& studio = scene.studio;
    position += vec3(room().frame.global());
    const auto item = std::ranges::find(studio.instances,id,&Studio::Instance::id);
    if (item == studio.instances.end()) return;
    if (draft) {
        Studio::Instance pose{};
        pose.place(position,yaw,scale,studio.models[item->model]);
        draft->models.push_back({size_t(item-studio.instances.begin()),pose.transform,pose.bounds});
        return;
    }
    const auto before = item->transform;
    item->place(position,yaw,scale,studio.models[item->model]);
    if (item->transform.positionScale == before.positionScale && item->transform.rotation == before.rotation) return;
    scene.resun();
    scene.relight();
    s.probeTime = -1;
    for (auto& f : s.frames) f.beamTime = -1;
    s.historyReady = false;
}

void Renderer::slideModel(std::string_view id, vec3 position, float yaw, float scale) {
    if (draft) return placeModel(id,position,yaw,scale);
    position += vec3(room().frame.global());
    auto& scene = *state->active;
    auto& studio = scene.studio;
    const auto item = std::ranges::find(studio.instances,id,&Studio::Instance::id);
    if (item == studio.instances.end()) return;
    const Bounds before = item->bounds;
    item->place(position,yaw,scale,studio.models[item->model]);
    for (const Bounds& box : {before,item->bounds}) {
        scene.dirtySun(box);
        scene.dirtyFixed(box);
        scene.dirtyLamp(box);
    }
    for (auto& f : state->frames) f.beamTime = -1;
    state->probePending |= ProbeBodies;
}

// Caixa de uma peça girada: centro no ponto girado e meia-medida pelas colunas da matriz de rotação.
static Bounds pieceBounds(const Studio::Model& model, glm::vec3 position, glm::quat q) {
    const glm::mat3 m = glm::mat3_cast(q);
    const glm::vec3 c = (model.low+model.high)*.5f, h = (model.high-model.low)*.5f;
    return {position + m*c, glm::abs(m[0])*h.x + glm::abs(m[1])*h.y + glm::abs(m[2])*h.z};
}

void Renderer::fleet(std::span<const ModelPose> poses) {
    auto& s = *state;
    auto& scene = *s.active;
    auto& studio = scene.studio;
    // O olho do quadro anterior: é ele que a sombra já usou.
    const glm::vec3 eye = s.previous.eye;
    std::vector<bool> seen(studio.fleet.size(),false);
    for (const auto& pose : poses) {
        if (pose.slot >= studio.fleet.size()) continue;
        auto& piece = studio.fleet[pose.slot];
        const auto& model = studio.models[piece.model];
        const bool was = piece.shown;
        seen[pose.slot] = true;
        // Transform guarda o quaternion em xyzw; glm::quat é wxyz.
        const glm::quat q = pose.rotation;
        const Studio::Transform now{glm::vec4(pose.position,-1.f),glm::vec4(q.x,q.y,q.z,q.w)};
        const Bounds bounds = pieceBounds(model,pose.position,q);
        const bool moved = was && (now.positionScale != piece.now.positionScale || now.rotation != piece.now.rotation);
        if (was) piece.before = piece.now;
        // Sombra suja no lugar antigo (se estava à vista) e no novo, quando apareceu, andou ou sumiu.
        if (!was || moved) {
            if (was) {
                const auto& b = piece.before;
                const glm::quat old(b.rotation.w,b.rotation.x,b.rotation.y,b.rotation.z);
                scene.dirtyMoving(pieceBounds(model,glm::vec3(b.positionScale),old),eye);
            }
            scene.dirtyMoving(bounds,eye);
            s.probePending |= ProbeBodies;
        }
        piece.now = now;
        piece.bounds = bounds;
        piece.shown = true;
        piece.moved = moved;
    }
    for (size_t i = 0; i < studio.fleet.size(); ++i) {
        auto& piece = studio.fleet[i];
        if (seen[i] || !piece.shown) continue;
        scene.dirtyMoving(piece.bounds,eye,true);
        s.probePending |= ProbeBodies;
        piece.shown = false;
        piece.moved = false;
    }
}

void Renderer::headlight(int vehicle, glm::vec3 position, glm::vec3 direction, float power) {
    auto& room = world();
    const size_t index = size_t(room.roaming + vehicle);
    if (vehicle < 0 || index >= room.lights.size()) return;
    room.lights[index] = glm::vec4(position,power);
    room.lightCones[index] = glm::vec4(direction,room.lightCones[index].w);
}

void Renderer::fracture(const Breach& breach) {
    auto& s = *state;
    auto& scene = this->scene();
    // Toda validação e alocação precedem a troca; a geometria fixa continua em uso.
    // Com as casas em setores, a caixa partida é um lote da família dela e não da malha residente.
    const auto& pieces = room().housePieces;
    std::vector<uint32_t> hidden;
    std::vector<SectorLot> lots;
    if (pieces.empty()) {
        for (auto i : breach.hidden) (void)scene.batches.at(i);
        hidden = breach.hidden;
    } else {
        lots.reserve(breach.hidden.size());
        for (auto i : breach.hidden) {
            const auto& piece = pieces.at(i);
            lots.push_back({{piece.x,piece.z,houseDomain},piece.batch});
        }
    }
    Span span(Slice::Geometry);
    std::shared_ptr<WorldMesh> next;
    if (!breach.indices.empty()) {
        next = std::make_shared<WorldMesh>(MemoryKind::Destruction);
        next->upload(s.gpu,breach.vertices,breach.indices,breach.vertices.size(),breach.indices.size());
    }
    if (draft) {
        draft->hidden = std::move(hidden);
        draft->lots = std::move(lots);
        draft->remnants = std::move(next);
        return;
    }
    if (scene.remnants) s.retired.reserve(s.retired.size()+1);
    s.publishFracture(hidden,lots,std::move(next));
}

void Renderer::State::publishFracture(std::vector<uint32_t>& hidden, std::vector<SectorLot>& concealed,
                                      std::shared_ptr<WorldMesh> next) noexcept {
    auto& s = *this;
    s.lots.swap(concealed);
    s.lotsChanged = true;
    auto& scene = *active;
    if (scene.remnants) s.retired.emplace_back(s.serial,scene.remnants);
    for (auto i : s.fractured) scene.batches[i].flags &= ~Batch::Removed;
    size_t count = 0;
    for (auto i : hidden) {
        auto& batch = scene.batches[i];
        if (!batch.removed()) hidden[count++] = i;
        batch.flags |= Batch::Removed;
    }
    hidden.resize(count);
    s.fractured.swap(hidden);
    scene.remnants = std::move(next);
    scene.worldMeshes[2] = scene.remnants.get();
    if (s.rays) s.rays->shatter();
    scene.resun();
    scene.relight();
    s.probeTime = -1;
    for (auto& f : s.frames) f.beamTime = -1;
    s.historyReady = false;
}
void Renderer::enableProfile() {
    state->profiling = true;
    state->active->work.resize(state->active->batches.size());
}

void Renderer::detailPasses(bool on) { state->detailing = on; }

void Renderer::resetWork() {
    std::ranges::fill(state->active->work, BatchWork{});
}

Feed& Renderer::State::prepareFeed(vk::Extent2D size) {
    if (feed && feed->ready && feed->extent == size) return *feed;
    if (feed) {
        // requestFeed só chega aqui com a captura anterior concluída.
        gpu.device->freeCommandBuffers(*gpu.pool, feed->frame.cmd);
        feed.reset();
    }
    feed = std::make_unique<Feed>();
    auto& f = *feed;
    f.extent = size;
    f.frame.cmd = gpu.allocate();
    f.frame.submitted = gpu.device->createFenceUnique({});
    f.frame.timestamps = gpu.device->createQueryPoolUnique(
        {.queryType = vk::QueryType::eTimestamp, .queryCount = EffectCount + 1});
    f.frame.createBuffers(gpu);
    vk::DescriptorPoolSize sizes[] = {
        {vk::DescriptorType::eCombinedImageSampler, samplerCount},
        {vk::DescriptorType::eUniformBuffer, 1},
        {vk::DescriptorType::eStorageBuffer, storageCount}};
    f.descriptors = gpu.device->createDescriptorPoolUnique(
        {.maxSets = 1, .poolSizeCount = uint32_t(std::size(sizes)), .pPoolSizes = sizes});
    f.frame.set = gpu.device->allocateDescriptorSets({.descriptorPool = *f.descriptors,
        .descriptorSetCount = 1, .pSetLayouts = &*active->sets}).front();
    f.frame.beam.create(gpu, {1, 1}, depthFormat, Usage::eDepthStencilAttachment | Usage::eSampled);
    f.frame.resize(gpu, size, size, false);
    fog->resize(gpu, f.frame.fog, size);
    fog->describe(gpu, f.frame.fog, f.frame.fog);
    f.color.create(gpu, size, format.format, Usage::eColorAttachment | Usage::eTransferSrc);
    f.readback.create(gpu, size_t(size.width) * size.height * 4, vk::BufferUsageFlagBits::eTransferDst,
        VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);
    f.ready = true;
    return f;
}

float Renderer::baseFov() const { return scene().header.fov; }
void Renderer::State::uploadFeeds(vk::CommandBuffer cmd) {
    for (auto& t : uiFeed) {
        if (!t.pending) continue;
        // O quadro anterior ainda pode estar amostrando esta imagem.
        transition(cmd, t.image.handle, t.image.range, Layout::eUndefined, Layout::eTransferDstOptimal,
                   Stage::eFragmentShader, {}, Stage::eTransfer, Access::eTransferWrite);
        vk::BufferImageCopy region{.imageSubresource = {Aspect::eColor, 0, 0, 1},
            .imageExtent = {t.extent.width, t.extent.height, 1}};
        cmd.copyBufferToImage(t.pending->handle, t.image.handle, Layout::eTransferDstOptimal, region);
        transition(cmd, t.image.handle, t.image.range, Layout::eTransferDstOptimal, sampled,
                   Stage::eTransfer, Access::eTransferWrite, Stage::eFragmentShader, Access::eShaderSampledRead);
        retired.emplace_back(serial, std::move(t.pending));
    }
}

bool Renderer::requestFeed(const View& view, std::uint32_t width, std::uint32_t height,
                           float verticalFovDegrees) {
    if (!width || !height || width > 1024 || height > 1024)
        throw std::runtime_error("Dimensões inválidas para a captura de vigilância");
    auto& s = *state;
    auto& gpu = s.gpu;
    if (s.feed && s.feed->submitted &&
        gpu.device->getFenceStatus(*s.feed->frame.submitted) != vk::Result::eSuccess) return false;
    s.dress();
    const MemoryScope accounting(gpu.memory,MemoryKind::Feeds);
    auto& f = s.prepareFeed({width, height});
    // Preserva o histórico temporal e o relógio do quadro principal; a captura
    // offscreen é um passe à parte, sem tocar a swapchain nem o HUD.
    // Com um só feed em voo, o envio de textura de três comandos atrás já
    // terminou quando um comando é gravado, como TextureStream exige.
    struct Restore {
        State& state;
        View previous;
        bool historyReady;
        double probeTime;
        std::uint64_t lastFrame;
        std::uint32_t serial;
        std::array<const WorldMesh*,3> meshes;
        ~Restore() {
            // O quadro principal refaz as sombras das poses gravadas no feed, cujas malhas
            // podem ser destruídas antes dele.
            auto& scene = *state.active;
            for (auto i : {0,1}) scene.dirty(scene.worldMeshes[i]);
            scene.worldMeshes = meshes;
            state.previous = previous;
            state.historyReady = historyReady;
            state.probeTime = probeTime;
            state.lastFrame = lastFrame;
            state.serial = serial;
        }
    } restore{s, s.previous, s.historyReady, s.probeTime, s.lastFrame, s.serial, s.active->worldMeshes};
    View feedView = view;
    feedView.temporal = false;
    feedView.autoExposure = false;
    feedView.flashlight = false;
    feedView.debug = 0;
    feedView.overlay = nullptr;
    feedView.clearing = {}; // Só a câmera do jogador abre a folhagem.
    feedView.reflections = false; // Evita re-renderizar a sonda do jogador a cada captura.
    feedView.exposure = view.exposure;
    feedView.zoom = std::tan(glm::radians(s.active->header.fov) * .5f) /
                    std::tan(glm::radians(verticalFovDegrees) * .5f);
    // Sem histórico temporal, o resolve recebe no lugar dele uma imagem que já está legível;
    // o próprio histórico é o alvo desse passe.
    f.frame.describe(gpu, *s.active, s.deform ? &*s.deform : nullptr, f.frame.lit,
                     s.climate ? &*s.climate : nullptr);
    s.encode(f.frame, f.color.handle, *f.color.view, feedView, false, &f.readback, f.extent, false, true);
    gpu.device->resetFences(*f.frame.submitted);
    gpu.queue.submit(vk::SubmitInfo{.commandBufferCount = 1, .pCommandBuffers = &f.frame.cmd}, *f.frame.submitted);
    f.submitted = true;
    return true;
}

std::vector<std::uint8_t> Renderer::takeFeed() {
    auto& s = *state;
    if (!s.feed || !s.feed->submitted ||
        s.gpu.device->getFenceStatus(*s.feed->frame.submitted) != vk::Result::eSuccess) return {};
    auto& f = *s.feed;
    f.submitted = false;
    const size_t bytes = size_t(f.extent.width) * f.extent.height * 4;
    check(vmaInvalidateAllocation(f.readback.allocator, f.readback.memory, 0, VK_WHOLE_SIZE));
    std::vector<std::uint8_t> pixels(bytes);
    std::memcpy(pixels.data(), f.readback.mapped, bytes);
    if (s.format.format == Format::eB8G8R8A8Unorm)
        for (size_t i = 0; i < bytes; i += 4) std::swap(pixels[i], pixels[i + 2]);
    return pixels;
}

void Renderer::State::feedLayout() {
    vk::DescriptorSetLayoutBinding binding{.binding = 0, .descriptorType = vk::DescriptorType::eCombinedImageSampler,
        .descriptorCount = 1, .stageFlags = vk::ShaderStageFlagBits::eFragment};
    uiFeedLayout = gpu.device->createDescriptorSetLayoutUnique({.bindingCount = 1, .pBindings = &binding});
    constexpr uint32_t count = std::tuple_size_v<decltype(uiFeed)> + 1;
    vk::DescriptorPoolSize poolSize{vk::DescriptorType::eCombinedImageSampler, count};
    uiFeedPool = gpu.device->createDescriptorPoolUnique({.flags = vk::DescriptorPoolCreateFlagBits::eFreeDescriptorSet,
        .maxSets = count, .poolSizeCount = 1, .pPoolSizes = &poolSize});
    std::array<vk::DescriptorSetLayout,count> layouts;
    layouts.fill(*uiFeedLayout);
    auto sets = gpu.device->allocateDescriptorSets({.descriptorPool = *uiFeedPool,
        .descriptorSetCount = uint32_t(layouts.size()), .pSetLayouts = layouts.data()});
    for (size_t i = 0; i < uiFeed.size(); ++i) uiFeed[i].set = sets[i];
    sceneSet = sets[uiFeed.size()];
    vk::SamplerCreateInfo sampler{.magFilter = vk::Filter::eLinear, .minFilter = vk::Filter::eLinear,
        .mipmapMode = vk::SamplerMipmapMode::eNearest, .addressModeU = vk::SamplerAddressMode::eClampToEdge,
        .addressModeV = vk::SamplerAddressMode::eClampToEdge, .addressModeW = vk::SamplerAddressMode::eClampToEdge};
    uiFeedSampler = gpu.device->createSamplerUnique(sampler);
}

std::uint64_t Renderer::picture() const {
    return reinterpret_cast<std::uintptr_t>(static_cast<VkDescriptorSet>(state->sceneSet));
}

std::uint64_t Renderer::uploadFeedTexture(std::uint32_t slot, std::uint32_t width, std::uint32_t height,
                                          const std::uint8_t* pixels) {
    if (slot >= state->uiFeed.size() || !width || !height || !pixels || width > 2048 || height > 2048)
        throw std::runtime_error("Textura de interface inválida");
    auto& s = *state;
    auto& gpu = s.gpu;
    auto& t = s.uiFeed[slot];
    const vk::Extent2D extent{width, height};
    if (!t.image.handle || t.extent != extent) {
        if (t.image.handle) {
            Span idle(Slice::Idle);
            gpu.device->waitIdle();
        }
        t.image.create(gpu, extent, Format::eR8G8B8A8Unorm, Usage::eTransferDst | Usage::eSampled);
        t.extent = extent;
        vk::DescriptorImageInfo imageInfo{*s.uiFeedSampler, *t.image.view, sampled};
        vk::WriteDescriptorSet write{.dstSet = t.set, .dstBinding = 0, .descriptorCount = 1,
            .descriptorType = vk::DescriptorType::eCombinedImageSampler, .pImageInfo = &imageInfo};
        gpu.device->updateDescriptorSets(write, {});
    }
    const size_t bytes = size_t(width) * height * 4;
    t.pending = std::make_unique<Buffer>(MemoryKind::Upload);
    t.pending->create(gpu, bytes, vk::BufferUsageFlagBits::eTransferSrc,
        VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);
    std::memcpy(t.pending->mapped, pixels, bytes);
    check(vmaFlushAllocation(t.pending->allocator, t.pending->memory, 0, bytes));
    return reinterpret_cast<std::uintptr_t>(static_cast<VkDescriptorSet>(t.set));
}

Resources Renderer::resources() const {
    const auto& s = *state;
    const auto& scene = *s.active;
    auto bytes = [](const auto& resource) -> VkDeviceSize {
        if (!resource.memory) return 0; // Recurso opcional ausente.
        VmaAllocationInfo allocation;
        vmaGetAllocationInfo(resource.allocator,resource.memory,&allocation);
        return allocation.size;
    };
    Resources r;
    r.resident = scene.header.resident;
    r.capacity = uint32_t(scene.stream.slots.size());
    r.vertexBytes = sizeof(Vertex);
    r.packageMs = s.packageMs;
    r.pipelinesMs = s.pipelinesMs;
    r.geometry = bytes(scene.geometry) + scene.sectors.reserved();
    r.textures = bytes(scene.albedo) + bytes(scene.normals);
    for (size_t t = 0; t < 2; ++t) r.textures += bytes(scene.highTextures.color(t)) + bytes(scene.highTextures.normal(t));
    r.thumbnails = bytes(scene.smallColor) + bytes(scene.smallNormal);
    r.panorama = bytes(scene.valley);
    r.indirect = bytes(scene.irradiance) + bytes(scene.bounce[0]) + bytes(scene.bounce[1]);
    r.shadows = bytes(scene.shadow) + bytes(scene.sunStill.image) + bytes(scene.midStill.image) + bytes(scene.lampShadow) + bytes(scene.fixedShadow) + bytes(scene.farShadow);
    r.probes = bytes(scene.probe) + bytes(scene.probeNext) + bytes(scene.probeDepth);
    if (s.mirrorDepth.handle) r.probes += bytes(s.mirrorDepth);
    for (const auto& f : s.frames) {
        r.frames += bytes(f.depth) + bytes(f.radiance) + bytes(f.surfaces) + bytes(f.pigments)
                  + bytes(f.lit) + bytes(f.history) + bytes(f.fog.light) + bytes(f.fog.air) + bytes(f.fog.opaque)
                  + bytes(f.fog.rooms);
        if (f.motion.handle) r.frames += bytes(f.motion);
        if (const auto& d = f.defocus; d.pool)
            for (const auto* image : {&d.half,&d.blocks,&d.spread,&d.behind,&d.before}) r.frames += bytes(*image);
        r.shadows += bytes(f.beam);
    }
    if (s.framed) r.frames += bytes(s.screen);
    for (const auto& b : scene.stream.staging) r.stagingBytes += bytes(b);
    auto storage = [](const auto& v) { return v.capacity()*sizeof(v[0]); };
    r.worldBytes = sizeof(Room) + storage(s.currentRoom().bodies) + storage(s.currentRoom().zones);
    r.rendererBytes = sizeof(State) - sizeof(Room) + sizeof(Scene) + storage(scene.batches) +
        storage(scene.levels) + storage(scene.bounds) + storage(scene.camera.walls) + storage(scene.light.walls) +
        storage(scene.camera.status) + storage(scene.camera.level) +
        storage(scene.work) + storage(s.targets);
    for (auto page : scene.stream.slots) if (page) r.pages.push_back(page);
    r.batches.reserve(scene.batches.size());
    const auto vp = s.camera(s.previous,0.f).viewProjection;
    uint32_t first = 0;
    for (size_t i = 0; i < scene.batches.size(); ++i) {
        const auto& b = scene.batches[i];
        const auto& w = scene.work[i];
        float pixels = 0;
        if (w.visible) {
            const auto& bounds = scene.bounds[i];
            glm::vec2 lo(1), hi(-1);
            for (int j = 0; j < 8; ++j) {
                glm::vec3 sign(j&1 ? 1 : -1,j&2 ? 1 : -1,j&4 ? 1 : -1);
                auto clip = vp * glm::vec4(bounds.center + bounds.half*sign,1);
                if (clip.w <= 0) { lo = glm::vec2(-1); hi = glm::vec2(1); break; }
                glm::vec2 point = glm::clamp(glm::vec2(clip)/clip.w,-1.f,1.f);
                lo = glm::min(lo,point);
                hi = glm::max(hi,point);
            }
            pixels = .5f * std::max((hi.x-lo.x)*s.shown.width,(hi.y-lo.y)*s.shown.height);
        }
        r.batches.push_back({b.layer,(b.end-first)/3,w.visible,w.shadows,w.probes,pixels});
        first = b.end;
    }
    return r;
}

#ifdef VIGILIA_DEVELOPMENT
const Sectors& Renderer::sectors() const { return state->active->sectors; }

void Renderer::reloadShaders() {
    auto& s = *state;
    s.gpu.device->waitIdle();
    auto& scene = *s.active;
    scene.compile(s.gpu,s.format.format);
    for (auto& f : s.frames) f.bloom.reload(s.gpu);
    if (s.feed && s.feed->ready) s.feed->frame.bloom.reload(s.gpu);
    if (s.deform) s.deform->reload(s.gpu);
    s.fog->reload(s.gpu);
    s.defocus->reload(s.gpu);
    if (s.rays) s.rays->reload(scene);
    scene.resun();
    scene.relight();
    s.probeTime = -1;
    for (auto& f : s.frames) f.beamTime = -1;
    s.historyReady = false;
}

bool Renderer::reloadScene() {
    auto& s = *state;
    auto time = fs::last_write_time(s.active->base / "casa.vig");
    if (time == s.packageTime) return false;
    const bool reset = loadPackage(nullptr);
    s.packageTime = time;
    return reset;
}
#endif

void Renderer::State::installPackage(std::unique_ptr<Scene>& next) {
    // O layout original sobrevive aos pipelines que o usam.
    next->sets = std::move(active->sets);
    next->descriptors = std::move(active->descriptors);
    next->layout = std::move(active->layout);
    next->pipelines = std::move(active->pipelines);
    rays.reset();
    active.swap(next);
    streamedFrom = vec3(FLT_MAX);
    fractured.clear();
    lots.clear();
    lotsChanged = false;
    for (auto& f : frames) f.beamTime = -1;
    historyReady = false;
    previous = {};
    probeTime = -1;
    structurePath.clear();
}

bool Renderer::loadPackage(const char* path) {
    auto& s = *state;
    Room room;
    auto next = std::make_unique<Scene>();
    next->load(s.gpu,room,s.edit,path);
    const auto& old = s.currentRoom();
    bool reset = room.doors != old.doors || room.latchLeft != old.latchLeft ||
        room.bodies.size() != old.bodies.size() || room.slabs != old.slabs || room.flights != old.flights ||
        room.stairs != old.stairs || room.clues != old.clues || room.removed != old.removed ||
        std::memcmp(room.bodies.data(),old.bodies.data(),room.bodies.size()*sizeof(Body)) != 0;
    // load drenou a fila; os conjuntos podem ser reescritos.
    s.installPackage(next);
    s.currentRoom() = std::move(room);
    s.reaction = {};
    if (s.edit) s.edit->room = &s.currentRoom();
    else s.prepareReaction();
    s.describeFrames();
    const auto& h = s.active->header;
    initial.eye = h.eye;
    initial.forward = glm::normalize(h.target-h.eye);
    metrics.triangles = h.indices/3;
    return reset;
}

void Renderer::State::dress() {
    if (!actors || deform->current(*actors)) return;
    gpu.device->waitIdle();
    active->dirty(active->worldMeshes[0]);
    active->worldMeshes[0] = nullptr;
    deform->sync(gpu,*actors);
    // Refeitos no lugar: atribuir copiaria os identificadores do Vulkan sem soltar os antigos.
    const auto renew = [](Deform::Target& target) {
        std::destroy_at(&target);
        std::construct_at(&target);
    };
    for (auto& f : frames) renew(f.characters);
    if (feed) renew(feed->frame.characters);
    rays.reset();
    describeFrames();
    historyReady = false;
    probeTime = -1;
}

bool Renderer::vsync() const { return state->mode == vk::PresentModeKHR::eFifo; }

void Renderer::setVSync(bool enabled) {
    const auto mode = enabled ? vk::PresentModeKHR::eFifo : state->unlocked;
    if (mode == state->mode) return;
    state->mode = mode;
    state->rebuild = true;
}

const char* Renderer::unlockedMode() const {
    if (!state->gpu.surface) return "Sem tela";
    switch (state->unlocked) {
    case vk::PresentModeKHR::eImmediate: return "Immediate";
    case vk::PresentModeKHR::eMailbox: return "Mailbox";
    default: return nullptr;
    }
}

void Renderer::refreshMemory() {
    auto& gpu = state->gpu;
    const auto& memory = gpu.memory.types;
    VmaBudget heaps[VK_MAX_MEMORY_HEAPS];
    vmaSetCurrentFrameIndex(gpu.allocator.get(), state->serial);
    vmaGetHeapBudgets(gpu.allocator.get(), heaps);
    metrics.localUsage = metrics.localBudget = metrics.allocated = 0;
    metrics.driverBudget = gpu.budget;
    for (uint32_t i = 0; i < memory.memoryHeapCount; ++i) {
        if (!(memory.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)) continue;
        metrics.allocated += heaps[i].statistics.allocationBytes;
        metrics.localUsage += heaps[i].usage;
        metrics.localBudget += heaps[i].budget;
    }
    metrics.usagePeak = std::max(metrics.usagePeak,metrics.localUsage);
    metrics.budgetLow = std::min(metrics.budgetLow,metrics.localBudget);
}

void Renderer::reportMemory() {
    refreshMemory();
    const auto& fonts = *ImGui::GetIO().Fonts;
    const auto& s = *state;
    printMemory(s.gpu.memory,s.gpu.allocator.get(),
                {.budget = s.gpu.budget, .usage = metrics.localUsage, .usagePeak = metrics.usagePeak,
                 .budgetLow = metrics.budgetLow,
                 .swapchain = s.chain ? uint64_t(s.extent.width)*s.extent.height*4*s.targets.size() : 0,
                 .interface = uint64_t(fonts.TexWidth)*fonts.TexHeight*4});
    if (const auto& cast = metrics.cast; cast.catalog)
        std::printf("Elenco: %u de %u modelos na memória, %u em cena, %u camadas | RAM %.1f de %zu MiB | VRAM %.1f de %zu MiB\n",
                    cast.loaded,cast.catalog,cast.shown,cast.layers,cast.ram/1048576.,Actors::ramBudget >> 20,
                    cast.vram/1048576.,Actors::vramBudget >> 20);
}

bool Renderer::draw(const View& view, bool panel, const char* capturePath) {
    auto& s = *state;
    auto& gpu = s.gpu;
    metrics.allocated = gpu.memory.local;
    // No Wayland a superfície pode continuar válida mesmo depois de a janela mudar.
    auto size = s.pixelSize();
    if (s.rebuild || size != s.windowSize) {
        if (!s.resize(size)) return false;
        metrics.width = s.extent.width;
        metrics.height = s.extent.height;
        return false;
    }
    // Com área, a cena vai para uma imagem desse tamanho; sem painel do editor, a janela inteira.
    const bool framedNow = panel && view.area.x && view.area.y;
    const vk::Extent2D shownNow = framedNow ? vk::Extent2D{view.area.x, view.area.y} : s.extent;
    const auto wanted = s.upscaler.unavailable().empty() ? view.upscale : Upscale::Off;
    if (wanted != s.requested || framedNow != s.framed || shownNow != s.shown) {
        gpu.device->waitIdle();
        s.requested = wanted;
        s.upscale = wanted;
        s.framed = framedNow;
        s.shown = shownNow;
        s.retarget();
    }
    metrics.innerWidth = s.inner.width;
    metrics.innerHeight = s.inner.height;
    s.dress();
    if (s.actors) metrics.cast = s.actors->usage();
    metrics.materials = s.active->header.layers+s.active->studio.materials;
    metrics.shaders = uint32_t(std::ranges::count_if(s.active->pipelines.values,[](const auto& pipeline) { return bool(pipeline); }));
    auto& frame = s.frames[s.serial % s.frames.size()];
    auto wait = [&] {
        if (gpu.device->waitForFences(*frame.submitted, true, UINT64_MAX) != vk::Result::eSuccess)
            throw std::runtime_error("Falha aguardando a GPU");
    };
    auto beforeWait = SDL_GetTicksNS();
    if (frame.used) {
        {
            Span span(Slice::Fence);
            wait();
        }
        // A cerca cobre tudo o que entrou na fila antes dela, inclusive capturas de feed.
        std::erase_if(s.retired, [&](const auto& item) { return s.serial - item.first >= s.frames.size(); });
        uint64_t ticks[shadowStamps];
        const uint32_t count = frame.detailed ? effectStamps : stamps;
        const uint32_t queries = s.shadowTracing ? shadowStamps : count;
        check(vkGetQueryPoolResults(*gpu.device, *frame.timestamps, 0, queries, sizeof(ticks), ticks, sizeof(uint64_t),
                                    VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT));
        auto mask = UINT64_MAX >> (64 - gpu.timestampBits);
        const double ms = gpu.properties.limits.timestampPeriod * 1e-6;
        auto span = [&](int a,int b) { return double((ticks[b]-ticks[a]) & mask)*ms; };
        metrics.detailed = frame.detailed;
        if (frame.detailed) {
            for (int i = 0; i < EffectCount; ++i) metrics.effects[i] = span(i,i+1);
            metrics.shadowsMs = span(0,Probe+1);
            metrics.surfacesMs = span(Probe+1,Glass+1);
            metrics.lightingMs = span(Glass+1,Dust+1);
            metrics.resolveMs = span(Dust+1,Resolve+1);
        } else {
            metrics.shadowsMs = span(0,1);
            metrics.surfacesMs = span(1,2);
            metrics.lightingMs = span(2,3);
            metrics.resolveMs = span(3,4);
        }
        if (s.shadowTracing) {
            metrics.shadowTrace = frame.shadowTrace;
            for (uint32_t i = 0; i < ShadowTrace::maps; ++i)
                if (frame.shadowTrace.pixels[i]) metrics.shadowTrace.ms[i] = float(span(effectStamps+2*i,effectStamps+2*i+1));
        }
        metrics.gpuMs = span(0,count-1);
        metrics.gpuFrame = s.serial-uint32_t(s.frames.size());
        metrics.centre = 0;
        if (view.gauge && frame.measured) {
            check(vmaInvalidateAllocation(frame.centre->allocator,frame.centre->memory,0,VK_WHOLE_SIZE));
            std::array<float,centreSide*centreSide> depths;
            std::memcpy(depths.data(),frame.centre->mapped,sizeof(depths));
            std::ranges::nth_element(depths,depths.begin()+depths.size()/2);
            constexpr float a = -cameraNear/(cameraFar-cameraNear), b = cameraNear*cameraFar/(cameraFar-cameraNear);
            metrics.centre = b/(depths[depths.size()/2]-a);
        }
    }
    auto beforeAcquire = SDL_GetTicksNS();
    auto& scene = *s.active;
    if (std::exchange(s.lotsChanged,false)) {
        const Bounds box = scene.sectors.bounds;
        if (const auto remap = scene.sectors.conceal(s.lots); !remap.empty()) s.refreshSectors(remap,box);
    }
    if (s.edit && scene.studio.changed) {
        if (!scene.studio.payload.empty()) {
            scene.uploadModels(gpu);
            s.describeFrames();
            if (s.rays) s.rays->models(scene);
        }
        scene.studio.changed = false;
        s.prepareReaction();
        scene.resun();
        scene.relight();
        s.probeTime = -1;
        for (auto& f : s.frames) f.beamTime = -1;
        s.historyReady = false;
    }
    bool jumped = false;
    const vec3 eyeGlobal(view.origin.toGlobal(LocalPoint{view.eye}).value);
    if (scene.sectors.active()) {
        if (const auto& wanted = scene.studio.exterior; wanted != scene.sectors.range()) {
            if (scene.sectors.resized(wanted)) gpu.device->waitIdle();
            scene.sectors.limit(gpu,wanted);
            s.streamedFrom = vec3(FLT_MAX);
        }
        scene.sectors.farther = view.farther;
        // Entrada na cena ou salto da vista: o que estiver à volta chega antes do quadro.
        if (glm::distance(eyeGlobal,s.streamedFrom) > 24) {
            if (s.rays) {
                Span span(Slice::Idle);
                gpu.device->waitIdle();
            }
            Span span(Slice::Streaming);
            const auto lens = s.streamingLens(eyeGlobal,view);
            const bool interactive = s.window && !s.readback;
            if (auto transfer = scene.sectors.settle(gpu,eyeGlobal,s.sectorScale(),s.serial,
                                                     interactive ? &lens : nullptr))
                s.retired.emplace_back(s.serial,std::move(transfer));
            jumped = true;
        }
        s.streamedFrom = eyeGlobal;
    }
    const bool traced = view.rays && view.reflections && s.raysReason.empty();
    if (traced != bool(s.rays)) {
        gpu.device->waitIdle();
        if (traced) {
            s.rays = std::make_unique<Rays>(gpu,scene);
            s.rays->resize(s.inner);
        } else s.rays.reset();
        jumped = traced;
    }
    if (jumped && s.rays) s.rays->arrive(scene,eyeGlobal);
    metrics.fenceMs = (beforeAcquire-beforeWait)*1e-6;
    const uint32_t presents = s.chain ? 1 : 0;
    uint32_t index = s.serial % uint32_t(s.frames.size());
    auto acquired = VK_SUCCESS;
    if (presents) {
        Span span(Slice::Acquire);
        acquired = vkAcquireNextImageKHR(*gpu.device, *s.chain, UINT64_MAX, *frame.acquired, nullptr, &index);
    }
    metrics.acquireMs = (SDL_GetTicksNS()-beforeAcquire)*1e-6;
    if (acquired == VK_ERROR_OUT_OF_DATE_KHR) { s.rebuild = true; return false; }
    if (acquired != VK_SUBOPTIMAL_KHR) check(acquired);
    auto& target = s.targets[index];
    Buffer capture;
    if (capturePath) capture.create(gpu, size_t(s.extent.width) * s.extent.height * 4,
        vk::BufferUsageFlagBits::eTransferDst, VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);
    const auto start = SDL_GetTicksNS();
    {
        Span span(Slice::Encode);
        s.encode(frame, target.image, *target.view, view, panel, capturePath ? &capture : nullptr, {}, presents);
    }
    metrics.visibleTriangles = s.active->camera.triangles;
    metrics.occluded = s.active->camera.hidden;
    const auto& selection = s.active->camera;
    metrics.rejectedFrustum = selection.rejectedFrustum;
    metrics.rejectedDistance = selection.rejectedDistance;
    metrics.rejectedChunks = selection.rejectedChunks;
    metrics.distantChunks = selection.distantChunks;
    metrics.fading = selection.fading;
    metrics.candidatesLod = selection.lod;
    const auto& horizon = selection.horizon;
    metrics.ridgeEnabled = horizon.enabled;
    metrics.ridgeCones = uint32_t(horizon.cones.size());
    metrics.ridgeTested = horizon.tested;
    metrics.ridgeHidden = horizon.hidden;
    metrics.ridgeMs = std::chrono::duration<double,std::milli>(horizon.cpu).count();
    metrics.uploads = s.active->stream.uploads;
    metrics.evictions = s.active->stream.evictions;
    metrics.sectorUploads = s.active->sectors.uploads;
    metrics.sectorEvictions = s.active->sectors.evictions;
    metrics.sectorMissing = s.active->sectors.missing;
    metrics.sectorBytes = s.active->sectors.used();
    if (s.climate) {
        const auto* from = s.climate->from();
        const auto* to = s.climate->to();
        metrics.climateFrom = from ? std::string_view(from->id) : std::string_view{};
        metrics.climateTo = to ? std::string_view(to->id) : std::string_view{};
        metrics.climateWeight = s.climate->blend();
        metrics.climateResident = s.climate->residentIds();
        metrics.climateBytes = s.climate->residentBytes();
        metrics.climateUploads = s.climate->uploads;
        metrics.climateReadMs = s.climate->readMs;
    }
    metrics.highTextureBytes = s.active->highTextures.used();
    metrics.highTextureUploads = s.active->highTextures.uploads;
    metrics.highTextureEvictions = s.active->highTextures.evictions;
    for (size_t t = 0; t < metrics.texturePools.size(); ++t)
        metrics.texturePools[t] = s.active->highTextures.usage(t);
#ifdef VIGILIA_DEVELOPMENT
    metrics.sectorVisible = s.active->sectors.visibleChunks();
#endif
    gpu.device->resetFences(*frame.submitted);
    vk::PipelineStageFlags waitStage = vk::PipelineStageFlagBits::eColorAttachmentOutput;
    {
        Span span(Slice::Submit);
        gpu.queue.submit(vk::SubmitInfo{.waitSemaphoreCount = presents, .pWaitSemaphores = &*frame.acquired,
            .pWaitDstStageMask = &waitStage, .commandBufferCount = 1, .pCommandBuffers = &frame.cmd,
            .signalSemaphoreCount = presents, .pSignalSemaphores = &*target.rendered}, *frame.submitted);
    }
    metrics.cpuMs = double(SDL_GetTicksNS() - start) * 1e-6;
    frame.used = true;
    metrics.frame = s.serial++;
    vk::PresentInfoKHR present{.waitSemaphoreCount = 1, .pWaitSemaphores = &*target.rendered,
        .swapchainCount = 1, .pSwapchains = &*s.chain, .pImageIndices = &index};
    auto beforePresent = SDL_GetTicksNS();
    auto result = VK_SUCCESS;
    if (presents) {
        Span span(Slice::Present);
        result = vkQueuePresentKHR(gpu.queue, &static_cast<const VkPresentInfoKHR&>(present));
    }
    metrics.presentMs = (SDL_GetTicksNS()-beforePresent)*1e-6;
    if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR) s.rebuild = true;
    else check(result);
    if (capturePath) {
        Span span(Slice::Screenshot);
        wait();
        check(vmaInvalidateAllocation(capture.allocator, capture.memory, 0, VK_WHOLE_SIZE));
        auto format = s.format.format == Format::eB8G8R8A8Unorm ? SDL_PIXELFORMAT_BGRA32 : SDL_PIXELFORMAT_RGBA32;
        auto surface = SDL_CreateSurfaceFrom(s.extent.width, s.extent.height, format, capture.mapped, s.extent.width * 4);
        if (!surface) throw std::runtime_error(SDL_GetError());
        bool saved = SDL_SavePNG(surface, capturePath);
        SDL_DestroySurface(surface);
        if (!saved) throw std::runtime_error(SDL_GetError());
    }
    return !s.rebuild;
}
}
