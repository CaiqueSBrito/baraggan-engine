// Banco de prova da máquina de blueprints: roda uma casa sintética num mundo falso, salva, serializa, lê, restaura numa
// máquina nova e, se pedido, continua nela.
// Compilado e conferido por test_blueprint.py.
#include "../../src/blueprint/blueprint.hpp"
#include "../../src/gameplay/mark.hpp"
#include "../../src/blueprint/nodes/energia.hpp"
#include "../../src/blueprint/nodes/tela.hpp"
#include "../../src/blueprint/systems.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <glm/geometric.hpp>
#include <new>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

// Conta toda alocação, também a que a biblioteca padrão faz por dentro.
static std::size_t allocations = 0;
void* operator new(std::size_t size) {
    ++allocations;
    if (void* memory = std::malloc(size ? size : 1)) return memory;
    throw std::bad_alloc();
}
[[gnu::noinline]] void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, std::size_t) noexcept { operator delete(memory); }

// compile_probe() liga com --wrap=_Znwm.
extern "C" void* __real__Znwm(size_t size);
extern "C" void* __wrap__Znwm(size_t size) { return __real__Znwm(size); }

namespace {
using namespace venn;
using Json = nlohmann::json;

// Energia da sonda: um valor que o quadro liga e corta.
struct Grid final : Power {
    explicit Grid(bool on) : value(on) {}
    bool on() const override { return value; }
    void set(bool next) override { value = next; }
    bool value;
};

// Tela da sonda: guarda cada aviso como [texto, segundos].
struct Board final : Screen {
    void notice(std::string_view text, float seconds) override {
        shown.push_back(Json::array({std::string(text), seconds}));
    }
    void hint(std::string_view text, std::string_view) override { tip = text; }
    Json shown = Json::array();
    std::string tip;
};

// Coisas da sonda: cada uma com ID, lugar e grupos. O jogador é a primeira, de ID "jogador".
struct Things final : Targets, Actions, Clock {
    struct Thing {
        std::string id;
        Target target;
        glm::vec3 at{};
        std::vector<std::string> groups;
        std::string stuck; // Por que não some nem anda; vazio: some e anda.
        bool gone = false;
    };
    explicit Things(const Json& world) {
        add("jogador", Json::object());
        list.front().target.kind = Target::Kind::Player;
        for (const auto& [id, thing] : world.at("alvos").items()) add(id, thing);
        for (const auto& id : world.value("acoes", Json::array())) actions.push_back(id);
        clocked = world.contains("relogio");
        rate = world.value("relogio", 1.);
        origin = world.value("inicio", 0.);
    }
    void add(const std::string& id, const Json& thing) {
        Thing next{id, {Target::Kind::Object, std::uint32_t(list.size()), 1, {}, {}}, {}, {}};
        const auto kind = thing.value("tipo", std::string("objeto"));
        if (kind == "npc") next.target.kind = Target::Kind::Npc;
        else if (kind == "luz") next.target.kind = Target::Kind::Light;
        else if (kind == "regra") next.target.kind = Target::Kind::Rule;
        place(next, thing);
        next.stuck = thing.value("preso", std::string());
        for (const auto& group : thing.value("grupos", Json::array())) next.groups.push_back(group);
        list.push_back(std::move(next));
    }
    static void place(Thing& thing, const Json& from) {
        if (const auto at = from.find("lugar"); at != from.end()) thing.at = {at->at(0), at->at(1), at->at(2)};
    }
    const Thing* of(const Target& target) const {
        if (target.index >= list.size() || !same(list[target.index].target, target) || list[target.index].gone) return nullptr;
        return &list[target.index];
    }
    Thing& called(std::string_view id) { return *std::ranges::find(list, id, &Thing::id); }

