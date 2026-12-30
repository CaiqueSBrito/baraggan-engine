#pragma once
#include <algorithm>

// Quando um corpo troca entre a malha de perto e a simples.
namespace venn {
// Criatura: `span` é a maior medida do corpo em repouso, em metros. Uma baixa e comprida, ou larga, vale pelo
// comprimento, e não pela altura.
inline float creatureSimplifies(float span) { return std::max(4.6f, 4.f * span); }

// Distância até os pés, ao quadrado, a partir da distância `base`, com folga para não piscar no limite.
// `coarse` é se o corpo já está na malha simples.
inline bool keepsFine(float dist2, float base, bool coarse) {
    const float limit = base + (coarse ? -.4f : .4f);
    return dist2 <= limit * limit;
}
}
