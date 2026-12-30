#pragma once

#include <glm/vec2.hpp>

namespace venn {
constexpr float playerStandingEye = 1.78f; // olho em pé, do piso, qualquer que seja o ponto de partida

struct Movement {
    glm::vec2 direction{};
    bool sprint{}, crouch{}, grab{};
};
} // namespace venn
