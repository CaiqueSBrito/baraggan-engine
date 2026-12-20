#pragma once

#include <glm/glm.hpp>
#include <array>
#include <vector>

namespace venn {
class Audio;
struct View;

// VIG6: eixo local X e sua perpendicular no plano do piso, em metros.
struct Body {
    glm::vec2 center, half, axis;
    float bottom, top;
};
static_assert(sizeof(Body) == 32);
struct Room {
    enum { SideDoor, RearDoor, Table, Chair, Rug, Radiogram, FirstFixed };
    std::array<glm::vec3,3> clues;
    std::vector<Body> bodies;
};

struct Movement {
    glm::vec2 direction{};
    bool sprint{}, crouch{}, grab{};
};

class Exploration {
public:
    Exploration(const Room& room, const View& start);
    void advance(View& view, Movement input, float dt, Audio& audio);
    void interact();
    bool focused() const { return inspecting() || focus > 0; }
    bool inspecting() const { return inspection >= 0; }
    const char* action() const;
    const char* observation() const;
    unsigned examined = 0;

private:
    const Room& room;
    std::array<Body, Room::Rug> moving;
    const Body& body(int i) const { return i < Room::Rug ? moving[i] : room.bodies[i]; }
    bool clear(int index, const Body& candidate, glm::vec2 player) const;
    void swing(View& view, int index, float dt);
    void walk(View& view, glm::vec2 delta);
    void aim(const View& view);
    glm::vec3 clue(int index) const;

    glm::vec2 position;
    glm::vec3 oldDirection{};
    float standing, lowered = 0, gait = 0, effort = 0, focus = 0;
    struct Door { float angle = 0; bool open = false, blocked = false; } doors[2];
    int target = -1, evidence = -1, held = -1, inspection = -1;
};
} // namespace venn
