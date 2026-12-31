// Troca de elenco regional pelo caminho de projeção da jornada, sem ocorrência nem renderizador.
#define main perceptionProbeMain
#include "intelligence_perception_probe.cpp"
#undef main

#include "../../src/blueprint/domains/inteligencia.hpp"
#include "../../src/case/journey_world.hpp"

#include <algorithm>
#include <iterator>

namespace {
struct JourneyBench : PerceptionBench {
    JourneyBench(const std::filesystem::path& package, const Json& plan)
        : PerceptionBench(package, plan), memoryDomain(openIntelligence(stage())) {
        scene.domains.insert(std::prev(scene.domains.end()), memoryDomain.get());
    }

    Json document() const {
        Json out{{"versao", sessionVersion}, {"jogador", player->who().id}};
        Snapshot::save(out, *player, view);
        return out;
    }

    journey::Context context(std::string_view name) const {
        journey::Context out{};
        out.id = name;
        out.npcResident = [machine = player->blueprintMachine()](std::string_view id) {
            return machine && std::ranges::contains(machine->npcs(), id, &NpcState::id);
        };
        if (const auto& package = player->cognitionPackage()) {
            out.npcRecognizesVoice = [bundle = package.get()](std::string_view id, std::string_view source) {
                const auto* subject = bundle->subject(id);
                return subject && std::binary_search(subject->voices.begin(), subject->voices.end(), source);
            };
        }
        return out;
    }

    Json play(const std::string& verb, const Json& argument) {
        if (verb == "memoria") {
            Json out;
            memoryDomain->save(out);
            return out;
        }
        if (verb == "pacote") return bool(player->cognitionPackage());
        return PerceptionBench::play(verb, argument); // Inclui saveSession/loadSession e a partida completa.
    }

    std::unique_ptr<Domain> memoryDomain;
};

// As três plantas sintéticas compartilham os índices de portas, móveis e luzes; só muda o elenco regional.
std::string restore(JourneyBench& candidate, std::string_view name, Json document,
                    const Json& world, const Json& knowledge) {
    try {
        journey::overlay(document, world, knowledge, candidate.context(name), true);
    } catch (const std::invalid_argument& error) {
        return std::string("overlay: ") + error.what();
    }
    return applySession(document, {*candidate.player, candidate.view, nullptr});
}

class JourneyProbe {
public:
    JourneyProbe(std::filesystem::path package, const Json& plan)
        : package_(std::move(package)), scenes_(plan.at("cenas")),
          settings_{{"inicio", plan.at("inicio")}, {"baffle", plan.at("baffle")}, {"jogador", plan.at("jogador")}},
          current_(plan.at("atual").get<std::string>()), active_(open(current_)) {}

    Json play(const std::string& verb, const Json& argument) {
        if (verb == "atual") return current_;
        if (verb == "trocar") return transfer(argument.get_ref<const std::string&>());
        if (verb == "tentar") {
            const auto& name = argument.at("cena").get_ref<const std::string&>();
            auto candidate = open(name);
            return restore(*candidate, name, argument.at("partida"), argument.at("mundo"), knowledge_);
        }
        return active_->play(verb, argument);
    }

private:
    std::unique_ptr<JourneyBench> open(const std::string& name) {
        settings_["cena"] = scenes_.at(name);
        return std::make_unique<JourneyBench>(package_, settings_);
    }

    std::string transfer(const std::string& name) {
        auto world = world_, knowledge = knowledge_;
        journey::harvest(world, knowledge, active_->document(), active_->context(current_));
        auto candidate = open(name);
        auto problem = restore(*candidate, name, candidate->document(), world, knowledge);
        if (!problem.empty()) return problem;
        candidate->acoustics.update(candidate->view);
        candidate->targets.frame(candidate->view);
        active_ = std::move(candidate);
        current_ = name;
        world_ = std::move(world);
        knowledge_ = std::move(knowledge);
        return {};
    }

    std::filesystem::path package_;
    const Json& scenes_;
    Json settings_;
    std::string current_;
    std::unique_ptr<JourneyBench> active_;
    Json world_ = Json::object(), knowledge_ = Json::object();
};
} // namespace

int main(int argc, char** argv) {
    std::string context = "abrindo a sonda de jornada";
    try {
        if (argc != 2) throw std::invalid_argument("informe o caminho de inteligencia.vig");
        const auto plan = Json::parse(std::cin);
        JourneyProbe probe(argv[1], plan);
        auto answers = Json::array();
        for (const auto& step : plan.at("passos")) {
            context = "passo " + std::to_string(answers.size() + 1) + ": " + step.dump();
            answers.push_back(probe.play(step.begin().key(), step.begin().value()));
        }
        std::cout << answers << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << context << ": " << error.what() << '\n';
        return 1;
    }
}
