#pragma once

#include <glm/glm.hpp>
#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include "dust.hpp"
#include "lights.hpp"
#include "tv_screen.hpp"
#include <vector>

struct SDL_Window;

namespace venn {
class Actors;
class Rubble;
struct ModelPose;
struct Room;
struct RoomAir;
struct EditMesh;
struct Resources;
// Reconstrução opcional por DLSS; Off mantém o TAA na resolução da janela.
enum class Upscale { Off, Native, Quality, Balanced, Performance };
inline constexpr std::array upscaleKeys{"off", "native", "quality", "balanced", "performance"};
inline constexpr std::array upscaleNames{"Desligado (TAA)", "Nativo", "Qualidade", "Equilibrado", "Desempenho"};
// A licença do SDK pede a atribuição onde a opção aparece.
inline constexpr auto upscaleCredit = "NVIDIA DLSS. © NVIDIA Corporation.";
struct View {
    glm::vec3 eye, forward;
    float exposure = 1.0f;
    bool lamp = true, flashlight = false, shadows = true;
    bool body = false; // O corpo de quem vê aparece: nada se dissolve junto à lente.
    bool mains = true;
    bool indirect = true, ao = true, reflections = true, temporal = true, atmosphere = true;
    bool rays = false; // Reflexos por raios; exige View::reflections e uma placa que os faça.
    float bulbOffset = 0;
    glm::vec3 daylight{1,0,0}; // Pesos lineares: dia, entardecer, noite.
    double time = 0;
    float rain = 0, wetness = 0, lightning = 0;
    Upscale upscale = Upscale::Off;
    glm::uvec2 area{}; // Tamanho em pixels da imagem da cena no editor; zero = janela inteira.
    bool autoExposure = true;
    float zoom = 1;
    float farther = 0; // Metros somados ao alcance do bairro: do alto, a edição vê além do que o jogo mostra.
    int debug = 0;
    LightMask circuits;
    const char* overlay = nullptr; // Caminho emprestado, válido durante o uso da vista.
    // Cosseno, seno, translação XZ por objeto, na ordem do bake.
    std::array<glm::vec4,128> motion{};
    glm::vec4 dustFeet{}, dustMotion{};
    std::array<glm::vec4, dust::breachFloats> dustBreach{};
    bool bloom = false; // Difusão HDR das altas luzes; ligar no perfil padrão só após medir custo.
    // Foco da lente. `aperture` é o diâmetro dela em metros: zero não desfoca e o passe não existe.
    struct Focus { float distance = 2, aperture = 0; bool front = true; } focus; // `front`: desfoca também antes do foco.
    bool depthOfField = true; // Escolha do jogador; quem conduz `focus` a respeita.
    bool gauge = false;       // Mede a distância no centro da vista, que chega em Metrics::centre.
    std::vector<tv::Screen> televisions; // Uma por TV da casa; vazio não desenha tela.
    struct Torch { glm::vec3 from, to; };
    std::optional<Torch> torch; // Lanterna longe da câmera; vazio a prende ao olho.
};

enum Effect { Characters, Sun, Streaming, Lamp, Beam, Probe, Materials, Glass, FogPass, Reflection, Lighting, Dust, Meter, DefocusPass, BloomPass, Resolve, EffectCount };

struct Metrics {
    std::string adapter;
    uint32_t width{}, height{}, triangles{};
    uint32_t innerWidth{}, innerHeight{}; // Tamanho em que a cena é desenhada antes da reconstrução.
    uint32_t visibleTriangles{}, occluded{}, uploads{}, evictions{};
    uint32_t frame{}, gpuFrame = UINT32_MAX; // Quadro apresentado e quadro a que pertencem os tempos de GPU.
    double fenceMs{}, acquireMs{}, presentMs{};
    double cpuMs{}, gpuMs{};
    double shadowsMs{}, surfacesMs{}, lightingMs{}, resolveMs{};
    std::array<double,EffectCount> effects{};
    float centre{}; // Metros ao longo do olhar até o que está no centro da vista; zero sem View::gauge.
    uint64_t allocated{}, localUsage{}, localBudget{};
    uint64_t usagePeak{}, budgetLow{UINT64_MAX};
    bool driverBudget{};
};

class Renderer {
public:
    Renderer(SDL_Window* window, bool validation, bool capture, EditMesh* edit = nullptr,
             const char* package = nullptr, const Actors* actors = nullptr);
    ~Renderer();
    View initial;
    Metrics metrics;
    const Room& room() const;
    Room& world();
    std::span<const RoomAir> ambients() const; // Na ordem de Room::zones.
    void dynamics(const Rubble* rubble);
    void fracture(const struct Breach& breach);
    // Move um modelo posto pelo editor sem mexer na colisão; escala 0 esconde. Ignora id sem modelo.
    void placeModel(std::string_view id, glm::vec3 position, float yaw, float scale);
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
    void resetWork();
    Resources resources() const;
    // ImTextureID da imagem em que a cena é desenhada quando `View::area` está definido.
    std::uint64_t picture() const;
    // Vigilância: cena real offscreen (FOV ~78°) e texturas RGBA8 para o ImGui.
    // Os slots 1..3 são reutilizados; recursos só são criados quando usados.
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
    void reloadShaders();
    bool reloadScene();
#endif
private:
    struct State;
    std::unique_ptr<State> state;
};

struct Pose { glm::vec3 eye, forward; };
Pose cameraIn(const Renderer&, std::string_view room);
Pose lookPose(glm::vec3 eye, glm::vec3 look);
}
