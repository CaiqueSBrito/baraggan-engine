#pragma once

#include <cstddef>
#include <cstdint>

namespace venn {
// Quanto do elenco está carregado: modelos no catálogo, na memória e em cena, com os bytes de cada orçamento.
struct CastUsage {
    uint32_t catalog{}, loaded{}, shown{}, layers{};
    size_t ram{}, vram{};
};
}
