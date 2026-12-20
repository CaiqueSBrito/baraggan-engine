#pragma once

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <cstdint>

namespace venn {
// VIG2: 11 floats e quatro bytes de luz difusa no mesmo buffer do bake e do Vulkan.
struct Vertex {
    glm::vec3 position, normal;
    glm::vec2 uv;
    float layer, occlusion, sky;
    uint32_t bounce;
};
static_assert(sizeof(Vertex) == 48);
}
