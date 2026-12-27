#include "criaturas.hpp"

#include <array>

namespace venn {
namespace {

bool requireBeasts(NodeCall& call, const char* id) {
    if (call.systems.beasts) return true;
    call.stop(std::string(id) + ": esta cena não tem criaturas. Remova o nó ou abra uma cena com criaturas.");
    return false;
}

void estado(NodeCall& call) {
    if (!requireBeasts(call, "criatura.estado")) return;
    BeastState s{};
    if (const auto cause = call.systems.beasts->state(call.target(0), s); !cause.empty()) {
        call.stop("criatura.estado: " + cause);
        return;
    }
    call.out(0, s.alive);
    call.out(1, s.visible);
    call.out(2, s.life);
    call.out(3, s.activity);
}

void ferir(NodeCall& call) {
    if (!requireBeasts(call, "criatura.ferir")) return;
    const auto damage = static_cast<float>(call.number(1));
    if (const auto cause = call.systems.beasts->harm(call.target(0), damage, call.text(2), call.text(3)); !cause.empty()) {
        call.stop("criatura.ferir: " + cause);
        return;
    }
    call.go();
}

void prender(NodeCall& call) {
    if (!requireBeasts(call, "criatura.prender")) return;
    if (const auto cause = call.systems.beasts->hold(call.target(0), static_cast<float>(call.number(1))); !cause.empty()) {
        call.stop("criatura.prender: " + cause);
        return;
    }
    call.go();
}

void expor(NodeCall& call) {
    if (!requireBeasts(call, "criatura.expor")) return;
    const auto part = call.text(1);
    if (part.empty()) {
        call.stop("criatura.expor: informe o nome da parte a expor.");
        return;
    }
    if (const auto cause = call.systems.beasts->expose(call.target(0), part, static_cast<float>(call.number(2))); !cause.empty()) {
        call.stop("criatura.expor: " + cause);
        return;
    }
    call.go();
}

void ir(NodeCall& call) {
    if (!requireBeasts(call, "criatura.ir")) return;
    if (const auto cause = call.systems.beasts->command(call.target(0), call.text(1), call.target(2)); !cause.empty()) {
        call.stop("criatura.ir: " + cause);
        return;
    }
    call.go();
}

void hospedar(NodeCall& call) {
    if (!requireBeasts(call, "criatura.hospedar")) return;
    const bool attach = call.flag(1);
    if (attach && !call.given(2)) {
        call.stop("criatura.hospedar: informe o hospedeiro para ligar a criatura.");
        return;
    }
    const Target hostTarget = call.given(2) ? call.target(2) : Target{};
    if (const auto cause = call.systems.beasts->host(call.target(0), attach, hostTarget); !cause.empty()) {
        call.stop("criatura.hospedar: " + cause);
        return;
    }
    call.go();
}

void alimentar(NodeCall& call) {
    if (!requireBeasts(call, "criatura.alimentar")) return;
    const auto food = call.text(1);
    if (food.empty()) {
        call.stop("criatura.alimentar: informe o nome do alimento.");
        return;
    }
    if (const auto cause = call.systems.beasts->feed(call.target(0), food, static_cast<float>(call.number(2))); !cause.empty()) {
        call.stop("criatura.alimentar: " + cause);
        return;
    }
    call.go();
}

constexpr std::array<NodeEntry, 7> kEntries{{
    {"criatura.estado", estado},
    {"criatura.ferir", ferir},
    {"criatura.prender", prender},
    {"criatura.expor", expor},
    {"criatura.ir", ir},
    {"criatura.hospedar", hospedar},
    {"criatura.alimentar", alimentar},
}};

} // namespace

std::span<const NodeEntry> creatureNodes() {
    return kEntries;
}

} // namespace venn
