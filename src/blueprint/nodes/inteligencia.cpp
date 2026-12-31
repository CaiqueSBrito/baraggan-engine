#include "inteligencia.hpp"

#include "../domains/inteligencia.hpp"
#include "pessoas.hpp"
#include "som.hpp"

#include <array>
#include <cmath>
#include <string_view>

namespace venn {
namespace {

std::string_view npcId(NodeCall& call, const IntelligenceDomain* domain, std::size_t pin) {
    if (!domain || !call.systems.people || !call.systems.targets) return {};
    const Target target = call.target(pin);
    if (target.kind != Target::Kind::Npc) return {};
    const auto status = call.systems.people->state(target);
    if (!status || status->condition == Condition::Dead || status->buried
        || same(target, call.systems.people->carried())) return {};
    const auto id = call.systems.targets->about(target).id;
    return !id.empty() && domain->present(target, id) ? id : std::string_view{};
}

void informar(NodeCall& call) {
    auto* domain = intelligenceDomain(call.systems);
    const auto from = npcId(call, domain, 0);
    const auto to = npcId(call, domain, 1);
    const double reach = call.number(3, 4);
    if (!domain || from.empty() || to.empty() || from == to || !std::isfinite(reach)
        || reach < .25 || reach > 12 || !call.systems.sounds
        || !(call.systems.sounds->received(call.target(0), call.target(1), float(reach)) >= .05f))
        return call.go(1);
    call.go(domain->memory().inform(from, to, call.text(2)) ? 0 : 1);
}

void corrigir(NodeCall& call) {
    auto* domain = intelligenceDomain(call.systems);
    const auto who = npcId(call, domain, 0);
    call.go(domain && !who.empty() && domain->memory().correct(who, call.text(1), call.flag(2)) ? 0 : 1);
}

void esquecer(NodeCall& call) {
    auto* domain = intelligenceDomain(call.systems);
    const auto who = npcId(call, domain, 0);
    call.go(domain && !who.empty() && domain->memory().forget(who, call.text(1)) ? 0 : 1);
}

void lembra(NodeCall& call) {
    auto* domain = intelligenceDomain(call.systems);
    const auto who = npcId(call, domain, 0);
    const auto fact = call.text(1);
    const auto* memory = domain && !who.empty() ? domain->memory().remember(who, fact) : nullptr;
    if (!memory) {
        call.out(0, false);
        for (std::size_t pin = 1; pin < 5; ++pin) call.out(pin, "");
        return;
    }
    const auto* definition = domain->memory().package()->memoryFact(fact);
    const bool direct = memory->path.size() == 1;
    call.out(0, true);
    call.out(1, direct ? "direta" : "relato");
    call.out(2, std::string_view(definition->subject));
    call.out(3, std::string_view(memory->path.front()));
    call.out(4, direct ? std::string_view(definition->subject)
                       : std::string_view(memory->path[memory->path.size() - 2]));
}

void acredita(NodeCall& call) {
    auto* domain = intelligenceDomain(call.systems);
    const auto who = npcId(call, domain, 0);
    const auto* memory = domain && !who.empty() ? domain->memory().remember(who, call.text(1)) : nullptr;
    call.out(0, memory && memory->believed);
}

void confianca(NodeCall& call) {
    auto* domain = intelligenceDomain(call.systems);
    const auto who = npcId(call, domain, 0);
    const auto peer = npcId(call, domain, 1);
    call.out(0, domain && !who.empty() && !peer.empty() ? domain->memory().trust(who, peer) : 0.0);
}

constexpr auto kEntries = std::to_array<NodeEntry>({
    {"ia.informar", informar},
    {"ia.corrigir", corrigir},
    {"ia.esquecer", esquecer},
    {"ia.lembra", lembra},
    {"ia.acredita", acredita},
    {"ia.confianca", confianca},
});

} // namespace

std::span<const NodeEntry> intelligenceNodes() { return kEntries; }

} // namespace venn
