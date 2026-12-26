#pragma once

#include <span>

#include "node.hpp"

namespace venn {

// Eventos por nome, alvos, mira e textos. Os que mexem em fios e propriedades rodam na própria máquina.
std::span<const NodeEntry> coreNodes();

}  // namespace venn
