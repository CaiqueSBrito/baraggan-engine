// Banco de prova das marcas de NPC: roda uma casa sintética, salva, serializa, lê e restaura numa máquina nova.
// Compilado e conferido por test_blueprint.py.
#include "blueprint.hpp"
#include "mark.hpp"
#include "nodes/energia.hpp"
#include "nodes/tela.hpp"
#include "systems.hpp"
#include <nlohmann/json.hpp>
#include <cstdint>
#include <exception>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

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
    Json shown = Json::array();
};

// Sem jogo por trás: luz e ligação não fazem nada. Energia e tela só existem quando "mundo" as pede.
struct Quiet : Host {
    void light(std::uint32_t, LightAction) override {}
    void connect(std::uint32_t) override {}
    Systems* systems() override {
        scene.power = grid ? &*grid : nullptr;
        scene.screen = board ? &*board : nullptr;
        return &scene;
    }
    std::optional<Grid> grid;
    std::optional<Board> board;
    Systems scene;
};

// Marcas de cada NPC, na ordem da máquina.
Json marksOf(const Machine& machine) {
    Json out = Json::array();
    for (const auto& npc : machine.npcs()) out.push_back(jsonOf(npc.marks));
    return out;
}
} // namespace

int main() try {
    // Entrada: {"dados": casa no formato do editor, "passos": [{"quadros": n}] ou [{"acionar": objeto}],
    // "mundo": {"energia": bool opcional, "tela": bool opcional}, "restaurar": save opcional}.
    // Saída: antes, depois, salvo, erro; energia (bool ou null), avisos ([texto, segundos]) e parada ({grafo, no, objeto} ou null).
    const Json in = Json::parse(std::cin);
    const std::vector<std::string> lights;
    Machine machine(in.at("dados"), lights);
    const Json before = marksOf(machine);
    Quiet host;
    std::optional<std::string> error;
    constexpr double dt = 1. / 60;
    const Json mundo = in.value("mundo", Json::object());
    if (mundo.contains("energia")) host.grid.emplace(mundo.at("energia").get<bool>());
    if (mundo.value("tela", false)) host.board.emplace();
    for (const auto& step : in.at("passos")) {
        // Passo "acionar": o jogador aciona o objeto, como no quadro.
        if (step.contains("acionar")) {
            if (!error) error = machine.trigger(machine.find(step.at("acionar").get<std::string>()), host);
            continue;
        }
        for (int i = 0; i < step.at("quadros").get<int>() && !error; ++i) error = machine.advance(dt, host);
    }
    Json saved = Json::object();
    machine.save(saved);
    // Passa pelo texto, como no arquivo: o que volta é o que foi escrito.
    const Json written = Json::parse(saved.dump());
    const auto& halt = machine.lastHalt();
    Json out = {{"antes", before}, {"depois", marksOf(machine)}, {"salvo", written},
                {"erro", error ? Json(*error) : Json(nullptr)},
                {"energia", host.grid ? Json(host.grid->on()) : Json(nullptr)},
                {"avisos", host.board ? host.board->shown : Json::array()},
                {"parada", error ? Json{{"grafo", halt.graph}, {"no", halt.node}, {"objeto", halt.object}} : Json(nullptr)}};
    Machine next(in.at("dados"), lights);
    try {
        next.restore(in.value("restaurar", written));
        out["recarregadas"] = marksOf(next);
    } catch (const std::exception& e) {
        out["erro_restauracao"] = e.what();
    }
    std::cout << out.dump() << '\n';
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
