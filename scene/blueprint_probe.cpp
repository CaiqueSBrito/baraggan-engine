// Banco de prova das marcas de NPC: roda uma casa sintética, salva, serializa, lê e restaura numa máquina nova.
// Compilado e conferido por test_blueprint.py.
#include "blueprint.hpp"
#include "mark.hpp"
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

// Sem jogo por trás: luz e ligação não fazem nada.
struct Quiet : Host {
    void light(std::uint32_t, LightAction) override {}
    void connect(std::uint32_t) override {}
};

// Marcas de cada NPC, na ordem da máquina.
Json marksOf(const Machine& machine) {
    Json out = Json::array();
    for (const auto& npc : machine.npcs()) out.push_back(jsonOf(npc.marks));
    return out;
}
} // namespace

int main() try {
    // Entrada: {"dados": casa no formato do editor, "passos": [{"quadros": n}], "restaurar": save opcional}.
    const Json in = Json::parse(std::cin);
    const std::vector<std::string> lights;
    Machine machine(in.at("dados"), lights);
    const Json before = marksOf(machine);
    Quiet host;
    std::optional<std::string> error;
    constexpr double dt = 1. / 60;
    for (const auto& step : in.at("passos")) {
        for (int i = 0; i < step.at("quadros").get<int>() && !error; ++i) error = machine.advance(dt, host);
    }
    Json saved = Json::object();
    machine.save(saved);
    // Passa pelo texto, como no arquivo: o que volta é o que foi escrito.
    const Json written = Json::parse(saved.dump());
    Json out = {{"antes", before}, {"depois", marksOf(machine)}, {"salvo", written},
                {"erro", error ? Json(*error) : Json(nullptr)}};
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
