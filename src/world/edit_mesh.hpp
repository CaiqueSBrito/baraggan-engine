#pragma once

#include "../../scene/vertex.hpp"
#include "visibility.hpp"
#include <span>
#include <vector>

namespace venn {
struct Room;
struct Studio;

// Espelho de CPU só na janela de autoria. Os intervalos alterados são enviados
// na próxima gravação de comandos, nunca no meio de um quadro em voo.
struct EditMesh {
    struct Range { uint32_t vertex, vertices, batch, count; };
    std::vector<Vertex> vertices;
    std::vector<uint32_t> indices;
    std::vector<Range> uploads;
    std::span<Batch> batches;
    Room* room{};
    Studio* studio{};
    glm::vec3 lamp{};
    float fov{};
};
} // namespace venn
