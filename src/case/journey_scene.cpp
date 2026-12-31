// A parte da campanha que mexe na cena viva; o arquivo e o andamento ficam em journey.cpp.
#include "journey.hpp"
#include "incident.hpp"
#include "journey_world.hpp"
#include "occurrence_spec.hpp"
#include "../gameplay/driving.hpp"
#include "../gameplay/exploration.hpp"
#include "../gameplay/session.hpp"
#include "../gameplay/snapshot.hpp"
#include "../blueprint/blueprint.hpp"
#include "../blueprint/nodes/itens.hpp"
#include "../intelligence/intelligence.hpp"
#include "../render/view.hpp"

#include <algorithm>
#include <cstdio>
#include <stdexcept>
#include <vector>

namespace venn {
namespace {
using Json = nlohmann::json;

const Json* field(const Json& object, std::string_view key) {
    if (!object.is_object()) return nullptr;
    const auto found = object.find(key);
    return found == object.end() ? nullptr : &*found;
}

Json sceneDocument(const JourneyScene& scene) {
    Json out;
    Snapshot::save(out, scene.player, scene.view);
    if (scene.fallen && !scene.fallen->empty()) out["quedas"] = scene.fallen->save(scene.view.origin);
    return out;
}

// O que o arquivo guarda por índice só vale num lugar com as mesmas contagens.
Json layoutOf(const Json& scene, const Exploration& player) {
    const Json& exploration = scene.at("exploracao");
    return {{"portas", exploration.at("portas").size()}, {"moveis", exploration.at("pose_dos_objetos").size()},
            {"luzes", player.house().lights.size()}};
}

const Json* story(const Json& scene) {
    const auto mundo = scene.find("mundo");
    if (mundo == scene.end()) return nullptr;
    const auto found = mundo->find("caso");
    return found == mundo->end() ? nullptr : &*found;
}

std::vector<std::string> traceIds(const OccurrenceSpec& spec) {
    std::vector<std::string> ids;
    ids.reserve(spec.traces.size());
    for (const auto& trace : spec.traces) ids.push_back(trace.id);
    return ids;
}
} // namespace

std::string Journey::capture(const JourneyScene& now) {
    try {
        const bool inCase = now.incident != nullptr;
        const OccurrenceSpec* spec = inCase ? campaign_->find(now.occurrence) : nullptr;
        if (inCase && !spec) return "Esta ocorrência não faz parte da campanha.";
        Json scene = sceneDocument(now), document;
        journey::Context context{.id = spec ? std::string_view(spec->id) : std::string_view{}};
        if (inCase) {
            Case& game = now.incident->game;
            document = game.document(now.player, now.view, now.incident->rubble().get());
            journey::golpesFromImpacts(document, scene);
            Json& people = scene["mundo"]["pessoas"];
            if (people.is_null()) people = Json::object();
            game.population(people, now.view);
            context.body = [&game](std::string_view id) { return game.stages(id); };
            context.npc = [&game](std::string_view id) { return game.casts(id); };
        }
        Json world = data_["mundo"], knowledge = data_["conhecimento"];
        journey::harvest(world, knowledge, scene, context);
        Json vehicle;
        if (now.car) {
            vehicle = now.car->save();
            journey::captureCargo(vehicle, scene, context.id);
        }
        Json layout = layoutOf(scene, now.player);

        // Os quadros das câmeras são do mundo; o documento do contexto não os repete.
        if (const auto mundo = scene.find("mundo"); mundo != scene.end() && mundo->contains("itens")) (*mundo)["itens"].erase("cameras");
        // Inteligência pertence ao mundo, não à cópia da rua ou do contrato.
        if (const auto mundo = scene.find("mundo"); mundo != scene.end()) mundo->erase("inteligencia");
        Json contract;
        if (inCase) {
            if (const auto mundo = document.find("mundo"); mundo != document.end()) mundo->erase("inteligencia");
            document.erase("cameras");
            const Json& all = data_["contratos"];
            contract = all.contains(spec->id) ? all[spec->id] : Json{{"estado", "unknown"}, {"recibos", Json::object()}};
            const int outcome = document.at("caso").at("desfecho");
            contract["desfecho"] = outcome ? std::string(Case::outcomeNames.at(std::size_t(outcome - 1))) : std::string();
            contract["legado"] = nullptr;
        }
        Json& receipts = inCase ? contract["recibos"] : data_["recibos"];
        if (const Json* told = story(scene))
            if (const auto given = told->find("recibos"); given != told->end())
                for (const auto& [name, value] : given->items())
                    if (!receipts.contains(name)) receipts[name] = value;

        if (inCase) {
            contract["caso"] = std::move(document);
            data_["contratos"][spec->id] = std::move(contract);
        } else data_["livre"] = std::move(scene);
        if (now.car) data_["veiculo"] = std::move(vehicle);
        data_["mundo"] = std::move(world);
        data_["conhecimento"] = std::move(knowledge);
        data_["planta"] = std::move(layout);
        return {};
    } catch (const std::exception& cause) {
        std::fprintf(stderr, "Falha ao guardar o mundo: %s\n", cause.what());
        return "Não foi possível guardar o estado do mundo. A partida guardada foi mantida.";
    }
}

std::string Journey::restore(const JourneyScene& next, RestorePose* pose) const {
    try {
        const bool inCase = next.incident != nullptr;
        const OccurrenceSpec* spec = inCase ? campaign_->find(next.occurrence) : nullptr;
        if (inCase && !spec) return "Esta ocorrência não faz parte da campanha.";
        static const Json none, empty = Json::object();
        const Json* contract = nullptr;
        if (inCase) {
            const Json& all = data_["contratos"];
            if (const auto found = all.find(spec->id); found != all.end()) contract = &*found;
        }
        const Json& kept = !inCase ? data_["livre"] : contract && contract->contains("caso") ? (*contract)["caso"] : none;
        const Json& legacy = contract && contract->contains("legado") ? (*contract)["legado"] : none;
        const Json& receipts = !inCase ? data_["recibos"] : contract ? (*contract)["recibos"] : empty;
        const Json &world = data_["mundo"], &knowledge = data_["conhecimento"];
        const auto vehicle = data_.find("veiculo");
        if (world.empty() && kept.is_null() && legacy.is_null() && receipts.empty()) {
            if (next.car) {
                if (vehicle != data_.end()) {
                    Json ready = *vehicle;
                    journey::restoreCargo(ready, empty);
                    next.car->load(ready);
                } else next.car->migrateSeat();
            }
            return {};
        }

        const bool hadCase = std::ranges::any_of(data_.at("contratos"), [](const Json& entry) {
            return !entry.at("caso").is_null() || !entry.at("legado").is_null();
        });
        const bool stockStarted = world.value("estoque_iniciado", false);
        const Json* canonicalWorld = field(world, "mundo");
        const Json* canonicalItems = canonicalWorld ? field(*canonicalWorld, "itens") : nullptr;
        const Json* stock = canonicalItems ? field(*canonicalItems, "itens") : nullptr;
        const bool hasDepot = stock && stock->is_object() && std::ranges::any_of(*stock, [](const Json& item) {
            return item.is_object() && item.contains(Items::depot);
        });
        const bool migrateFreeStock = !inCase && !hadCase && !stockStarted && !hasDepot;
        if (migrateFreeStock) next.player.circuits(next.view, 0);
        const Json fresh = sceneDocument(next);
        const bool sameLayout = data_["planta"].is_null() || data_["planta"] == layoutOf(fresh, next.player);
        const std::vector<std::string> traces = spec ? traceIds(*spec) : std::vector<std::string>{};
        journey::Context context{.id = spec ? std::string_view(spec->id) : std::string_view{}, .traces = traces};
        const auto* machine = next.player.blueprintMachine();
        context.npcResident = [machine, &room = next.player.house()](std::string_view id) {
            const auto* entity = room.thing(id);
            return entity && entity->kind == Target::Kind::Npc && machine &&
                std::ranges::contains(machine->npcs(), id, &NpcState::id);
        };
        if (const auto& package = next.player.cognitionPackage()) {
            context.npcRecognizesVoice = [bundle = package.get()](std::string_view id, std::string_view source) {
                const auto* subject = bundle->subject(id);
                return subject && std::binary_search(subject->voices.begin(), subject->voices.end(), source);
            };
        }
        if (inCase) {
            const Case& game = next.incident->game;
            context.body = [&game](std::string_view id) { return game.stages(id); };
            context.npc = [&game](std::string_view id) { return game.casts(id); };
            // Só uma campanha sem estoque anterior pode receber o estoque inicial da ocorrência.
            context.firstCase = !hadCase && !stockStarted;
        }
        const auto merge = [&](Json& document) {
            // Uma regra que entrou depois do que está guardado começa como a candidata a tem.
            if (const auto machine = fresh.find("blueprints"); machine != fresh.end()) {
                if (!document.contains("blueprints")) document["blueprints"] = *machine;
                else for (const auto& [id, object] : machine->at("objetos").items())
                    if (Json& objects = document["blueprints"]["objetos"]; !objects.contains(id)) objects[id] = object;
            }
            journey::overlay(document, world, knowledge, context, sameLayout);
            // O assento já precisa valer quando o caso retoma; não carregue um carro local antes do compartilhado.
            if (vehicle != data_.end()) {
                Json& ready = document["veiculo"];
                ready = *vehicle;
                journey::restoreCargo(ready, document);
            } else {
                Json none;
                journey::restoreCargo(none, document);
            }
            if (!receipts.empty() && story(document))
                for (const auto& [name, value] : receipts.items()) document["mundo"]["caso"]["recibos"][name] = value;
        };

        if (!inCase) {
            Json document = kept.is_object() ? kept : fresh;
            merge(document);
            if (migrateFreeStock) {
                const Json* freshWorld = field(fresh, "mundo");
                const Json* freshItems = freshWorld ? field(*freshWorld, "itens") : nullptr;
                const Json* freshStock = freshItems ? field(*freshItems, "itens") : nullptr;
                if (freshItems && freshItems->value("deposito_configurado", false) && freshStock && freshStock->is_object()) {
                    Json& destination = document["mundo"]["itens"]["itens"];
                    if (destination.is_null()) destination = Json::object();
                    for (const auto& [id, item] : freshStock->items())
                        if (!destination.contains(id)) destination[id] = item;
                }
            }
            document["versao"] = sessionVersion;
            document["jogador"] = next.player.who().id;
            return applySession(document, {next.player, next.view, next.fallen, next.car}, pose);
        }
        Case& game = next.incident->game;
        Json document = kept.is_object() ? kept : game.document(next.player, next.view, next.incident->rubble().get());
        if (kept.is_null() && legacy.is_object()) {
            document["ocorrencia_id"] = legacy.at("ocorrencia_id");
            document["valor_recebido"] = legacy.at("valor_recebido");
            document["caso"]["desfecho"] = legacy.at("desfecho");
            if (legacy.contains("vestigios")) document["caso"]["vestigios"] = legacy.at("vestigios");
        }
        document["caso"]["jogador"] = next.player.who().id;
        const Json shared = world.value("mundo", Json::object());
        auto problem = game.adopt(std::move(document), next.player, next.view, *next.incident, game, pose, [&](Json& scene) {
            merge(scene);
            if (shared.contains("casa")) journey::impactsFromGolpes(scene);
        });
        if (problem.empty())
            if (const auto people = shared.find("pessoas"); people != shared.end() && people->contains("gente"))
                game.inherit(people->at("gente"));
        return problem;
    } catch (const std::exception& cause) {
        std::fprintf(stderr, "Falha ao restaurar o mundo: %s\n", cause.what());
        return "Campanha salva inválida. A partida atual foi mantida.";
    }
}

std::string Journey::transfer(const JourneyScene& next, RestorePose* pose, GlobalPoint feet) const {
    if (auto why = restore(next, pose); !why.empty()) return why;
    Driving* car = next.car;
    if (car && next.incident && state(next.occurrence) == ContractState::Accepted) {
        const auto& spec = *campaign_->find(next.occurrence);
        if (!spec.cab && car->riding()) return "Desça do veículo antes de iniciar a ocorrência a pé.";
        if (spec.parking || spec.cab) {
            const auto why = spec.parking
                ? car->park(glm::dvec3(spec.parking->position), glm::radians(spec.parking->degrees)) : car->parkHome();
            if (!why.empty()) return why;
        }
        if (spec.cab) car->enter(false);
    }
    // Embarcado, a posição já veio do banco. put desfaz o vínculo com o veículo.
    if (!car || !car->riding()) next.player.put(next.view, next.view.origin.toLocal(feet).value);
    return {};
}
} // namespace venn
