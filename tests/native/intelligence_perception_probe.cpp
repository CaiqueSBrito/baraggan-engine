// Prova sem renderizador: as teclas acionam os grafos e a sala entrega som, percepção, marcha e save reais.
#define VENN_BENCH_ONLY
#include "targets_probe.cpp"
#include "../../src/audio/acoustics.hpp"
#include "../../src/blueprint/domains/all.hpp"
#include "../../src/blueprint/nodes/pessoas.hpp"
#include "../../src/gameplay/player_actions.hpp"
#include "../../src/intelligence/intelligence.hpp"
#include "../../src/platform/gamepad.hpp"

namespace venn {
bool Audio::ui(std::string_view, float) { return true; }
bool Audio::has(std::string_view) const { return true; }
bool Audio::play(std::string_view, glm::vec3, float, float) { return true; }
void Audio::effect(int, glm::vec3, float) {}
int Audio::loop(std::string_view, glm::vec3, bool) { return 0; }
bool Audio::setLoop(int, float, float, glm::vec3) { return false; }
void Audio::stopLoop(int) {}
const char* padHint(const char* keyboard, const char*) { return keyboard; }
} // namespace venn

namespace {
using intelligence::Phase;
using intelligence::Reason;
using intelligence::Stimulus;

std::string_view label(Stimulus stimulus) {
    switch (stimulus) {
    case Stimulus::Help: return "Help";
    case Stimulus::Noise: return "Noise";
    case Stimulus::Presence: return "Presence";
    }
    throw std::logic_error("estímulo desconhecido");
}

std::string_view label(Phase phase) {
    switch (phase) {
    case Phase::Idle: return "Idle";
    case Phase::Running: return "Running";
    case Phase::Completed: return "Completed";
    case Phase::Failed: return "Failed";
    case Phase::Interrupted: return "Interrupted";
    }
    throw std::logic_error("fase cognitiva desconhecida");
}

std::string_view label(Reason reason) {
    switch (reason) {
    case Reason::Eligible: return "Eligible";
    case Reason::Physical: return "Physical";
    case Reason::Reserved: return "Reserved";
    case Reason::Explicit: return "Explicit";
    case Reason::MissingBinding: return "MissingBinding";
    case Reason::TargetUnavailable: return "TargetUnavailable";
    case Reason::NavigationUnavailable: return "NavigationUnavailable";
    case Reason::CapabilityUnavailable: return "CapabilityUnavailable";
    case Reason::ConditionUnknown: return "ConditionUnknown";
    case Reason::ConditionFalse: return "ConditionFalse";
    case Reason::StateUnavailable: return "StateUnavailable";
    case Reason::ObservationMissing: return "ObservationMissing";
    case Reason::ObservationExpired: return "ObservationExpired";
    case Reason::PathBlocked: return "PathBlocked";
    case Reason::DestinationUnreachable: return "DestinationUnreachable";
    case Reason::StayFinished: return "StayFinished";
    }
    throw std::logic_error("motivo cognitivo desconhecido");
}

const Room& addBaffle(Room& room, const Json& input) {
    const auto [x0, z0, x1, z1, bottom, top] = input.get<std::array<float, 6>>();
    room.bodies.push_back({{(x0+x1)/2,(z0+z1)/2},{(x1-x0)/2,(z1-z0)/2},{1,0},bottom,top});
    room.removed.resize(room.bodies.size());
    room.reindex();
    return room;
}

struct PerceptionBench : Bench {
    PerceptionBench(const std::filesystem::path& package, const Json& plan)
        : Bench(plan), acoustics(addBaffle(room, plan.at("baffle"))) {
        player->bindCognition(package.parent_path());
        keys.adopt(room.blueprints.get());
        scene.actions = &keys;
        acoustics.update(view);
        sounds = openSounds(stage(nullptr, &acoustics));
        people = openPeople(stage());
        scene.domains.push_back(sounds.get());
        scene.domains.push_back(people.get());
        targets.add([this](std::vector<Being>& out) { scene.people->beings(out); });
        targets.frame(view);
    }

    Json state(const std::string& id) const {
        const auto* machine = player->blueprintMachine();
        if (!machine) throw std::runtime_error("partida sem máquina de blueprints");
        const auto status = machine->intelligenceStatus(id);
        const auto npcs = machine->npcs();
        const auto npc = std::ranges::find(npcs, id, &NpcState::id);
        if (!status || npc == npcs.end()) throw std::runtime_error("NPC sem cognição: " + id);
        Json observed;
        if (const auto* obs = machine->lastObservation(id)) {
            const auto& point = obs->point.value;
            observed = {{"tipo", label(obs->stimulus)},
                        {"sentido", obs->sense == intelligence::Sense::Hearing ? "Hearing" : "Sight"},
                        {"instante", obs->at}, {"confianca", obs->confidence},
                        {"ponto", {point.x, point.y, point.z}}, {"fonte", obs->source}};
        }
        return {{"regra", status->rule}, {"serial", status->serial}, {"perfil", status->profile},
                {"revisao", status->revision}, {"fase", label(status->phase)}, {"motivo", label(status->reason)},
                {"pes", list(npc->feet)}, {"humor", npc->mood}, {"andando", npc->walking}, {"obs", std::move(observed)}};
    }

    Json play(const std::string& verb, const Json& argument) {
        if (verb == "passar") {
            for (int i = 0, count = argument.get<int>(); i < count; ++i) {
                view.time += dt;
                Bench::frames(1);
                acoustics.update(view);
            }
            return nullptr;
        }
        if (verb == "tecla") {
            targets.frame(view);
            const auto& name = argument.at(0).get_ref<const std::string&>();
            const auto& letter = argument.at(1).get_ref<const std::string&>();
            const auto key = PlayerActions::keyNamed(letter);
            const auto id = keys.find(name);
            if (!id || keys.at(key, false) != id) throw std::runtime_error("tecla " + letter + " não corresponde a " + name);
            keys.press(key);
            const bool accepted = player->request(*id, true) || player->request(*id, false);
            keys.release(key);
            return accepted;
        }
        if (verb == "estado") return state(argument.get_ref<const std::string&>());
        auto answer = Bench::play(verb, argument);
        if (verb == "carregar") acoustics.update(view);
        return answer;
    }

    PlayerActions keys;
    Acoustics acoustics;
    std::unique_ptr<Domain> sounds, people;
};
} // namespace

int main(int argc, char** argv) {
    std::string context = "abrindo a sonda";
    try {
        if (argc != 2) throw std::invalid_argument("informe o caminho de inteligencia.vig");
        const auto plan = Json::parse(std::cin);
        PerceptionBench bench(argv[1], plan);
        auto result = Json::array();
        for (const auto& step : plan.at("passos")) {
            context = "passo " + std::to_string(result.size() + 1) + ": " + step.dump();
            result.push_back(bench.play(step.begin().key(), step.begin().value()));
        }
        std::cout << result << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << context << ": " << error.what() << '\n';
        return 1;
    }
}
