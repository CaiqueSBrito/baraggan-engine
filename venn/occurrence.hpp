#pragma once

#include <glm/vec3.hpp>
#include <array>
#include <cstdint>

namespace venn {
enum Resident { Mara, Daren, Lia, Nilo, Parasite, ActorCount };
struct Actor {
    glm::vec3 feet{};
    float yaw{}, speed{}, talk{}, blink{}, hurt{};
    bool visible = true, alive = true;
};
struct GameState {
    std::array<Actor,ActorCount> actors{};
    float elapsed{}, noise{}, feedback{};
    bool evacuated{}, expelled{}, rescued{}, critical{}, damaged{};
    int speaking = -1;
};
}
