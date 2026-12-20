#pragma once

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <cstdint>

namespace venn {
// VIG8: o último byte de dia, entardecer e noite guarda microtextura, condensação e movimento.
struct Vertex {
    glm::vec3 position, normal;
    glm::vec2 uv;
    float layer, occlusion, sky;
    uint32_t day, dusk, night, lamp;
};
static_assert(sizeof(Vertex) == 60);
}
