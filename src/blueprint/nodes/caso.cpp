#include "caso.hpp"

#include "../domain.hpp"
#include "../../ui/notebook.hpp"
#include "itens.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>

namespace venn {
namespace {
constexpr double kDay = 86400;

double secondOfDay(const Clock& clock) {
    return std::fmod(clock.start() + clock.now(), kDay);
}

Clock* clockOf(NodeCall& call, std::string_view node) {
    if (!call.systems.clock)
        call.stop(std::format("{}: esta cena não tem relógio. Remova o nó ou abra uma cena com relógio.", node));
    return call.systems.clock;
}

Story* storyOf(NodeCall& call, std::string_view node) {
    if (!call.systems.story)
        call.stop(std::format("{}: esta cena não tem caderno nem telas. Remova o nó ou abra uma cena com jogador.", node));
    return call.systems.story;
}

void agora(NodeCall& call) {
    const Clock* clock = clockOf(call, "relogio.agora");
    if (!clock) return;
    call.out(0, secondOfDay(*clock));
    call.out(1, std::floor((clock->start() + clock->now()) / kDay) + 1);
    call.out(2, call.systems.story ? call.systems.story->times() : 1.);
    call.out(3, call.systems.story && call.systems.story->hurrying());
}

// Em milésimos: a soma do relógio pode ficar um fio abaixo da hora cheia que `relogio.chegou` acabou de anunciar.
double whole(double seconds) {
    return std::round(seconds * 1000);
}

void entre(NodeCall& call) {
    const Clock* clock = clockOf(call, "relogio.entre");
    if (!clock) return;
    const double now = std::fmod(whole(clock->start() + clock->now()), whole(kDay)), from = whole(call.number(0)), to = whole(call.number(1));
    call.out(0, from <= to ? now >= from && now < to : now >= from || now < to);
}

void correr(NodeCall& call) {
    Story* story = storyOf(call, "relogio.correr");
    if (!story) return;
    const double times = call.number(0);
    const auto until = call.given(1) ? std::optional(call.number(1)) : std::nullopt;
    if (times != 1 || until) return story->hurry(times, until, call.park());
    story->hurry(1, {}, {});
    call.go(1);
}

void ajustar(NodeCall& call) {
    Story* story = storyOf(call, "relogio.ajustar");
    if (!story) return;
    story->steer(call.number(0), call.given(1) ? std::optional(call.number(1)) : std::nullopt);
    call.go();
}

void pular(NodeCall& call) {
    Story* story = storyOf(call, "relogio.pular");
    if (!story) return;
    story->skip(call.number(0));
    call.go();
}

void clima(NodeCall& call) {
    Story* story = storyOf(call, "clima.mudar");
    if (!story) return;
    story->sky(call.text(0));
    call.go();
}

void programaClima(NodeCall& call) {
    Session* session = call.systems.session;
    if (!session) return call.stop("clima.programar: esta cena não tem uma partida com relógio.");
    const Clock* clock = clockOf(call, "clima.programar");
    if (!clock) return;

    const int from = int(std::clamp(std::lround(call.number(0)), 0L, 86399L));
    const int to = int(std::clamp(std::lround(call.number(1)), 0L, 86399L));
    constexpr std::array<std::string_view, 4> names{"seco", "chuva", "tempestade", "natural"};
    const auto insideName = call.text(2);
    const auto outsideName = call.text(3);
    const auto insideIt = std::ranges::find(names, insideName);
    if (insideIt == names.end())
        return call.stop(std::format("clima.programar: clima inválido \"{}\".", insideName));
    const auto outsideIt = std::ranges::find(names, outsideName);
    if (outsideIt == names.end())
        return call.stop(std::format("clima.programar: clima inválido \"{}\".", outsideName));
    const int inside = int(insideIt - names.begin());
    const int outside = int(outsideIt - names.begin());

    if (!session->dailySky(from, to, inside, outside)) {
        double now = secondOfDay(*clock);
        if (now < 0) now += kDay;
        const bool isInside = from <= to ? now >= from && now < to : now >= from || now < to;
        const int preset = isInside ? inside : outside;
        if (preset < 3) session->sky(preset);
    }
    call.go();
}

void registrar(NodeCall& call) {
    Story* story = storyOf(call, "caderno.registrar");
    if (!story) return;
    if (call.text(2).empty()) return call.stop("caderno.registrar: o registro precisa de texto. Preencha o texto.");
    const auto id = call.text(1).empty() ? std::format("{}: {}", call.owner(), call.text(2)) : std::string(call.text(1));
    call.go(story->record(call.text(0), id, call.text(2)) ? 0 : 1);
}

void tem(NodeCall& call) {
    if (const Story* story = storyOf(call, "caderno.tem")) call.out(0, story->recorded(call.text(0)));
}

void quantos(NodeCall& call) {
    if (const Story* story = storyOf(call, "caderno.quantos")) call.out(0, double(story->records(call.text(0))));
}

void guardarFoto(NodeCall& call) {
    Story* story = storyOf(call, "caderno.foto");
    if (!story) return;
    const Items::Photo* photo = call.systems.items ? call.systems.items->photo() : nullptr;
    if (!photo) return call.stop("caderno.foto: nenhuma foto foi tirada. Ligue o nó depois de Foto tirada.");
    story->album({photo->caption, photo->width, photo->height, photo->rgba});
    call.go();
}

void abrir(NodeCall& call) {
    Story* story = storyOf(call, "conversa.abrir");
    if (!story) return;
    if (auto cause = story->talk(call.target(0), call.flag(1), call.flag(2)); !cause.empty()) return call.stop("conversa.abrir: " + cause);
    call.go();
}

void liberar(NodeCall& call) {
    Story* story = storyOf(call, "conversa.liberar");
    if (!story) return;
    if (auto cause = story->release(call.target(0), call.text(1), call.flag(2), call.flag(3)); !cause.empty())
        return call.stop("conversa.liberar: " + cause);
    call.go();
}

void falando(NodeCall& call) {
    if (const Story* story = storyOf(call, "npc.falando")) call.out(0, story->speaking(call.target(0)));
}

void painel(NodeCall& call) {
    const auto name = call.text(0);
    const bool open = call.flag(1);
    if (std::ranges::any_of(call.systems.domains, [&](Domain* one) { return one->panel(name, open); })) return call.go();
    call.stop(std::format("tela.painel: esta cena não tem o painel \"{}\". Remova o nó ou escolha outro painel.", name));
}

void aberto(NodeCall& call) {
    const auto name = call.text(0);
    const bool any = !call.given(0);
    call.out(0, std::ranges::any_of(call.systems.domains, [&](const Domain* one) {
        return any ? one->cover() >= Cover::Finder : one->shows(name);
    }));
}

void escolher(NodeCall& call) {
    Story* story = storyOf(call, "tela.escolher");
    if (!story) return;
    const std::array<std::string_view, 3> options{call.text(1), call.text(2), call.text(3)};
    story->ask(call.text(0), std::span(options).first(options[2].empty() ? 2 : 3), call.park());
}

void objetivo(NodeCall& call) {
    Story* story = storyOf(call, "tela.objetivo");
    if (!story) return;
    story->objective(call.text(0), call.text(1));
    call.go();
}

void licao(NodeCall& call) {
    Story* story = storyOf(call, "tela.licao");
    if (!story) return;
    story->lesson(call.text(0), call.text(1), call.text(2));
    call.go();
}

void aprendida(NodeCall& call) {
    Story* story = storyOf(call, "tela.licao_aprendida");
    if (!story) return;
    story->learned(call.text(0));
    call.go();
}

void tecla(NodeCall& call) {
    if (!call.systems.actions) return call.stop("acao.tecla: esta cena não tem teclas. Remova o nó ou abra uma cena com jogador.");
    call.out(0, call.systems.actions->key(call.text(0)));
}

void linha(NodeCall& call) {
    Story* story = storyOf(call, "relatorio.linha");
    if (!story) return;
    story->report(call.text(0), call.text(1));
    call.go();
}

void dificuldade(NodeCall& call) {
    if (const Story* story = storyOf(call, "partida.dificuldade")) call.out(0, double(story->difficulty()));
}

void mudarDificuldade(NodeCall& call) {
    Story* story = storyOf(call, "partida.mudar_dificuldade");
    if (!story) return;
    story->difficulty(int(std::lround(call.number(0))));
    call.go();
}

void dado(NodeCall& call) {
    if (storyOf(call, "partida.dado")) call.out(0, call.systems.session->fact(call.text(0)));
}

void encerrar(NodeCall& call) {
    Story* story = storyOf(call, "partida.encerrar");
    if (!story) return;
    story->finish(call.text(0), call.text(1));
    call.go();
}

void resultado(NodeCall& call) {
    const Story* story = storyOf(call, "partida.resultado");
    if (!story) return;
    call.out(0, !story->result().empty());
    call.out(1, story->result());
}

void receber(NodeCall& call) {
    Story* story = storyOf(call, "partida.receber");
    if (!story) return;
    if (call.text(0).empty()) return call.stop("partida.receber: o recibo precisa de um nome. Preencha o recibo.");
    switch (story->receive(call.text(0), call.number(1))) {
    case Story::Receipt::Paid: return call.go(0);
    case Story::Receipt::Repeated: return call.go(1);
    case Story::Receipt::Refused: return call.go(2);
    }
}

void salvar(NodeCall& call) {
    Story* story = storyOf(call, "partida.salvar");
    if (!story) return;
    if (!story->resuming()) return story->store(call.park(), true);
    call.out(0, true);
    call.go();
}

void carregar(NodeCall& call) {
    Story* story = storyOf(call, "partida.carregar");
    // Gravado no mesmo quadro em que alguém carregava, o pedido se repetiria a cada volta.
    if (story && !story->resuming()) story->store(call.park(), false);
}

constexpr std::array kEntries = std::to_array<NodeEntry>({
    {"relogio.agora", agora},
    {"relogio.entre", entre},
    {"relogio.correr", correr},
    {"relogio.ajustar", ajustar},
    {"relogio.pular", pular},
    {"clima.mudar", clima},
    {"clima.programar", programaClima},
    {"caderno.registrar", registrar},
    {"caderno.tem", tem},
    {"caderno.quantos", quantos},
    {"caderno.foto", guardarFoto},
    {"conversa.abrir", abrir},
    {"conversa.liberar", liberar},
    {"npc.falando", falando},
    {"tela.painel", painel},
    {"tela.painel_aberto", aberto},
    {"tela.escolher", escolher},
    {"tela.objetivo", objetivo},
    {"tela.licao", licao},
    {"tela.licao_aprendida", aprendida},
    {"acao.tecla", tecla},
    {"relatorio.linha", linha},
    {"partida.dificuldade", dificuldade},
    {"partida.mudar_dificuldade", mudarDificuldade},
    {"partida.dado", dado},
    {"partida.encerrar", encerrar},
    {"partida.resultado", resultado},
    {"partida.receber", receber},
    {"partida.salvar", salvar},
    {"partida.carregar", carregar},
});

}  // namespace

std::span<const NodeEntry> storyNodes() {
    return kEntries;
}

}  // namespace venn
