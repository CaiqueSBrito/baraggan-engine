#pragma once

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <array>
#include <cstdint>

namespace venn {
// VIG9: o último byte de dia, entardecer e noite guarda microtextura, condensação e movimento.
struct Vertex {
    glm::vec3 position, normal;
    glm::vec2 uv;
    float layer, occlusion, sky;
    uint32_t day, dusk, night, lamp;
};
static_assert(sizeof(Vertex) == 60);

// Trecho de uma malha com vários corpos. Os vértices de cada corpo são contíguos; os índices vêm
// em três faixas, cada uma com os corpos na mesma ordem: opacos | recorte com sombra | recorte sem sombra.
struct MeshPart {
    uint32_t vertices{};
    std::array<uint32_t,3> bands{};
};
}
