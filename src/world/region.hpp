#pragma once

#include <glm/vec4.hpp>
#include <string>

namespace venn {

// Região nomeada do mapa, em coordenadas globais XZ.
struct WorldRegion {
    std::string name;
    glm::vec4 bounds; // x0, z0, x1, z1.
};

} // namespace venn
