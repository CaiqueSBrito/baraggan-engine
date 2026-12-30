#include "pessoas.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>

namespace venn {
namespace {

constexpr std::string_view conditions[] = {"saudavel", "ferida", "critica", "estavel", "morta"};
constexpr std::string_view harms[] = {"", "golpe", "tiro", "queda", "desabamento", "criatura"};
constexpr std::string_view regions[] = {"braco_esquerdo", "braco_direito", "perna_esquerda", "perna_direita", "costelas"};

template<class T, std::size_t N> std::optional<T> named(const std::string_view (&table)[N], std::string_view name) {
    const auto found = std::ranges::find(table, name);
    return found == std::end(table) ? std::nullopt : std::optional(T(found - table));
}

// O sistema, ou nulo com o grafo parado.
People* people(NodeCall& call, std::string_view node) {
    if (!call.systems.people)
        call.stop(std::string(node) + ": esta cena não tem pessoas sob blueprints. Remova o nó ou abra o lugar fora de uma ocorrência.");
    return call.systems.people;
}

// O estado da pessoa no primeiro pino, ou nulo com o grafo parado.
std::optional<People::State> person(NodeCall& call, const People& all, std::string_view node) {
    const auto state = all.state(call.target(0));
    if (!state) call.stop(std::string(node) + ": o alvo não é um NPC. Ligue a pessoa ou use o grupo npc.");
    return state;
}

void mudar(NodeCall& call) {
    People* all = people(call, "pessoa.mudar");
    if (!all || !person(call, *all, "pessoa.mudar")) return;
    // O catálogo já conferiu os dois textos.
    all->change(call.target(0), *conditionNamed(call.text(1)), call.given(2) ? *harmNamed(call.text(2)) : Harm::None);
    call.go();
}

void estado(NodeCall& call) {
    People* all = people(call, "pessoa.estado");
    if (!all) return;
    const auto state = person(call, *all, "pessoa.estado");
    if (!state) return;
    call.out(0, nameOf(state->condition));
    call.out(1, state->condition != Condition::Dead);
    call.out(2, state->walks);
    call.out(3, state->buried);
    call.out(4, state->dressed);
}

void soterrar(NodeCall& call) {
    People* all = people(call, "pessoa.soterrar");
    if (!all || !person(call, *all, "pessoa.soterrar")) return;
    all->bury(call.target(0), call.flag(1));
    call.go();
}

void curativo(NodeCall& call) {
    People* all = people(call, "pessoa.curativo");
    if (!all || !person(call, *all, "pessoa.curativo")) return;
    all->bandage(call.target(0), call.flag(1));
    call.go();
}

void socorrer(NodeCall& call) {
    People* all = people(call, "pessoa.socorrer");
    if (!all || !person(call, *all, "pessoa.socorrer")) return;
    const auto key = call.systems.actions ? call.systems.actions->find(call.text(1)) : std::nullopt;
    if (!key) return call.stop("pessoa.socorrer: ação desconhecida: " + std::string(call.text(1)) + ".");
    all->tend(call.target(0), *key, float(call.number(2)), float(call.number(3, 2.2)), call.park());
}

void carregar(NodeCall& call) {
    People* all = people(call, "pessoa.carregar");
    if (all && person(call, *all, "pessoa.carregar")) call.go(all->carry(call.target(0)) ? 0 : 1);
}

void acomodar(NodeCall& call) {
    if (People* all = people(call, "pessoa.acomodar")) call.go(all->settle(call.target(0)) ? 0 : 1);
}

void carregada(NodeCall& call) {
    People* all = people(call, "pessoa.carregada");
    if (!all) return;
    const Target who = all->carried();
    call.out(0, bool(who));
    call.out(1, who);
}

void ferir(NodeCall& call) {
    People* all = people(call, "jogador.ferir");
    if (!all) return;
    People::Wound wound{.loss = float(call.number(0)), .severity = int(std::lround(call.number(1))),
                        .bleeding = int(std::lround(call.number(2)))};
    if (call.given(4)) wound.region = *named<int>(regions, call.text(4));
    else if (call.given(3) && call.target(3).kind != Target::Kind::Player) {
        if (!call.systems.targets) return call.stop("jogador.ferir: esta cena não tem alvos.");
        wound.point = call.systems.targets->at(call.target(3));
    }
    all->wound(wound);
    call.go();
}

void saude(NodeCall& call) {
    if (!call.systems.health) return call.stop("jogador.saude: esta cena não tem saúde. Remova o nó ou abra uma cena com pessoas.");
    const auto now = call.systems.health->state();
    call.out(0, double(now.life));
    call.out(1, double(now.breath));
    call.out(2, double(now.bleeding));
    call.out(3, double(now.wounds));
    call.out(4, now.tending);
}

void soterrarJogador(NodeCall& call) {
    People* all = people(call, "jogador.soterrar");
    if (!all) return;
    all->trap(call.flag(0), call.text(1), float(call.number(2)));
    call.go();
}

void curar(NodeCall& call) {
    People* all = people(call, "jogador.curar");
    if (!all) return;
    all->heal(float(call.number(0)), float(call.number(1)), call.flag(2));
    call.go();
}

void prender(NodeCall& call) {
    People* all = people(call, "jogador.prender");
    if (!all) return;
    all->pin(call.flag(0));
    call.go();
}

constexpr std::array<NodeEntry, 13> kEntries{{
    {"pessoa.mudar", mudar},
    {"pessoa.estado", estado},
    {"pessoa.soterrar", soterrar},
    {"pessoa.curativo", curativo},
    {"pessoa.socorrer", socorrer},
    {"pessoa.carregar", carregar},
    {"pessoa.acomodar", acomodar},
    {"pessoa.carregada", carregada},
    {"jogador.ferir", ferir},
    {"jogador.saude", saude},
    {"jogador.curar", curar},
    {"jogador.prender", prender}, {"jogador.soterrar", soterrarJogador},
}};

} // namespace

std::optional<Condition> conditionNamed(std::string_view name) { return named<Condition>(conditions, name); }
std::optional<Harm> harmNamed(std::string_view name) { return named<Harm>(harms, name); }
std::string_view nameOf(Condition condition) { return conditions[std::size_t(condition)]; }
std::string_view nameOf(Harm harm) { return harms[std::size_t(harm)]; }
std::string_view regionId(int region) { return regions[region]; }

std::span<const NodeEntry> peopleNodes() { return kEntries; }

} // namespace venn
