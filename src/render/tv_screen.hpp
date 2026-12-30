#pragma once

#include <glm/glm.hpp>
#include <cmath>

// Dados puros da tela da TV; o shader tv_program.slang consome estes valores.
// No espaço local de modelos/Props/Electronics/tv.glb (material único "tv"), a
// frente (botões ChannelMesh e VolumeMesh) encara +Z, a largura corre em X e
// a altura em Y. As medidas são as do vidro na malha: fica à esquerda dos
// botões e é abaulado. A curva foi medida nele e a imagem fica à frente.
// O yaw segue Studio::Instance::place: em 90°, local +Z -> +X e +X -> -Z.
namespace venn::tv {
constexpr float halfWidth = .185f;
constexpr float halfHeight = .135f;
constexpr float sideOffset = -.062f;     // Centro do vidro em X.
constexpr float verticalOffset = .225f;  // Centro do vidro em Y.
constexpr float frontOffset = .1985f;    // Borda da imagem em Z.
constexpr float glassBulge = .025f;      // Quanto o meio avança sobre a borda.

struct Screen {
    glm::vec3 center{};
    float bulge = glassBulge;
    glm::vec3 right{halfWidth, 0.f, 0.f};
    glm::vec3 up{0.f, halfHeight, 0.f};
    int channel = 2;      // 0 Música, 1 Intervalo, 2 sem sinal (Programa.shader).
    bool powered = false; // Falso desliga/desconecta/desarma: tela preta.
};

inline Screen screen(const glm::vec3& position, float yawDeg, const glm::vec3& scale,
                     int channel, bool powered) {
    const float a = glm::radians(yawDeg);
    const float c = std::cos(a), s = std::sin(a);
    const glm::vec3 forward{s, 0.f, c};
    const glm::vec3 rightDir{c, 0.f, -s};
    const glm::vec3 upDir{0.f, 1.f, 0.f};
    Screen out;
    out.center = position + forward * (frontOffset * scale.z) + rightDir * (sideOffset * scale.x)
        + upDir * (verticalOffset * scale.y);
    out.bulge = glassBulge * scale.z;
    out.right = rightDir * (halfWidth * scale.x);
    out.up = upDir * (halfHeight * scale.y);
    out.channel = channel;
    out.powered = powered;
    return out;
}
} // namespace venn::tv
