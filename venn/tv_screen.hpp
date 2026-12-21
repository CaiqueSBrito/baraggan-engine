#pragma once

#include <glm/glm.hpp>
#include <cmath>

// Dados puros da tela da TV; o shader tv_program.slang consome estes valores.
// No espaço local de game/Props/Electronics/tv.glb (material único "tv"), a
// frente (botões ChannelMesh e VolumeMesh) encara +Z, a largura corre em X e
// a altura em Y. O bloco emissivo calibrado mede 0,47 × 0,32 × 0,015 m, com
// face frontal a +0,2295 m em +Z e centro vertical a +0,221 m em +Y da raiz.
// Com yaw = 90° na convenção de Studio::Instance::place (local +Z -> +X,
// local +X -> -Z), o resultado coincide com a antiga orientação fixa em +X.
namespace venn::tv {
constexpr float width = .47f;
constexpr float height = .32f;
constexpr float depth = .015f;
constexpr float clearance = .02f;
constexpr float blockCenter = .222f;              // .02 + .015/2 + centro local.
constexpr float frontOffset = blockCenter + depth * .5f; // .2295 m na frente local (+Z).
constexpr float verticalOffset = .221f;           // Centro vertical local (+Y).
constexpr float halfWidth = width * .5f;
constexpr float halfHeight = height * .5f;

struct Screen {
    glm::vec3 center{};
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
    out.center = position + forward * (frontOffset * scale.z) + upDir * (verticalOffset * scale.y);
    out.right = rightDir * (halfWidth * scale.x);
    out.up = upDir * (halfHeight * scale.y);
    out.channel = channel;
    out.powered = powered;
    return out;
}

inline Screen screen(const glm::vec3& position, float yawDeg, float scale,
                     int channel, bool powered) {
    return screen(position, yawDeg, glm::vec3{scale}, channel, powered);
}

// Rotação 3D por quaternion [x, y, z, w].
inline Screen screen(const glm::vec3& position, const glm::vec4& rotation, const glm::vec3& scale,
                     int channel, bool powered) {
    const float len = glm::length(rotation);
    const glm::vec4 q = len > 1e-6f ? rotation / len : glm::vec4{0.f, 0.f, 0.f, 1.f};
    const glm::vec3 qxyz{q.x, q.y, q.z};
    auto rotate = [&](const glm::vec3& v) {
        return v + 2.f * glm::cross(qxyz, glm::cross(qxyz, v) + q.w * v);
    };
    const glm::vec3 forward = rotate({0.f, 0.f, 1.f});
    const glm::vec3 rightDir = rotate({1.f, 0.f, 0.f});
    const glm::vec3 upDir = rotate({0.f, 1.f, 0.f});
    Screen out;
    out.center = position + forward * (frontOffset * scale.z) + upDir * (verticalOffset * scale.y);
    out.right = rightDir * (halfWidth * scale.x);
    out.up = upDir * (halfHeight * scale.y);
    out.channel = channel;
    out.powered = powered;
    return out;
}

// Ponte da Etapa A: mantém a antiga orientação fixa em +X (yaw = 90°, escala 1).
inline Screen screen(const glm::vec3& root, int channel, bool powered) {
    return screen(root, 90.f, 1.f, channel, powered);
}
} // namespace venn::tv