    std::optional<Target> named(std::string_view id) const override {
        const auto found = std::ranges::find(list, id, &Thing::id);
        return found == list.end() || found->gone ? std::nullopt : std::optional(found->target);
    }
    std::string saved(const Target& target) const override { return of(target) ? of(target)->id : std::string(); }
    std::optional<glm::vec3> at(const Target& target) const override {
        if (target.kind == Target::Kind::Point) return target.point;
        const Thing* thing = of(target);
        return thing && target.kind != Target::Kind::Rule ? std::optional(thing->at) : std::nullopt;
    }
    std::string_view name(const Target& target) const override { return of(target) ? of(target)->id : std::string_view(); }
    About about(const Target& target) const override { return {name(target), name(target), {}}; }
    bool in(const Target& target, std::string_view group) const override {
        const Thing* thing = of(target);
        return thing && std::ranges::find(thing->groups, group) != thing->groups.end();
    }
    void each(std::string_view group, const std::function<void(const Target&)>& visit) const override {
        for (const auto& thing : list) if (in(thing.target, group)) visit(thing.target);
    }
    bool sees(const Target& a, const Target& b, float reach, float) const override { return glm::length(*at(a) - *at(b)) <= reach; }
    bool reaches(const Target&, const Target&) const override { return true; }
    Target player() const override { return list.front().target; }
    const Aim& aim() const override { return aimed; }
    std::string_view show(const Target& target, bool visible) override {
        Thing& thing = list[target.index];
        if (thing.stuck.empty()) thing.gone = !visible;
        return thing.stuck;
    }
    std::string_view pulse(const Target& target, float, float) override { return list[target.index].stuck; }
    std::string_view move(const Target& target, const Target& to) override {
        Thing& thing = list[target.index];
        if (!thing.stuck.empty()) return thing.stuck;
        thing.at = *at(to);
        if (target.kind == Target::Kind::Npc) machine->put(thing.id, thing.at); // De dentro do nó, como fará a cena.
        return {};
    }
    std::optional<ActionId> find(std::string_view id) const override {
        const auto found = std::ranges::find(actions, id);
        return found == actions.end() ? std::nullopt : std::optional(ActionId(found - actions.begin()));
    }
    bool held(ActionId action) const override { return holding == int(action); }
    double now() const override { return seconds; }
    double start() const override { return origin; }
    double step() const override { return 0; } // Nenhum sistema desta sonda conta o quadro.

    std::vector<Thing> list;
    std::vector<std::string> actions;
    Aim aimed;
    int holding = -1;
    double seconds = 0, rate = 1, origin = 0;
    bool clocked = false;
    Machine* machine = nullptr; // A que roda agora.
};

// Sem jogo por trás: luz e ligação não fazem nada. Cada sistema só existe quando "mundo" o pede.
struct Quiet : Host {
    explicit Quiet(const Json& world) {
        if (world.contains("energia")) grid.emplace(world.at("energia").get<bool>());
        if (world.value("tela", false)) board.emplace();
        if (world.contains("alvos")) things.emplace(world);
        scene.power = grid ? &*grid : nullptr;
        scene.screen = board ? &*board : nullptr;
        if (!things) return;
        scene.targets = &*things;
        scene.actions = &*things;
        if (things->clocked) scene.clock = &*things;
    }
    void light(std::uint32_t light, LightAction action) override { lights.push_back({light, int(action)}); }
    void connect(std::uint32_t) override {}
    std::optional<glm::vec3> player() override { return things ? std::optional(things->list.front().at) : std::nullopt; }
    Systems* systems() override { return &scene; }
    std::optional<Grid> grid;
    std::optional<Board> board;
    std::optional<Things> things;
    Json lights = Json::array();
    Systems scene;
};

// Marcas de cada NPC, na ordem da máquina.
Json marksOf(const Machine& machine) {
    Json out = Json::array();
    for (const auto& npc : machine.npcs()) out.push_back(jsonOf(npc.marks));
    return out;
}

Json movementsOf(const Machine& machine) {
    Json out = Json::object();
    for (const auto& npc : machine.npcs()) out[npc.id] = npc.movement;
    return out;
}

constexpr double dt = 1. / 60;
} // namespace

// Bilhetes do nó demorado de blueprint_probe_park.cpp, na ordem em que esperaram.
std::vector<venn::Ticket> parked;

