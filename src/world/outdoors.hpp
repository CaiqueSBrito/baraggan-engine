#pragma once

#include "room.hpp"
#include <algorithm>
#include <glm/glm.hpp>
#include <optional>

namespace venn {
constexpr float outlook = 80.f; // Até onde a vista procura uma superfície, em metros.

// Nada entre o olho e o ponto. `reach(raio)` devolve os metros até a primeira superfície, ou `outlook`.
template<class Reach>
bool unobstructed(glm::vec3 eye, glm::vec3 point, Reach&& reach) {
    const glm::vec3 way = point-eye;
    const float far = glm::length(way);
    return far > 1e-3f && far < outlook && reach(way/far) > far-.05f;
}

// Chão de fora no centro da vista; vazio quando ela não o mostra. Fora dos cômodos o chão é y = 0, como para quem
// anda, com ou sem malha embaixo. Uma parede no caminho leva o ponto ao pé dela; nenhum ponto cai dentro da casa.
// Com a câmera no horizonte, vale o primeiro ponto livre de 2,2 a 6 m. `seen(ponto)`: aparece na tela.
template<class Reach, class Seen>
std::optional<glm::vec3> outdoors(const Room& room, glm::vec3 eye, glm::vec3 forward, Reach&& reach, Seen&& seen) {
    if (eye.y <= 0.f) return {};
    const auto open = [&](glm::vec3 p) { return !room.zone({p.x,.1f,p.z}) && seen(p); };
    const glm::vec3 ray = glm::normalize(forward);
    if (ray.y < -.05f) {
        const float clear = reach(ray), far = clear < outlook ? std::max(0.f,clear-.02f) : eye.y/-ray.y;
        if (far > outlook) return {};
        const glm::vec3 hit = eye+ray*far, p(hit.x,0.f,hit.z);
        // O piso de um andar que avança sobre o terreno também é da casa.
        return !room.zone(hit+glm::vec3(0,.1f,0)) && open(p) ? std::optional(p) : std::nullopt;
    }
    const glm::vec2 way(ray.x,ray.z);
    if (room.zone(eye) || glm::length(way) < 1e-4f) return {};
    const glm::vec2 ahead = glm::normalize(way);
    for (float t = 2.2f; t <= 6.f; t += .4f) {
        const glm::vec3 p(eye.x+ahead.x*t,0.f,eye.z+ahead.y*t);
        if (open(p) && unobstructed(eye,p+glm::vec3(0,.1f,0),reach)) return p;
    }
    return {};
}
} // namespace venn
