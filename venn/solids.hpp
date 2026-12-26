#pragma once
#include <Jolt/Jolt.h>
#include <Jolt/Physics/Collision/Shape/Shape.h>
#include <glm/vec3.hpp>
#include <memory>
#include <vector>

namespace venn {
struct Body;
struct Room;
struct View;
}

// Geometria sólida compartilhada pela casa e pelas quedas: colisores fixos e o runtime do Jolt.
namespace venn::solids {

// Registro global do Jolt. Um por processo; quem guarda o ponteiro mantém o registro vivo.
struct JoltRuntime {
    JoltRuntime();
    ~JoltRuntime();
    JoltRuntime(const JoltRuntime&) = delete;
    JoltRuntime& operator=(const JoltRuntime&) = delete;
};

std::shared_ptr<const JoltRuntime> joltRuntime();

struct FixedBox {
    glm::vec3 center, half;
    float yaw;
    int body = -1; // Em Room::bodies; -1: solo, laje ou degrau.
};
struct Area { glm::vec3 low, high; };

FixedBox fixedBox(const Body& body);

constexpr unsigned maxFixed = 8192;

JPH::ShapeRefC boxShape(glm::vec3 half);

// Colisores fixos da casa, em ordem estável. Com view, portas e móveis saem na pose exibida. Com area, só entram
// os que tocam a área; os de fora nem contam no limite.
std::vector<FixedBox> fixedBoxes(const Room& room, const View* view = nullptr, const Area* area = nullptr);

} // namespace venn::solids
