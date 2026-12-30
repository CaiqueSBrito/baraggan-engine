#include "casa.hpp"
#include "itens.hpp"

#include <array>
#include <cmath>

namespace venn {
namespace {

// A casa da cena; nula depois de parar o grafo.
House* house(NodeCall& call, const char* node) {
    if (!call.systems.house)
        call.stop(std::string(node) + ": esta cena não tem portas, móveis nem estrutura. Remova o nó ou abra uma cena com casa.");
    return call.systems.house;
}

// A casa, se a entrada 0 é uma porta.
House* portas(NodeCall& call, const char* node) {
    House* all = house(call, node);
    if (all && call.target(0).kind != Target::Kind::Door) {
        call.stop(std::string(node) + ": o alvo não é uma porta. Escolha uma porta.");
        return nullptr;
    }
    return all;
}

// Segue, ou para o grafo com a causa.
void finish(NodeCall& call, const char* node, std::string_view cause) {
    if (!cause.empty()) return call.stop(std::string(node) + ": " + std::string(cause));
    call.go();
}

void abrir(NodeCall& call) {
    House* all = portas(call, "porta.abrir");
    if (!all) return;
    all->open(call.target(0), call.flag(1));
    call.go();
}

void trancar(NodeCall& call) {
    House* all = portas(call, "porta.trancar");
    if (!all) return;
    all->lock(call.target(0), call.flag(1));
    call.go();
}

void vedar(NodeCall& call) {
    House* all = portas(call, "porta.vedar");
    if (!all) return;
    all->seal(call.target(0), call.flag(1));
    call.go();
}

void estado(NodeCall& call) {
    const House* all = portas(call, "porta.estado");
    if (!all) return;
    const auto door = all->door(call.target(0));
    call.out(0, door.open);
    call.out(1, door.shut);
    call.out(2, door.locked);
    call.out(3, door.sealed);
}

void segurar(NodeCall& call) {
    if (House* all = house(call, "movel.segurar"))
        finish(call, "movel.segurar", all->drag(call.target(0), float(call.number(1))));
}

void soltar(NodeCall& call) {
    House* all = house(call, "movel.soltar");
    if (!all) return;
    all->drop();
    call.go();
}

void examinar(NodeCall& call) {
    House* all = house(call, "objeto.examinar");
    if (!all) return;
    if (!call.systems.targets->at(call.target(0)))
        return call.stop("objeto.examinar: o alvo não tem lugar na cena. Escolha um objeto ou um ponto.");
    all->examine(call.target(0), call.text(1));
    call.go();
}

void golpear(NodeCall& call) {
    House* all = house(call, "casa.golpear");
    if (!all) return;
    const Target by = call.given(3) ? call.target(3) : call.systems.targets->player();
    finish(call, "casa.golpear",
           all->strike(call.target(0), int(std::lround(call.number(1))), float(call.number(2)), by));
}

void retirar(NodeCall& call) {
    if (House* all = house(call, "escombro.retirar")) call.go(all->clear(float(call.number(0))) ? 0 : 1);
}

void sentar(NodeCall& call) {
    if (House* all = house(call, "jogador.sentar"))
        finish(call, "jogador.sentar", all->sit(call.target(0), float(call.number(1, 1.2))));
}

void levantar(NodeCall& call) {
    if (!house(call, "jogador.levantar")) return;
    if (call.systems.teleport) return call.systems.teleport(call, call.target(0), "jogador.levantar");
    finish(call, "jogador.levantar", call.systems.targets->move(call.systems.targets->player(), call.target(0)));
}

void sentado(NodeCall& call) {
    const Target seat = call.systems.house ? call.systems.house->seat() : Target{}; // Sem casa não há assento.
    call.out(0, bool(seat));
    call.out(1, seat);
}

void pode(NodeCall& call) {
    const auto gear = gearNamed(call.text(0));
    if (!gear) { // Item do projeto: todos sabem, se ele existe.
        if (!call.systems.items || !call.systems.items->known(call.text(0))) {
            call.stop(std::string("jogador.pode: o item \"") + std::string(call.text(0)) +
                      "\" não existe neste jogo. Crie-o em Itens do jogo ou corrija o nome.");
            return;
        }
        call.out(0, true);
        return;
    }
    if (const House* all = house(call, "jogador.pode")) call.out(0, all->can(*gear));
}
void usarMao(NodeCall& call) {
    House* all = house(call, "jogador.usar_mao");
    if (!all) return;
    const Target alvo = call.target(0);
    if (!call.systems.targets->at(alvo) && alvo.kind != Target::Kind::Door) {
        call.stop("jogador.usar_mao: o alvo não tem lugar na cena. Escolha um objeto, uma porta ou um ponto.");
        return;
    }
    const std::string_view gesto = call.text(1);
    const Handling how = gesto == "pegar" ? Handling::Take : gesto == "segurar" ? Handling::Grasp : Handling::Press;
    all->touch(alvo, how, float(call.number(2, 0)));
    call.go();
}
void lanterna(NodeCall& call) {
    if (House* all = house(call, "jogador.lanterna")) {
        all->torch(call.flag(0));
        call.go();
    }
}
void lanternaAcesa(NodeCall& call) {
    if (const House* all = house(call, "jogador.lanterna_acesa")) call.out(0, all->torch());
}
constexpr std::array<NodeEntry, 16> kEntries{{
    {"porta.abrir", abrir},
    {"porta.trancar", trancar},
    {"porta.vedar", vedar},
    {"porta.estado", estado},
    {"movel.segurar", segurar},
    {"movel.soltar", soltar},
    {"objeto.examinar", examinar},
    {"casa.golpear", golpear},
    {"escombro.retirar", retirar},
    {"jogador.sentar", sentar},
    {"jogador.levantar", levantar},
    {"jogador.sentado", sentado},
    {"jogador.pode", pode},
    {"jogador.usar_mao", usarMao},
    {"jogador.lanterna", lanterna},
    {"jogador.lanterna_acesa", lanternaAcesa},
}};

}  // namespace

std::span<const NodeEntry> houseNodes() {
    return kEntries;
}

}  // namespace venn
