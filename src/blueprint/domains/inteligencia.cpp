#include "inteligencia.hpp"
#include "all.hpp"
#include "../../gameplay/exploration.hpp"
#include "../../gameplay/scene_targets.hpp"

#include <nlohmann/json.hpp>

#include <cmath>
#include <initializer_list>
#include <set>
#include <stdexcept>
#include <string>

namespace venn {
namespace {
using Json = nlohmann::json;
using namespace intelligence;

[[noreturn]] void invalid(const std::string& detail) {
    throw std::invalid_argument("Memória de inteligência inválida: " + detail);
}
void fields(const Json& value, std::initializer_list<const char*> names, const std::string& where) {
    if (!value.is_object() || value.size() != names.size()) invalid(where + ": campos inválidos");
    for (const auto* name : names) if (!value.contains(name)) invalid(where + ": falta " + name);
}
double number(const Json& value, const std::string& where) {
    if (!value.is_number()) invalid(where + ": esperado número");
    const double result = value.get<double>();
    if (!std::isfinite(result)) invalid(where + ": número não finito");
    return result;
}
double confidence(const Json& value, const std::string& where) {
    const double result = number(value, where);
    if (result <= 0 || result > 1) invalid(where + ": confiança fora do intervalo");
    return result;
}
bool authorizedRelation(const Package& package, std::string_view peer, std::string_view owner) {
    for (const auto& fact : package.memoryFacts()) if (canReport(fact, peer, owner)) return true;
    return false;
}
MemoryState readState(const Json& in, const Package* package) {
    try {
        MemoryState result;
        if (in.is_null()) return result;
        fields(in, {"versao", "tempo", "individuos"}, "raiz");
        const auto& version = in.at("versao");
        if (!version.is_number_integer() || (version != 1 && version != 2))
            invalid("versão incompatível: " + version.dump());
        const bool explicitDeadline = version == 2;
        result.now = number(in.at("tempo"), "tempo");
        if (result.now < 0) invalid("tempo negativo");
        const auto& individuals = in.at("individuos");
        if (!individuals.is_object() || individuals.empty()) invalid("indivíduos inválidos");
        if (!package) invalid("pacote ausente");
        std::set<std::string, std::less<>> owners;
        for (auto individual = individuals.begin(); individual != individuals.end(); ++individual) {
            const std::string owner(package->memorySubjectId(individual.key()));
            if (!owners.emplace(owner).second) invalid(owner + ": indivíduo duplicado após migração");
            const auto& value = individual.value();
            fields(value, {"perfil", "revisao", "lembrancas", "relacoes"}, owner);
            const auto* profile = package->profile(owner);
            if (!profile) invalid(owner + ": indivíduo desconhecido sem migração");
            if (!value.at("perfil").is_string() || !value.at("revisao").is_string()) invalid(owner + ": perfil incompatível");
            const auto& savedProfile = value.at("perfil").get_ref<const std::string&>();
            const auto& revision = value.at("revisao").get_ref<const std::string&>();
            if ((savedProfile != profile->id || revision != profile->revision) &&
                !package->memoryProfileMigration(owner, savedProfile, revision)) invalid(owner + ": perfil incompatível");
            const auto& memories = value.at("lembrancas");
            const auto& relations = value.at("relacoes");
            if (!memories.is_object() || !relations.is_object() || (memories.empty() && relations.empty()))
                invalid(owner + ": conteúdo inválido ou vazio");
            IndividualMemory decoded;
            std::set<std::string, std::less<>> facts;
            for (auto item = memories.begin(); item != memories.end(); ++item) {
                const auto* fact = package->memoryFact(package->memoryFactId(item.key()));
                if (!fact) invalid(owner + ": fato desconhecido sem migração: " + item.key());
                if (!facts.emplace(fact->id).second) invalid(owner + ": fato duplicado após migração: " + fact->id);
                const auto& record = item.value();
                fields(record, explicitDeadline
                    ? std::initializer_list<const char*>{"cadeia", "observado", "aprendido", "confianca", "acredita", "vence"}
                    : std::initializer_list<const char*>{"cadeia", "observado", "aprendido", "confianca", "acredita"},
                    owner + "/" + item.key());
                const auto& chain = record.at("cadeia");
                if (!chain.is_array() || chain.empty()) invalid(owner + ": cadeia vazia ou inválida");
                Recollection memory;
                std::set<std::string, std::less<>> seen;
                for (const auto& entry : chain) {
                    if (!entry.is_string()) invalid(owner + ": participante inválido");
                    std::string id(package->memorySubjectId(entry.get_ref<const std::string&>()));
                    if (!seen.insert(id).second) invalid(owner + ": ciclo na cadeia");
                    if (memory.path.empty()) {
                        if (!canWitness(*package, *fact, id)) invalid(owner + ": testemunha não autorizada");
                    } else if (!canReport(*fact, memory.path.back(), id)) invalid(owner + ": relato não autorizado");
                    memory.path.push_back(std::move(id));
                }
                if (memory.path.back() != owner) invalid(owner + ": cadeia termina em outro indivíduo");
                memory.observed = number(record.at("observado"), "observado");
                memory.learned = number(record.at("aprendido"), "aprendido");
                memory.confidence = confidence(record.at("confianca"), "confiança");
                if (!record.at("acredita").is_boolean()) invalid(owner + ": crença inválida");
                memory.believed = record.at("acredita").get<bool>();
                if (memory.observed < 0 || memory.observed > memory.learned || memory.learned > result.now)
                    invalid(owner + ": tempos inválidos");
                if (memory.path.size() == 1 && (memory.observed != memory.learned || !memory.believed))
                    invalid(owner + ": observação direta inválida");
                memory.deadline = deadline(*fact, memory);
                if (explicitDeadline) {
                    const double saved = number(record.at("vence"), "vence");
                    if (saved <= memory.learned) invalid(owner + ": prazo inválido");
                    memory.deadline = std::min(memory.deadline, saved);
                }
                if (active(memory, result.now)) decoded.memories.emplace(fact->id, std::move(memory));
            }
            for (auto relation = relations.begin(); relation != relations.end(); ++relation) {
                const auto peer = package->memorySubjectId(relation.key());
                if (!authorizedRelation(*package, peer, owner)) invalid(owner + ": relação não autorizada");
                if (!decoded.trust.emplace(peer, confidence(relation.value(), "relação")).second)
                    invalid(owner + ": relação duplicada após migração");
            }
            if (!decoded.memories.empty() || !decoded.trust.empty()) result.individuals.emplace(owner, std::move(decoded));
        }
        return result;
    } catch (const Json::exception& error) {
        invalid(std::string("JSON: ") + error.what());
    }
}
} // namespace

void IntelligenceDomain::save(nlohmann::json& out) const {
    out = nullptr;
    const auto* package = memory_.package();
    if (!package) return;
    Json individuals = Json::object();
    for (const auto& [owner, individual] : memory_.state().individuals) {
        Json memories = Json::object();
        for (const auto& [id, unused] : individual.memories) {
            const auto* memory = memory_.remember(owner, id);
            if (!memory) continue;
            memories[id] = {{"cadeia", memory->path}, {"observado", memory->observed},
                            {"aprendido", memory->learned}, {"confianca", memory->confidence},
                            {"acredita", memory->believed}, {"vence", memory->deadline}};
        }
        if (memories.empty() && individual.trust.empty()) continue;
        const auto* profile = package->profile(owner);
        if (!profile) throw std::invalid_argument("Memória de inteligência: perfil ausente para " + owner);
        Json relations = Json::object();
        for (const auto& [peer, value] : individual.trust) relations[peer] = value;
        individuals[owner] = {{"perfil", profile->id}, {"revisao", profile->revision},
                              {"lembrancas", std::move(memories)}, {"relacoes", std::move(relations)}};
    }
    if (!individuals.empty()) out = {{"versao", 2}, {"tempo", memory_.state().now}, {"individuos", std::move(individuals)}};
}
void IntelligenceDomain::check(const nlohmann::json& in) const { (void)readState(in, memory_.package()); }
void IntelligenceDomain::load(const nlohmann::json& in) { memory_.adopt(readState(in, memory_.package())); }
std::unique_ptr<Domain> openIntelligence(const Exploration& exploration, const SceneTargets& sceneTargets) {
    return std::make_unique<IntelligenceDomain>(
        exploration.cognitionPackage(), exploration, sceneTargets,
        [](const Exploration& player, const SceneTargets& targets, const Target& target, std::string_view id) {
            if (player.hidden(id)) return false;
            if (const Being* body = targets.being(target)) return body->alive && body->visible;
            return true;
        });
}
std::unique_ptr<Domain> openIntelligence(const SceneStage& stage) {
    return openIntelligence(stage.player, stage.targets);
}

} // namespace venn
