#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
#include <stop_token>
#include <vector>

namespace venn {
struct Vertex;
struct IndexRange { uint32_t first, count; };

// Desvio máximo, em metros, de cada nível em relação à malha integral.
constexpr std::array simplerErrors{.002f,.008f};
// Nível 0 é a malha integral.
using MeshLevels = std::array<IndexRange,simplerErrors.size()+1>;

// Nível mais simples dentro do desvio tolerado, em metros.
constexpr uint8_t coarsest(float deviation) {
    uint8_t level = 0;
    while (level < simplerErrors.size() && simplerErrors[level] < deviation) ++level;
    return level;
}
// O mesmo, com folga para simplificar: parado na fronteira, o modelo não alterna.
constexpr uint8_t settle(uint8_t previous, float deviation) {
    const auto level = coarsest(deviation);
    return level <= previous ? level : std::max(previous,coarsest(.8f*deviation));
}

struct SimplerMeshes {
    std::vector<MeshLevels> levels;
    // A anexar depois dos índices recebidos; os vértices são os mesmos. Cada nível
    // repete a ordem das malhas, para que vizinhas do mesmo nível sigam contíguas.
    std::vector<uint32_t> indices;
};

// Malha com `whole` fica só no nível integral.
struct MeshSource { IndexRange range; bool whole; };
// Metros de desvio equivalentes a uma unidade de luz gravada no vértice. O erro é uma média da área: uma parede
// grande só guarda o escurecimento perto do chão com o peso maior, à custa de cerca do dobro dos triângulos.
constexpr float lightWeight = .25f, wideLightWeight = 3.f;
// `workers` zero usa todos os núcleos. Interrompida por `stop`, devolve níveis incompletos.
SimplerMeshes simplify(std::span<const Vertex> vertices, std::span<const uint32_t> indices,
                       std::span<const MeshSource> meshes, float light = lightWeight,
                       uint32_t workers = 0, std::stop_token stop = {});
}
