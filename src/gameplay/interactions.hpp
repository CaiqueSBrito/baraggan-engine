#pragma once

#include <glm/vec3.hpp>
#include <span>
#include <string_view>
#include <vector>

namespace venn {
struct Drag {
    std::string_view role;
    float speed;
    const char* prompt;
};
struct Clue {
    glm::vec3 at;
    int body;
    float radius;
    const char* prompt;
    const char* note;
    unsigned requiresExamined{};
    const char* alternative{};
    bool operator==(const Clue&) const = default;
};
struct Interactions {
    int doors{};
    std::span<const Drag> drags; // Depois das folhas, na mesma ordem de motion.
    int layer = -1;              // Índice relativo ao fim das folhas; troca o som e o atrito do piso.
    int reserved{};              // Corpos do pacote depois das folhas, antes da geometria comum.
    std::vector<Clue> clues;     // Ordem dos bits de examined.

    int movingEnd() const { return doors + int(drags.size()); }
    int floorLayer() const { return layer < 0 ? -1 : doors + layer; }
    int fixedBegin() const { return doors + reserved; }
    bool draggable(int i) const { return i >= doors && i < movingEnd(); }
    int byRole(std::string_view role) const {
        for (int i = doors; i < movingEnd(); ++i) if (drags[i-doors].role == role) return i;
        return -1;
    }
};
} // namespace venn
