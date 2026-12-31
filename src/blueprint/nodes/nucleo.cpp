#include "nucleo.hpp"

#include "tela.hpp"

#include <glm/geometric.hpp>

#include <array>
#include <charconv>
#include <cmath>

namespace venn {
namespace {

// A cena com alvos; nulo depois de parar o grafo.
Targets* alvos(NodeCall& call, const char* node) {
    if (!call.systems.targets)
        call.stop(std::string(node) + ": esta cena não tem alvos. Remova o nó ou abra uma cena com alvos.");
    return call.systems.targets;
}

void emitir(NodeCall& call) {
    static const EventId heard = eventNamed("evento.recebido");
    Signal signal{heard, {}, call.text(0), call.target(1)};
    signal.out[0].target = call.target(1);
    signal.out[1].number = call.number(2);
    if (!call.systems.signals.fits(signal)) {
        call.stop("evento.emitir: mais de 256 eventos, ou de 64 KiB de texto, num quadro. Ponha uma espera entre eles.");
        return;
    }
    call.systems.signals.push(signal);
    call.go();
}

void miraAlvo(NodeCall& call) {
    const Targets* targets = alvos(call, "mira.alvo");
    if (!targets) return;
    Target found;
    float metres = float(call.number(0));
    if (const float angle = float(call.number(2)); angle > 0) {
        const Target who = targets->player();
        const glm::vec3 from = *targets->at(who);
        float nearest = HUGE_VALF;
        call.each(call.text(1), [&](const Target& one) {
            const float away = glm::distance(targets->at(one).value_or(from), from);
            if (away >= nearest || !targets->sees(who, one, metres, angle)) return;
            nearest = away;
            found = one;
        });
        metres = nearest;
    } else if (const Aim& aim = targets->aim(); aim.metres <= metres && (!call.given(1) || call.in(aim.target, call.text(1)))) {
        found = aim.target;
        metres = aim.metres;
    }
    if (!found) return;
    call.out(0, true);
    call.out(1, found);
    call.out(2, double(metres));
}

void miraSuperficie(NodeCall& call) {
    const Targets* targets = alvos(call, "mira.superficie");
    if (!targets) return;
    const Aim& aim = targets->surface();
    if (!aim.surface || aim.metres > call.number(0)) return;
    call.out(0, true);
    call.out(1, Target{.kind = Target::Kind::Point, .point = aim.point, .normal = aim.normal});
    call.out(2, aim.wall);
}

void quem(NodeCall& call) {
    if (const Targets* targets = alvos(call, "jogador.quem")) call.out(0, targets->player());
}

void igual(NodeCall& call) { call.out(0, same(call.target(0), call.target(1))); }

void doGrupo(NodeCall& call) { call.out(0, call.in(call.target(0), call.text(1))); }

void nome(NodeCall& call) { call.out(0, call.systems.targets->name(call.target(0))); }

void descricao(NodeCall& call) {
    const auto about = call.systems.targets->about(call.target(0));
    call.out(0, about.id);
    call.out(1, about.note.empty() ? std::string(about.name) : std::string(about.name).append(" - ").append(about.note));
}

void distancia(NodeCall& call) {
    const auto a = call.systems.targets->at(call.target(0)), b = call.systems.targets->at(call.target(1));
    if (!a || !b) {
        call.stop("alvo.distancia: um dos alvos não tem lugar na cena.");
        return;
    }
    call.out(0, double(glm::length(*a - *b)));
}

void ve(NodeCall& call) {
    call.out(0, call.systems.targets->sees(call.target(0), call.target(1), float(call.number(2)), float(call.number(3, 360))));
}

void dono(NodeCall& call) {
    const Targets* targets = alvos(call, "alvo.dono");
    if (!targets) return;
    const auto owner = targets->named(call.owner());
    if (owner && owner->kind != Target::Kind::Rule) return call.out(0, *owner);
    call.stop("alvo.dono: este blueprint é de uma regra da cena, que não tem dono. Escolha o alvo por um parâmetro, ou use o "
              "blueprint num objeto, interruptor ou NPC.");
}

void mostrar(NodeCall& call) {
    if (const auto cause = call.systems.targets->show(call.target(0), call.flag(1)); !cause.empty())
        return call.stop("alvo.mostrar: " + std::string(cause));
    call.go();
}

void pulsar(NodeCall& call) {
    const auto cause = call.systems.targets->pulse(call.target(0), float(call.number(1)), float(call.number(2)));
    if (!cause.empty()) return call.stop("alvo.pulsar: " + std::string(cause));
    call.go();
}

void mover(NodeCall& call) {
    if (call.systems.teleport && same(call.target(0), call.systems.targets->player()))
        return call.systems.teleport(call, call.target(1), "alvo.mover");
    if (const auto cause = call.systems.targets->move(call.target(0), call.target(1)); !cause.empty())
        return call.stop("alvo.mover: " + std::string(cause));
    call.go();
}

// Inteiro sem casas; senão, até duas, com vírgula.
std::string_view decimal(double value, std::array<char, 400>& buffer) {
    value = std::round(value * 100) / 100 + 0.; // Soma zero para não escrever "-0".
    const auto end = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value, std::chars_format::fixed, 2).ptr;
    std::string_view text(buffer.data(), std::size_t(end - buffer.data()));
    if (const auto dot = text.find('.'); dot != text.npos) {
        buffer[dot] = ',';
        text = text.substr(0, text.find_last_not_of('0') + 1);
        if (text.back() == ',') text.remove_suffix(1);
    }
    return text;
}

void montar(NodeCall& call) {
    std::array<char, 400> digits;
    const std::string_view number = decimal(call.number(2), digits);
    std::array<char, 1024> buffer;
    std::size_t size = 0;
    bool whole = true;
    const auto add = [&](std::string_view part) {
        whole = whole && size + part.size() <= buffer.size();
        if (whole) size += part.copy(buffer.data() + size, part.size());
    };
    for (std::string_view left = call.text(0); !left.empty();) {
        const auto brace = left.find('{');
        add(left.substr(0, brace));
        if (brace == left.npos) break;
        left.remove_prefix(brace);
        const bool a = left.starts_with("{a}"), b = left.starts_with("{b}"), n = left.starts_with("{n}");
        add(a ? call.text(1) : b ? call.text(3) : n ? number : left.substr(0, 1));
        left.remove_prefix(a || b || n ? 3 : 1);
    }
    if (!whole) {
        call.stop("valor.texto: texto maior que 1024 bytes.");
        return;
    }
    call.out(0, std::string_view(buffer.data(), size));
}

void dica(NodeCall& call) {
    if (!call.systems.screen) {
        call.stop("tela.dica: esta cena não tem tela. Remova o nó ou abra uma cena com tela.");
        return;
    }
    call.systems.screen->hint(call.text(0), call.owner());
    call.go();
}

constexpr std::array<NodeEntry, 16> kEntries{{
    {"evento.emitir", emitir},
    {"mira.alvo", miraAlvo},
    {"mira.superficie", miraSuperficie},
    {"jogador.quem", quem},
    {"alvo.igual", igual},
    {"alvo.do_grupo", doGrupo},
    {"alvo.nome", nome},
    {"alvo.descricao", descricao},
    {"alvo.distancia", distancia},
    {"alvo.ve", ve},
    {"alvo.mostrar", mostrar},
    {"alvo.pulsar", pulsar},
    {"alvo.mover", mover},
    {"alvo.dono", dono},
    {"valor.texto", montar},
    {"tela.dica", dica},
}};

}  // namespace

std::span<const NodeEntry> coreNodes() {
    return kEntries;
}

}  // namespace venn
