// Banco de prova do domínio casa: portas, arraste, exame, golpe, escombro e assento, com a demolição e o Jolt de verdade,
// na sala de targets_probe.cpp e sem GPU. Compilado e conferido por test_casa.py.
#define VENN_BENCH_ONLY
#include "targets_probe.cpp"
#include "../../src/audio/acoustics.hpp"
#include "../../src/blueprint/domains/all.hpp"
#include "../../src/render/dust.hpp"
#include "../../src/blueprint/nodes/casa.hpp"
#include "fake_renderer.hpp"
#include "../../src/diagnostics/trace.hpp"

#include <chrono>

namespace venn {
void Audio::effect(int, glm::vec3, float) {}

struct HouseBench : Bench {
    // Ações pelo nome, e a que o jogador segura.
    struct Keys final : Actions {
        std::optional<ActionId> find(std::string_view id) const override {
            const auto at = std::ranges::find(names,id);
            return at == names.end() ? std::nullopt : std::optional(ActionId(at-names.begin()));
        }
        bool held(ActionId action) const override { return holding == int(action); }
        std::string key(std::string_view id) const override { return id == "drag" ? "G" : "E"; }
        std::vector<std::string> names{"lock","seal","drag","cab","clear-rubble","hammer"};
        int holding = -1;
    };

    explicit HouseBench(const Json& plan) : Bench(plan), acoustics(room), package(plan.at("pacote").get<std::string>()) {
        canvas.room = &room;
        canvas.drawn = &drawn;
        scene.actions = &keys;
        open();
    }
    void open() {
        house = openHouse(stage(&renderer,&acoustics,&dust,&package));
        scene.domains.push_back(house.get());
    }
    Json play(const std::string& verb, const Json& with) {
        if (verb == "apertar") { // Como main.cpp: antes da casa, o uso dela no E, e depois dela.
            targets.frame(view);
            const std::string name = with;
            const ActionId action = *keys.find(name);
            keys.holding = int(action);
            if (player->request(action,true)) return "regra";
            if ((name == "cab" || name == "clear-rubble") && player->usable()) return player->interact(), "casa";
            return player->request(action,false) ? "regra" : "nada";
        }
        if (verb == "ficar") { // Em pé em `with[0]`, com o olhar em `with[1]`.
            if (const auto cause = targets.move(targets.player(),the(with[0])); !cause.empty()) throw std::runtime_error(std::string(cause));
            frames(1);
            look(with[1]);
            return frames(1), Json();
        }
        if (verb == "soltar") return keys.holding = -1, Json();
        if (verb == "voltar") return player->interact(), Json();
        if (verb == "andar") return frames(with[1],{.direction = {0,with[0]}}), Json();
        if (verb == "agarrar") return frames(with[1],{.direction = {0,with[0]},.grab = true}), Json();
        if (verb == "porta") {
            const auto door = scene.house->door(the(with));
            return {{"aberta",door.open},{"encostada",door.shut},{"trancada",door.locked},{"vedada",door.sealed}};
        }
        if (verb == "jogador") {
            const auto feet = player->feet();
            return {{"pes",list(feet)},{"olho",list(view.eye)},{"zoom",view.zoom},{"sentado",player->seated()},{"arrasta",player->dragging()},
                    {"nota",player->observation() ? Json(player->observation()) : Json()}};
        }
        if (verb == "casa") { // O que os golpes fizeram.
            const auto* rubble = canvas.rubble;
            const auto poses = rubble ? rubble->snapshot().poses : std::vector<Rubble::Pose>{};
            return {{"escondidos",canvas.hidden},{"pedras",poses.size()},
                    {"paradas",std::ranges::count(poses,false,&Rubble::Pose::active)},{"corpos",room.bodies.size()},{"pisos",room.slabs.size()},
                    {"parede",bool(room.removed[with.get<int>()])},{"primeira",poses.empty() ? Json() : list(poses[0].position)}};
        }
        if (verb == "custo") { // Alocações e microssegundos por quadro do domínio e do jogador parado.
            const auto before = allocations;
            const auto start = std::chrono::steady_clock::now();
            for (int i = 0; i < with.get<int>(); ++i) house->advance(dt);
            const std::chrono::duration<double,std::micro> own = std::chrono::steady_clock::now()-start;
            for (int i = 0; i < with.get<int>(); ++i) player->advance(view,{},dt,audio);
            const auto made = allocations-before;
            return {{"alocacoes",made},{"dominio_us",own.count()/with.get<int>()}};
        }
        if (verb == "fechar_casa") {
            scene.domains.pop_back();
            scene.house = nullptr;
            house.reset();
            return Json();
        }
        if (verb == "abrir_casa") return open(), Json();
        return Bench::play(verb,with);
    }

    Renderer renderer{nullptr,nullptr,false};
    Acoustics acoustics;
    DustEffects dust;
    std::filesystem::path package;
    Keys keys;
    std::unique_ptr<Domain> house;
};
} // namespace venn

int main() try {
    const Json plan = Json::parse(std::cin);
    Json out = Json::array();
    HouseBench bench(plan);
    for (const auto& step : plan.at("passos")) out.push_back(bench.play(step.begin().key(),step.begin().value()));
    std::cout << out << '\n';
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