namespace {

// Roda os passos até o primeiro erro; `asked` guarda a resposta de cada "pedir" e "responder".
std::optional<std::string> play(Machine& machine, Quiet& host, const Json& steps, Json& asked) {
    std::optional<std::string> error;
    if (host.things) host.things->machine = &machine;
    const auto frame = [&] {
        if (host.things) host.things->seconds += dt * host.things->rate;
        if (!error) error = machine.advance(dt, host);
    };
    for (const auto& step : steps) {
        if (step.contains("acionar")) {
            // O jogador aciona o objeto, como no quadro.
            if (!error) error = machine.trigger(machine.find(step.at("acionar").get<std::string>()), host);
        } else if (step.contains("emitir")) {
            // Um fato vindo de um sistema, `vezes` no mesmo quadro.
            Signal signal{eventNamed("evento.recebido"), {}, {}, {}};
            const auto name = step.at("emitir").get<std::string>();
            signal.filter = name;
            if (step.contains("alvo")) signal.out[0].target = signal.about = host.things->called(step.at("alvo").get<std::string>()).target;
            for (int i = 0; i < step.value("vezes", 1); ++i) {
                signal.out[1].number = i + 1;
                host.scene.signals.push(signal);
            }
        } else if (step.contains("mirar")) {
            // Põe um alvo na mira, a `metros`; nulo tira.
            Aim& aim = host.things->aimed;
            aim = {};
            if (step.at("mirar").is_string()) {
                aim.target = host.things->called(step.at("mirar").get<std::string>()).target;
                aim.metres = step.value("metros", 1.f);
            }
        } else if (step.contains("pedir")) {
            const auto action = *host.things->find(step.at("pedir").get<std::string>());
            asked.push_back(machine.request(action, host.things->aimed, host, step.value("antes", false)));
        } else if (step.contains("responder")) {
            // O sistema responde ao bilhete `responder` pela saída `saida`, com o número `valor` se dado.
            Value value;
            value.number = step.value("valor", 0.);
            asked.push_back(machine.resume(parked.at(step.at("responder").get<std::size_t>()), step.value("saida", 0), host,
                                           std::span(&value, step.contains("valor") ? 1 : 0)));
        } else if (step.contains("segurar")) {
            const auto& action = step.at("segurar");
            host.things->holding = action.is_string() ? int(*host.things->find(action.get<std::string>())) : -1;
        } else if (step.contains("mudar")) {
            // Muda de lugar ou tira da cena.
            auto& thing = host.things->called(step.at("mudar").get<std::string>());
            Things::place(thing, step);
            thing.gone = step.value("some", false);
        } else if (step.contains("relogio")) {
            // Muda o ritmo, pula segundos ou acerta o começo do relógio; nulo o tira da cena.
            const auto& change = step.at("relogio");
            if (change.is_null()) {
                host.scene.clock = nullptr;
                continue;
            }
            host.things->rate = change.value("ritmo", host.things->rate);
            host.things->seconds += change.value("pula", 0.);
            host.things->origin = change.value("inicio", host.things->origin);
        } else {
            for (int i = 0; i < step.at("quadros").get<int>() && !error; ++i) frame();
        }
    }
    return error;
}

// Tempo e alocações por quadro com tudo parado, depois de um aquecimento.
Json costOf(Machine& machine, Quiet& host, int frames) {
    std::vector<double> times;
    times.reserve(std::size_t(frames));
    for (int i = 0; i < 60; ++i) machine.advance(dt, host);
    const std::size_t before = allocations;
    for (int i = 0; i < frames; ++i) {
        host.things->seconds += dt;
        const auto start = std::chrono::steady_clock::now();
        machine.advance(dt, host);
        times.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    }
    const std::size_t made = allocations - before;
    std::ranges::sort(times);
    return {{"mediana", times[times.size() / 2]}, {"p99", times[times.size() * 99 / 100]}, {"alocacoes", made}};
}
} // namespace

int main() try {
    // Entrada: {"dados": casa no formato do editor, "passos": ver play(), "luzes": [ids] opcional,
    // "citadas": regras desligadas que a partida usa,
    // "mundo": {"energia": bool, "tela": bool, "alvos": {id: {tipo, lugar, grupos, preso: causa}}, "acoes": [ids],
    // "relogio": ritmo, "inicio": segundos desde a meia-noite}, tudo opcional,
    // "restaurar": save opcional, "dados_depois" e "passos_depois": a máquina restaurada, se for outra, e o que roda nela,
    // "custo": quadros a medir}.
    // Saída: antes, depois, salvo, erro; energia (bool ou null), avisos ([texto, segundos]), dica, pedidos, luzes,
    // parada ({grafo, no, objeto} ou null) e, da máquina restaurada, erro_depois; os avisos continuam na mesma lista.
    const Json in = Json::parse(std::cin);
    const auto lights = in.value("luzes", std::vector<std::string>{});
    const auto cited = in.value("citadas", std::vector<std::string>{});
    Machine machine(in.at("dados"), lights, cited);
    const Json before = marksOf(machine);
    Quiet host(in.value("mundo", Json::object()));
    Json asked = Json::array();
    const auto error = play(machine, host, in.at("passos"), asked);
    const auto halt = machine.lastHalt();
    Json saved = Json::object();
    machine.save(saved, host.scene.targets, {});
    // Passa pelo texto, como no arquivo: o que volta é o que foi escrito.
    const Json written = Json::parse(saved.dump());
    Json out = {{"antes", before}, {"depois", marksOf(machine)}, {"salvo", written},
                {"movimentos", movementsOf(machine)},
                {"erro", error ? Json(*error) : Json(nullptr)},
                {"energia", host.grid ? Json(host.grid->on()) : Json(nullptr)},
                {"parada", error ? Json{{"grafo", halt.graph}, {"no", halt.node}, {"objeto", halt.object}} : Json(nullptr)}};
    if (in.contains("custo")) out["custo"] = costOf(machine, host, in.at("custo"));
    Machine next(in.value("dados_depois", in.at("dados")), lights, cited);
    try {
        next.restore(in.value("restaurar", written), {});
        out["recarregadas"] = marksOf(next);
        const auto late = play(next, host, in.value("passos_depois", Json::array()), asked);
        out["movimentos_depois"] = movementsOf(next);
        out["erro_depois"] = late ? Json(*late) : Json(nullptr);
    } catch (const std::exception& e) {
        out["erro_restauracao"] = e.what();
    }
    out["avisos"] = host.board ? host.board->shown : Json::array();
    out["dica"] = host.board ? host.board->tip : "";
    out["pedidos"] = asked;
    out["luzes"] = host.lights;
    std::cout << out.dump() << '\n';
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
