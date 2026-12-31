#pragma once

// Operações de cada domínio; o catálogo procura nelas a função de cada nó. O domínio sem arquivo não existe.
#include "energia.hpp"
#include "veiculo.hpp"
#include "nucleo.hpp"
#include "tela.hpp"
#if __has_include("casa.hpp")
#include "casa.hpp"
#endif
#if __has_include("itens.hpp")
#include "itens.hpp"
#endif
#if __has_include("som.hpp")
#include "som.hpp"
#endif
#if __has_include("pessoas.hpp")
#include "pessoas.hpp"
#endif
#if __has_include("inteligencia.hpp")
#include "inteligencia.hpp"
#endif
#if __has_include("criaturas.hpp")
#include "criaturas.hpp"
#endif
#if __has_include("caso.hpp")
#include "caso.hpp"
#endif

namespace venn {

inline constexpr std::span<const NodeEntry> (*nodeTables[])() = {
    coreNodes,
    powerNodes,
    vehicleNodes,
    screenNodes,
#if __has_include("casa.hpp")
    houseNodes,
#endif
#if __has_include("itens.hpp")
    itemNodes,
#endif
#if __has_include("som.hpp")
    soundNodes,
#endif
#if __has_include("pessoas.hpp")
    peopleNodes,
#endif
#if __has_include("inteligencia.hpp")
    intelligenceNodes,
#endif
#if __has_include("criaturas.hpp")
    creatureNodes,
#endif
#if __has_include("caso.hpp")
    storyNodes,
#endif
};

} // namespace venn
