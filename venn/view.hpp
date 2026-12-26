#pragma once

#include "dust.hpp"
#include "lights.hpp"
#include "tv_screen.hpp"

#include <glm/glm.hpp>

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
} // namespace venn
