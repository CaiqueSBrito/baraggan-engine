#include "tela.hpp"

#include <array>
#include <cmath>

namespace venn {
namespace {

// Sem `segundos` ligado, o aviso dura 4 s.
void avisar(NodeCall& call) {
    if (!call.systems.screen) {
        call.stop("tela.avisar: esta cena não tem tela. Remova o nó ou abra uma cena com tela.");
        return;
    }
    const double seconds = call.number(1, 4);
    if (!std::isfinite(seconds) || seconds < 0) {
        call.stop("tela.avisar: segundos precisa ser um número finito e não negativo");
        return;
    }
    if (call.text(0).empty()) return call.go(); // Vazio nos ajustes: o autor não quer o aviso.
    call.systems.screen->notice(call.text(0), static_cast<float>(seconds));
    call.go();
}

constexpr std::array<NodeEntry, 1> kEntries{{
    {"tela.avisar", avisar},
}};

}  // namespace

std::span<const NodeEntry> screenNodes() {
    return kEntries;
}

}  // namespace venn
