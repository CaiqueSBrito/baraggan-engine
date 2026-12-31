// A partida reaproveita as teclas, os quadros e a audição da sonda de percepção, sem renderizador.
#define main perceptionProbeMain
#include "intelligence_perception_probe.cpp"
#undef main

#include "../../src/blueprint/domains/inteligencia.hpp"

#include <iterator>

namespace {
struct MemoryBench : PerceptionBench {
    MemoryBench(const std::filesystem::path& package, const Json& plan)
        : PerceptionBench(package, plan), memoryDomain(openIntelligence(stage())) {
        scene.domains.insert(std::prev(scene.domains.end()), memoryDomain.get());
    }

    Json snapshot() const {
        Json saved;
        memoryDomain->save(saved);
        return saved;
    }

    template<class Action>
    static std::string rejection(Action attempt) {
        try {
            attempt();
        } catch (const std::invalid_argument& error) {
            return error.what();
        }
        return {};
    }

    Json trySnapshot(const Json& candidate) {
        const auto checked = rejection([&] { memoryDomain->check(candidate); });
        auto afterCheck = snapshot();
        const auto loaded = rejection([&] { memoryDomain->load(candidate); });
        return {{"check", checked}, {"apos_check", std::move(afterCheck)}, {"load", loaded}};
    }

    Json rejectInvalidSnapshot() {
        auto candidate = snapshot();
        auto& individuals = candidate.at("individuos");
        // A primeira entrada é válida, mas diferente da que está em jogo; a última tem revisão inválida.
        auto& confidence = individuals.begin().value().at("lembrancas").begin().value().at("confianca");
        confidence = confidence.get<double>() / 2;
        memoryDomain->check(candidate);
        std::prev(individuals.end()).value().at("revisao") = "incompatível";
        return trySnapshot(candidate);
    }

    Json play(const std::string& verb, const Json& argument) {
        if (verb == "memoria") return snapshot();
        if (verb == "restaurar_memoria") {
            memoryDomain->check(argument);
            memoryDomain->load(argument);
            return nullptr;
        }
        if (verb == "recusar_memoria") return rejectInvalidSnapshot();
        if (verb == "tentar_memoria") return trySnapshot(argument);
        if (verb == "fato") {
            const auto& package = player->cognitionPackage();
            const auto* fact = package ? package->memoryFact(argument.get_ref<const std::string&>()) : nullptr;
            if (!fact) throw std::runtime_error("fato fora do pacote: " + argument.dump());
            return {{"id", fact->id}, {"sujeito", fact->subject}, {"validade", fact->validity},
                    {"importancia", fact->importance}, {"relatos", fact->reports}};
        }
        return PerceptionBench::play(verb, argument);
    }

    std::unique_ptr<Domain> memoryDomain;
};
} // namespace

int main(int argc, char** argv) {
    std::string context = "abrindo a sonda de memória";
    try {
        if (argc != 2) throw std::invalid_argument("informe o caminho de inteligencia.vig");
        const auto plan = Json::parse(std::cin);
        MemoryBench bench(argv[1], plan);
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
