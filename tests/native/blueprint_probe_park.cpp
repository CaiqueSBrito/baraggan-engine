// No lugar de nodes/energia.cpp, só na sonda: `energia.mudar` espera a resposta de um sistema, como farão os nós demorados.
#include "../../src/blueprint/nodes/energia.hpp"

#include <array>
#include <vector>

extern std::vector<venn::Ticket> parked;

namespace venn {
namespace {
constexpr std::array<NodeEntry, 2> kEntries{{
    {"energia.mudar", [](NodeCall& call) { parked.push_back(call.park()); }},
    {"energia.ligada", [](NodeCall& call) { call.out(call.systems.power ? 1 : 0, true); }}, // Com energia, erra a saída.
}};
} // namespace

std::span<const NodeEntry> powerNodes() { return kEntries; }
} // namespace venn
