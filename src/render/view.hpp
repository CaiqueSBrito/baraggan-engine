#pragma once

#include "dust.hpp"
#include "../world/origin_frame.hpp"
#include "../world/lights.hpp"
#include "tv_screen.hpp"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <array>
#include <optional>
#include <vector>

namespace venn {
// Reconstrução opcional por DLSS; Off mantém o TAA na resolução da janela.
enum class Upscale { Off, Native, Quality, Balanced, Performance };
inline constexpr std::array upscaleKeys{"off", "native", "quality", "balanced", "performance"};
inline constexpr std::array upscaleNames{"Desligado (TAA)", "Nativo", "Qualidade", "Equilibrado", "Desempenho"};
// A licença do SDK pede a atribuição onde a opção aparece.
inline constexpr auto upscaleCredit = "NVIDIA DLSS. © NVIDIA Corporation.";
inline constexpr size_t maxRig = 24;           // Peças articuladas do veículo; scene/vehicle.py: MAX_PARTS.
inline constexpr size_t rigSlots = maxRig + 1; // A última fatia é o chassi.
inline constexpr size_t maxWipers = 2;         // Palhetas que limpam a chuva; shaders/light.slang: Frame.
// Veículo dirigível no quadro, preenchido pelo runtime. `present` falso deixa o chassi na pose de repouso.
struct VehicleView {
    bool present = false;
    glm::dvec3 position{};        // Global, da origem do chassi, já interpolada: a base local não a move.
    glm::quat rotation{1,0,0,0};  // Do repouso para agora.
    std::array<float,4> spin{};   // Radianos acumulados por roda, na ordem do perfil; positivo rola para +X.
    std::array<float,4> travel{}; // Metros no Y do chassi desde o repouso; positivo sobe.
    float steer = 0;              // Radianos das dianteiras; positivo para +Z.
    float steeringWheel = 0;      // De -1 a 1, no mesmo sentido.
    std::array<float,2> doors{};  // Abertura de 0 a 1: motorista e passageiro.
    float tailgate = 0, wiper = 0;      // De 0 a 1.
    float speed = 0, rpm = 0; // m/s com sinal e rotação do motor.
    bool power = false, headlights = false, brake = false, reverse = false;
    bool hazardFlash = false; // Só o lampejo da peça; não projeta feixe de farol.
    bool operator==(const VehicleView&) const = default;
};
enum class WeatherPeriod;
// Amostra do quadro: vento X/Z e rajada em m/s, visibilidade em m; hour é a hora do calendário da partida.
struct ViewWeather {
    glm::vec2 wind;
    float gust, cloud, visibility, temperature, electrical, surfaceWater, moonLight, hour;
    int month, day;
    WeatherPeriod period;
};
// Sangue empoçado no chão.
struct BloodPool { glm::vec3 at, normal; float radius; };

struct View {
    glm::vec3 eye, forward;
    OriginFrame origin{}; // Fotografia da base da partida neste quadro.
    uint64_t cameraCut{}; // Corte sem troca de base (teleporte ou restauração).
    bool sameHistory(const View& before) const {
        // encode guarda as duas vistas na planta. A matriz anterior usa a base do quadro atual.
        return cameraCut == before.cameraCut;
    }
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
    std::optional<ViewWeather> climate;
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
    VehicleView vehicle;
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
    std::vector<BloodPool> pools; // Da mais próxima à mais distante; além de oito, as últimas não aparecem.
    glm::vec4 clearing{}; // Corpo que a câmera acompanha e quanto a folhagem até ele se dissolve, de 0 a 1.
    // Desloca os pontos da vista de `d` (espaço do pacote) sem tocar `origin`.
    void shiftPoints(glm::vec3 d, int doors) {
        eye += d;
        if (torch) { torch->from += d; torch->to += d; }
        for (auto& tv : televisions) tv.center += d;
        dustFeet += glm::vec4(d, 0.f);
        clearing += glm::vec4(d, 0.f);
        for (auto& pool : pools) pool.at += d;
        for (size_t i = 0; i < dustBreach.size(); i += 2) dustBreach[i] += glm::vec4(d, 0.f);
        const glm::vec2 D(d.x, d.z);
        const size_t n = std::min<size_t>(static_cast<size_t>(doors), motion.size());
        for (size_t i = 0; i < n; ++i) {
            const float x = motion[i].x, y = motion[i].y;
            if (x == 0.f && y == 0.f) continue;
            const glm::vec2 R = D.x * glm::vec2(x, y) + D.y * glm::vec2(-y, x);
            const glm::vec2 corr = D - R;
            motion[i].z += corr.x;
            motion[i].w += corr.y;
        }
    }
};
} // namespace venn
