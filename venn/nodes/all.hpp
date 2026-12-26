#pragma once

// Operações de cada domínio; o catálogo procura nelas a função de cada nó.
#include "energia.hpp"
#include "nucleo.hpp"
#include "tela.hpp"

namespace venn {

inline constexpr std::span<const NodeEntry> (*nodeTables[])() = {coreNodes, powerNodes, screenNodes};

} // namespace venn
