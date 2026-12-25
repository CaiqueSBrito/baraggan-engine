#pragma once

#include "vertex.hpp"
#include <cstdint>
#include <span>
#include <vector>

// Entradas do cálculo da luz indireta, comuns à CPU (daylight.cpp) e à placa de vídeo (daylight_gpu.cpp).
struct Pane {
    glm::vec3 center, horizontal, vertical;
};
static_assert(sizeof(Pane) == 36);
struct Lamp {
    glm::vec3 position;
    float power, radius;
};
static_assert(sizeof(Lamp) == 20);
// Grade de luz de uma casa: limites em metros e lugar, em células, no atlas que reúne todas.
struct Volume {
    float left, front, right, back, top;
    uint32_t at, width, depth;
    bool holds(glm::vec3 p) const { return p.x >= left && p.x <= right && p.z >= front && p.z <= back && p.y <= top; }
};
static_assert(sizeof(Volume) == 32);

// Vidros que iluminam cada casa. A janela de uma não ilumina o interior de outra; a que não está em casa
// nenhuma vale para todas.
std::vector<std::vector<Pane>> glassOf(std::span<const Volume> volumes, std::span<const Pane> windows);

// Direção `i` de `count` numa meia esfera em volta de Z, com a densidade do cosseno, e numa esfera inteira.
glm::vec3 hemisphere(int i, int count);
glm::vec3 sphere(int i, int count);

// Onde uma peça atravessa outra, os vértices enterrados recebem a luz do outro lado,
// e a interpolação a traz para a face visível. Eles passam a repetir os vizinhos da mesma face.
void unbury(venn::Vertex* vertices, uint32_t count, const uint32_t* indices, uint32_t triangles,
            uint8_t* buried, const uint8_t* mask);
