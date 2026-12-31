#include "som.hpp"

#include <array>

namespace venn {
namespace {

// Os sons da cena; nulo depois de parar o grafo.
Sounds* sons(NodeCall& call, const char* node) {
    if (!call.systems.sounds)
        call.stop(std::string(node) + ": esta cena não tem sons. Remova o nó ou abra uma cena com som.");
    return call.systems.sounds;
}
bool existe(NodeCall& call, const Sounds& sounds, const char* node, std::string_view clip, bool continuo) {
    if (sounds.known(clip, continuo)) return true;
    call.stop(std::string(node) + ": o som \"" + std::string(clip) + "\" não existe neste jogo. Escolha um da lista de sons.");
    return false;
}

void tocar(NodeCall& call) {
    if (call.text(0).empty()) return call.go();
    Sounds* sounds = sons(call, "som.tocar");
    if (!sounds) return;
    const auto clip = call.text(0);
    if (!existe(call, *sounds, "som.tocar", clip, false)) return;
    sounds->play(clip, call.target(1), float(call.number(2, .6)));
    call.go();
}
void continuo(NodeCall& call) {
    Sounds* sounds = sons(call, "som.continuo");
    if (!sounds || !existe(call, *sounds, "som.continuo", call.text(1), true)) return;
    if (!sounds->hold(call.text(0), call.text(1), float(call.number(2)), call.target(3)))
        return call.stop("som.continuo: já há 8 sons contínuos. Encerre um com volume zero.");
    call.go();
}
void ruido(NodeCall& call) {
    if (call.number(1) <= 0) return call.go();
    if (Sounds* sounds = sons(call, "som.ruido")) {
        sounds->noise(call.target(0), float(call.number(1)));
        call.go();
    }
}
void pedirAjuda(NodeCall& call) {
    if (Sounds* sounds = sons(call, "som.pedir_ajuda")) {
        if (!sounds->help(call.target(0), float(call.number(1))))
            return call.stop("som.pedir_ajuda: escolha o jogador ou um NPC presente.");
        call.go();
    }
}
void recebido(NodeCall& call) {
    if (const Sounds* sounds = sons(call, "som.recebido"))
        call.out(0, double(sounds->received(call.target(0), call.target(1), float(call.number(2)))));
}

constexpr auto kEntries = std::to_array<NodeEntry>({
    {"som.tocar", tocar},
    {"som.continuo", continuo},
    {"som.ruido", ruido},
    {"som.pedir_ajuda", pedirAjuda},
    {"som.recebido", recebido},
});

} // namespace

std::span<const NodeEntry> soundNodes() { return kEntries; }

} // namespace venn
