#include "itens.hpp"

#include <array>
#include <cmath>
#include <utility>

namespace venn {
namespace {

// Os itens da cena; nulo depois de parar o grafo.
Items* itens(NodeCall& call, const char* node) {
    if (!call.systems.items)
        call.stop(std::string(node) + ": esta cena não tem itens nem aparelhos. Remova o nó ou abra uma cena sem ocorrência.");
    return call.systems.items;
}
// O mesmo, com o item do primeiro pino conferido.
Items* comItem(NodeCall& call, const char* node) {
    Items* items = itens(call, node);
    if (!items || items->known(call.text(0))) return items;
    call.stop(std::string(node) + ": o item \"" + std::string(call.text(0)) +
              "\" não existe neste jogo. Crie-o em Itens do jogo ou corrija o nome.");
    return nullptr;
}
// O mesmo, com o aparelho do primeiro pino conferido.
Items* comAparelho(NodeCall& call, const char* node) {
    Items* items = itens(call, node);
    if (!items || items->gadget(call.target(0))) return items;
    call.stop(std::string(node) + ": o alvo não é um aparelho. Marque o objeto como TV, amplificador ou gravador.");
    return nullptr;
}
Items* comColocado(NodeCall& call, const char* node) {
    Items* items = itens(call, node);
    if (!items || call.target(0).kind == Target::Kind::Placed) return items;
    call.stop(std::string(node) + ": o alvo não é um item colocado. Use a saída objeto de Colocar item ou a mira no grupo dele.");
    return nullptr;
}
int inteiro(NodeCall& call, std::size_t pin) { return int(std::lround(call.number(pin))); }
bool recipiente(NodeCall& call, const char* node, std::size_t pin) {
    if (!call.text(pin).empty() && call.text(pin).size() <= 32) return true;
    call.stop(std::string(node) + ": dê ao recipiente um nome de até 32 letras, como mao ou deposito.");
    return false;
}
// Segue por feito ou por recusado.
void seguir(NodeCall& call, bool done) { call.go(done ? 0 : 1); }

void mudar(NodeCall& call) {
    Items* items = comItem(call, "item.mudar");
    if (items && recipiente(call, "item.mudar", 1)) seguir(call, items->change(call.text(0), call.text(1), inteiro(call, 2)));
}
void passar(NodeCall& call) {
    Items* items = comItem(call, "item.passar");
    if (!items || !recipiente(call, "item.passar", 1) || !recipiente(call, "item.passar", 2)) return;
    seguir(call, items->pass(call.text(0), call.text(1), call.text(2), inteiro(call, 3)));
}
void quantidade(NodeCall& call) {
    if (const Items* items = comItem(call, "item.quantidade")) call.out(0, double(items->count(call.text(0), call.text(1))));
}
void empunhar(NodeCall& call) {
    Items* items = call.text(0).empty() ? itens(call, "item.empunhar") : comItem(call, "item.empunhar");
    if (items) seguir(call, items->wield(call.text(0)));
}
void empunhado(NodeCall& call) {
    if (const Items* items = itens(call, "item.empunhado")) call.out(0, items->wielded());
}
void colocar(NodeCall& call) {
    Items* items = comItem(call, "item.colocar");
    if (!items) return;
    const Target at = call.target(1);
    if (at.kind != Target::Kind::Point)
        return call.stop("item.colocar: ligue em um ponto, como o de Superfície na mira.");
    if (const auto cause = items->placeable(call.text(0)); !cause.empty())
        return call.stop("item.colocar: " + std::string(cause));
    const auto placed = items->place(call.text(0), at);
    if (placed) call.out(0, *placed);
    seguir(call, placed.has_value());
}
void recolher(NodeCall& call) {
    if (Items* items = comColocado(call, "item.recolher")) seguir(call, items->collect(call.target(0)));
}
void painel(NodeCall& call) {
    if (Items* items = itens(call, "item.painel")) {
        items->openBag(call.flag(0));
        call.go();
    }
}
void pode(NodeCall& call) {
    const Items* items = itens(call, "jogador.pode");
    if (!items) return;
    if (call.text(0) != "lanterna" && call.text(0) != "pessoa" && !comItem(call, "jogador.pode")) return;
    call.out(0, items->allowed(call.text(0)));
}
void lanterna(NodeCall& call) {
    if (Items* items = itens(call, "jogador.lanterna")) {
        items->torch(call.flag(0));
        call.go();
    }
}
void lanternaAcesa(NodeCall& call) {
    if (const Items* items = itens(call, "jogador.lanterna_acesa")) call.out(0, items->torch());
}

void desferir(NodeCall& call) {
    if (Items* items = itens(call, "golpe.desferir")) {
        items->strike({float(call.number(0)), inteiro(call, 1), float(call.number(2)), float(call.number(3))});
        call.go();
    }
}
void firmar(NodeCall& call) {
    if (Items* items = itens(call, "golpe.firmar")) {
        items->brace(call.flag(0));
        call.go();
    }
}
void firme(NodeCall& call) {
    if (const Items* items = itens(call, "golpe.firme")) {
        call.out(0, items->braced());
        call.out(1, double(items->breath()));
    }
}
void recarregar(NodeCall& call) {
    if (Items* items = itens(call, "golpe.recarregar")) items->reload(float(call.number(0)), call.park());
}

void vigiar(NodeCall& call) {
    if (Items* items = comColocado(call, "sensor.vigiar")) {
        items->watch(call.target(0), {std::string(call.text(1)), float(call.number(2)), float(call.number(3)),
                                      float(call.number(4, 360)), float(call.number(5))});
        call.go();
    }
}
void ligar(NodeCall& call) {
    Items* items = comAparelho(call, "aparelho.ligar");
    if (!items) return;
    if (const auto cause = items->power(call.target(0), call.flag(1)); !cause.empty())
        return call.stop("aparelho.ligar: " + std::string(cause));
    call.go();
}
void estado(NodeCall& call) {
    if (const Items* items = comAparelho(call, "aparelho.estado")) {
        const auto now = *items->gadget(call.target(0));
        call.out(0, now.on);
        call.out(1, now.powered);
        call.out(2, now.held);
    }
}
void pegar(NodeCall& call) {
    if (Items* items = comAparelho(call, "aparelho.pegar")) seguir(call, items->take(call.target(0)));
}
void apoiar(NodeCall& call) {
    if (Items* items = itens(call, "aparelho.apoiar")) seguir(call, items->rest(call.target(0)));
}
void nasMaos(NodeCall& call) {
    if (const Items* items = itens(call, "aparelho.nas_maos")) {
        const Target held = items->held();
        call.out(0, bool(held));
        if (held) call.out(1, held);
    }
}
void controles(NodeCall& call) {
    if (Items* items = comAparelho(call, "aparelho.painel")) {
        items->openControls(call.target(0));
        call.go();
    }
}
void monitor(NodeCall& call) {
    if (Items* items = itens(call, "aparelho.monitor")) {
        items->openMonitor();
        call.go();
    }
}
void comandar(NodeCall& call) {
    Items* items = itens(call, "fita.comandar");
    if (!items) return;
    if (!items->recorder(call.target(0)))
        return call.stop("fita.comandar: o alvo não é um gravador. Marque o objeto como gravador.");
    seguir(call, items->tape(call.target(0), call.text(1)));
}
void foto(NodeCall& call) {
    if (Items* items = itens(call, "foto.modo")) {
        items->viewfinder(call.flag(0));
        call.go();
    }
}
void temperatura(NodeCall& call) {
    if (const Items* items = itens(call, "alvo.temperatura")) call.out(0, double(items->heat(call.target(0))));
}
void destacar(NodeCall& call) {
    if (Items* items = itens(call, "tela.destacar")) {
        items->mark(call.target(0), call.flag(1));
        call.go();
    }
}

constexpr auto kEntries = std::to_array<NodeEntry>({
    {"item.mudar", mudar},
    {"item.passar", passar},
    {"item.quantidade", quantidade},
    {"item.empunhar", empunhar},
    {"item.empunhado", empunhado},
    {"item.colocar", colocar},
    {"item.recolher", recolher},
    {"item.painel", painel},
    {"jogador.pode", pode},
    {"jogador.lanterna", lanterna},
    {"jogador.lanterna_acesa", lanternaAcesa},
    {"golpe.desferir", desferir},
    {"golpe.firmar", firmar},
    {"golpe.firme", firme},
    {"golpe.recarregar", recarregar},
    {"sensor.vigiar", vigiar},
    {"aparelho.ligar", ligar},
    {"aparelho.estado", estado},
    {"aparelho.pegar", pegar},
    {"aparelho.apoiar", apoiar},
    {"aparelho.nas_maos", nasMaos},
    {"aparelho.painel", controles},
    {"aparelho.monitor", monitor},
    {"fita.comandar", comandar},
    {"foto.modo", foto},
    {"alvo.temperatura", temperatura},
    {"tela.destacar", destacar},
});

} // namespace

std::span<const NodeEntry> itemNodes() { return kEntries; }

} // namespace venn
