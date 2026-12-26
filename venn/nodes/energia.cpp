#include "energia.hpp"

#include <array>

namespace venn {
namespace {

void mudar(NodeCall& call) {
    if (!call.systems.power) {
        call.stop("energia.mudar: esta cena não tem energia. Remova o nó ou abra uma cena com energia.");
        return;
    }
    call.systems.power->set(call.flag(0));
    call.go();
}

void ligada(NodeCall& call) {
    if (!call.systems.power) {
        call.stop("energia.ligada: esta cena não tem energia. Remova o nó ou abra uma cena com energia.");
        return;
    }
    call.out(0, call.systems.power->on());
}

constexpr std::array<NodeEntry, 2> kEntries{{
    {"energia.mudar", mudar},
    {"energia.ligada", ligada},
}};

}  // namespace

std::span<const NodeEntry> powerNodes() {
    return kEntries;
}

}  // namespace venn
