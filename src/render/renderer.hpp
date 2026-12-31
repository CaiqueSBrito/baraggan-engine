#pragma once

#include <glm/glm.hpp>
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include "view.hpp"
#include "../platform/pool_stats.hpp"
#include "../actors/cast_usage.hpp"
#include <vector>

struct SDL_Window;

namespace venn {
struct GPU;
class Actors;
class Rubble;
class Sectors;
struct ModelPose;
struct Room;
struct Scene;
struct RoomAir;
struct EditMesh;
struct Resources;
struct WorldDelta;
struct HeightRect;

enum Effect { Characters, SectorStreaming, Sun, Streaming, MainLamp, Lamp, Beam, Probe, Materials, Glass, FogPass, Reflection, Lighting, Dust, Meter, DefocusPass, BloomPass, Resolve, EffectCount };

enum ProbeCause : uint32_t { ProbeForced = 1, ProbeState = 2, ProbeCadence = 4, ProbeLightning = 8,
                             ProbeBodies = 16, ProbeShadows = 32, ProbeSectors = 64, ProbeInputs = 128, ProbeTravel = 256 };

struct ShadowTrace {
    static constexpr uint32_t maps = 3; // Próximo e os dois largos, nessa ordem.
    std::array<uint32_t,maps> pixels{};
    std::array<float,maps> ms{};
    uint32_t probeCause = 0; // ProbeCause; zero quando a sonda foi aproveitada.
};

struct Metrics {
    std::string adapter;
    uint32_t width{}, height{}, triangles{};
    uint32_t innerWidth{}, innerHeight{}; // Tamanho em que a cena é desenhada antes da reconstrução.
    uint32_t visibleTriangles{}, occluded{}, uploads{}, evictions{};
    uint32_t ridgeCones{}, ridgeTested{}, ridgeHidden{};
    double ridgeMs{};
    bool ridgeEnabled{};
    uint32_t rejectedFrustum{}, rejectedDistance{}, fading{}, rejectedChunks{}, distantChunks{};
    std::array<uint32_t,3> candidatesLod{};
    uint32_t sectorUploads{}, sectorEvictions{}, sectorMissing{}; // Blocos do exterior; ver Sectors.
    uint64_t sectorBytes{}, highTextureBytes{};
    std::string_view climateFrom{}, climateTo{};
    std::array<std::string_view,2> climateResident{};
    float climateWeight{};
    uint64_t climateBytes{};
    uint32_t climateUploads{};
    double climateReadMs{};
    uint32_t highTextureUploads{}, highTextureEvictions{};
    std::array<PoolStats,2> texturePools{};
    std::array<uint32_t,5> sectorVisible{};
    uint32_t frame{}, gpuFrame = UINT32_MAX; // Quadro apresentado e quadro a que pertencem os tempos de GPU.
    double fenceMs{}, acquireMs{}, presentMs{};
    double cpuMs{}, gpuMs{};
    double shadowsMs{}, surfacesMs{}, lightingMs{}, resolveMs{};
    std::array<double,EffectCount> effects{};
    bool detailed{}; // `effects` vale para o quadro de `gpuFrame`; ver Renderer::detailPasses.
    uint32_t materials{}, shaders{}; // Materiais da cena e programas de shader prontos.
    ShadowTrace shadowTrace;
    float centre{}; // Metros ao longo do olhar até o que está no centro da vista; zero sem View::gauge.
    uint64_t allocated{}, localUsage{}, localBudget{};
    uint64_t usagePeak{}, budgetLow{UINT64_MAX};
    bool driverBudget{};
    CastUsage cast; // Do elenco, no último quadro; tudo zero sem ele.
};

class Renderer {
public:
    Renderer(SDL_Window* window, std::shared_ptr<GPU> gpu, bool capture, EditMesh* edit = nullptr,
             const char* package = nullptr, const Actors* actors = nullptr, const std::function<void()>& pump = {});
    ~Renderer();
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;
    // Mesmo pacote e GPU, outra sala. Durante a preparação só os vínculos da candidata usam esta fachada.
    Renderer(Renderer& source, const Room& authored);
    Renderer(Renderer& source, const char* package);
    void preparePublication();
    void publishWorld() noexcept;
    View initial;
    Metrics metrics;
    const Room& room() const;
    Room& world();
    // Setores, grade de alturas e corpos do bairro, sem reload. Entre quadros, na linha que desenha.
    // Recusa (std::exception) sem mudar nada.
    void apply(const WorldDelta& delta);
    // A primeira grade da janela chega inteira, depois do pacote e dos setores.
    void syncSoil();
    // Prévia do pincel. Devolva a base antes de aplicar o resultado definitivo ou trocar de cena.
    void preview(const HeightRect& rect);
    void revertPreview();
    std::span<const RoomAir> ambients() const; // Na ordem de Room::zones.
    float outdoorEcho() const; // Multiplicador da reverberação ao ar livre.
    void dynamics(const Rubble* rubble);
    void fracture(const struct Breach& breach);
    // Move um modelo posto pelo editor sem mexer na colisão; escala 0 esconde. Ignora id sem modelo.
    void placeModel(std::string_view id, glm::vec3 position, float yaw, float scale);
    // O mesmo para uma peça que anda aos poucos: refaz só as sombras em volta e não recomeça a imagem acumulada.
    void slideModel(std::string_view id, glm::vec3 position, float yaw, float scale);
    // Peças da frota à vista neste quadro; as que faltam somem. Uma vez por quadro, antes de draw.
    void fleet(std::span<const ModelPose> poses);
    // Farol do veículo; potência zero apaga.
    void headlight(int vehicle, glm::vec3 position, glm::vec3 direction, float power);
    bool loadPackage(const char* path);
    bool vsync() const;
    void setVSync(bool enabled);
    const char* unlockedMode() const; // Nulo se a superfície exigir FIFO.
    const std::string& upscaleUnavailable() const; // Vazio quando o DLSS pode ser usado.
    const std::string& raysUnavailable() const; // Vazio quando os reflexos por raios podem ser usados.
    // Não medir quadros descartados ao recriar a swapchain.
    bool draw(const View& view, bool panel, const char* capturePath);
    void refreshMemory();
    void reportMemory(); // Imprime residência e pico por classe de recurso.
    void enableProfile();
    void detailPasses(bool on); // Mede cada passe a partir do próximo quadro, em vez de só os quatro grupos.
    void resetWork();
    Resources resources() const;
    // ImTextureID da imagem em que a cena é desenhada quando `View::area` está definido.
    std::uint64_t picture() const;
    // Vigilância: cena real offscreen (FOV ~78°) e texturas RGBA8 para o ImGui.
    // Slots 0..2: câmeras; 3: álbum; 4..7: ilustrações do projeto. Alocação sob demanda.
    // verticalFovDegrees: FOV vertical alvo do feed (14..75 no modo foto).
    // Não espera a GPU: devolve false enquanto a captura anterior estiver em voo.
    bool requestFeed(const View& view, std::uint32_t width, std::uint32_t height,
                     float verticalFovDegrees = 78.f);
    // RGBA8 da última captura pedida; vazio enquanto a GPU não terminar.
    std::vector<std::uint8_t> takeFeed();
    float baseFov() const; // FOV vertical do pacote; View.zoom é relativo a ele.
    std::uint64_t uploadFeedTexture(std::uint32_t slot, std::uint32_t width, std::uint32_t height,
                                    const std::uint8_t* pixels);
#ifdef VIGILIA_DEVELOPMENT
    const Sectors& sectors() const;
    void reloadShaders();
    bool reloadScene();
#endif
private:
    struct State;
    struct Draft;
    Scene& scene();
    const Scene& scene() const;
    std::shared_ptr<State> state;
    std::shared_ptr<Draft> draft;
    std::shared_ptr<Room> residence;
};

struct Pose { GlobalPoint eye; glm::vec3 forward; };
Pose cameraIn(const Renderer&, std::string_view room);
Pose lookPose(glm::dvec3 eye, glm::dvec3 look);
}
