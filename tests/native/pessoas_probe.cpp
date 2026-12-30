// Banco de prova do domínio pessoas: o corpo dos NPCs, quem o jogador carrega, os sentidos e a saúde do jogador, na sala
// de targets_probe.cpp e sem GPU. O desenho dos corpos fica para o jogo. Compilado e conferido por test_pessoas.py.
#define VENN_BENCH_ONLY
#include "targets_probe.cpp"
#include "../../src/gameplay/case_actions.hpp"
#include "../../src/blueprint/domains/all.hpp"
#include "../../src/blueprint/domains/pessoas.hpp"
#include "../../src/platform/gamepad.hpp"
#include "../../src/blueprint/nodes/pessoas.hpp"
#include "../../src/gameplay/player_actions.hpp"

namespace venn {
bool Audio::ui(std::string_view, float) { return true; }
const char* padHint(const char* keyboard, const char*) { return keyboard; }

struct PeopleBench : Bench {
    explicit PeopleBench(const Json& plan) : Bench(plan) {
        scene.actions = &keys;
        system = openPeople(stage());
        scene.domains.push_back(system.get());
        targets.add([this](std::vector<Being>& out) { scene.people->beings(out); });
    }
    Json person(const std::string& id) {
        const auto state = scene.people->state(the(id));
        Json out{{"estado",nameOf(state->condition)},{"causa",nameOf(state->harm)},{"anda",state->walks},{"soterrada",state->buried},
                 {"no_ombro",targets.saved(scene.people->carried()) == id},{"lugar",list(*targets.at(the(id)))}};
        if (const auto* machine = player->blueprintMachine())
            for (const auto& npc : machine->npcs())
                if (npc.id == id) out.update({{"pose",npc.pose},{"humor",npc.mood},{"andando",npc.walking},{"pes",list(npc.feet)},{"giro",npc.yaw}});
        return out;
    }
    Json play(const std::string& verb, const Json& with) {
        if (verb == "apertar") { // A tecla fica segurada até `soltar`.
            targets.frame(view);
            const ActionId action = *keys.find(with.get<std::string>());
            keys.press(findAction(with.get<std::string>())->key);
            return player->request(action,true) || player->request(action,false);
        }
        if (verb == "soltar") return keys.clear(), frames(1), Json();
        if (verb == "ficar") { // Em pé em `with[0]`, com o olhar em `with[1]`.
            if (const auto cause = targets.move(targets.player(),the(with[0])); !cause.empty()) throw std::runtime_error(std::string(cause));
            frames(1);
            look(with[1]);
            return frames(1), Json();
        }
        if (verb == "relogio") return place.seconds += with.get<double>(), frames(2), Json();
        if (verb == "avisar") { // Um evento com nome, como o de outra regra: [nome, alvo, valor].
            Signal signal{eventNamed("evento.recebido"),{},with[0].get_ref<const std::string&>(),the(with[1])};
            signal.out[0].target = the(with[1]);
            signal.out[1].number = with.size() > 2 ? with[2].get<double>() : 0;
            scene.signals.push(signal);
            return frames(2), Json();
        }
        if (verb == "pessoa") return person(with);
        if (verb == "mudar") {
            scene.people->change(the(with[0]),*conditionNamed(with[1].get<std::string>()),*harmNamed(with[2].get<std::string>()));
            return frames(1), Json();
        }
        if (verb == "soterrar") return scene.people->bury(the(with[0]),with[1]), frames(1), Json();
        if (verb == "pegar") return scene.people->carry(the(with));
        if (verb == "acomodar") return scene.people->settle(the(with));
        if (verb == "ferir") {
            scene.people->wound({.loss = with[0],.severity = with[1],.bleeding = with[2]});
            return frames(1), Json();
        }
        if (verb == "saude") {
            const auto now = scene.health->state();
            return {{"vida",now.life},{"folego",now.breath},{"sangramento",now.bleeding},{"feridas",now.wounds},
                    {"preso",scene.people->pinned()}};
        }
        if (verb == "ruido") return scene.people->hear(the(with[0]),spot(with[1]),with[2]), frames(2), Json();
        if (verb == "painel") return system->panel("saude",with), system->shows("saude");
        if (verb == "tecla") return system->key(with);
        if (verb == "andar") { // Correndo, com o que o corpo deixa; devolve quantos metros andou.
            const glm::vec3 from = player->feet();
            for (int i = 0; i < with.get<int>(); ++i) {
                Movement wish{.direction = {0,1},.sprint = true};
                scene.people->restrain(wish);
                frames(1,wish);
            }
            return glm::distance(from,player->feet());
        }
        if (verb == "propriedade") return player->blueprintMachine()->property(with[0].get<std::string>(),with[1].get<std::string>());
        return Bench::play(verb,with);
    }

    PlayerActions keys;
    std::unique_ptr<Domain> system;
};
} // namespace venn

int main() try {
    const Json plan = Json::parse(std::cin);
    Json out = Json::array();
    PeopleBench bench(plan);
    for (const auto& step : plan.at("passos")) out.push_back(bench.play(step.begin().key(),step.begin().value()));
    std::cout << out << '\n';
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
