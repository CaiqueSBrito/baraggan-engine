// Joga ações do Blueprint no quadro lógico e nas rotinas de save da partida livre, sem desenhar a sala.
#include "gameplay/exploration.hpp"
#include "gameplay/scene_targets.hpp"
#include "gameplay/player_actions.hpp"
#include "gameplay/session.hpp"
#include "gameplay/snapshot.hpp"
#include "render/view.hpp"
#include <iostream>
#include <stdexcept>

namespace {
using namespace venn;
using Json = nlohmann::json;
} // namespace

int main() try {
    const Json plan = Json::parse(std::cin);
    const auto& rules = plan.at("blueprints");
    Room room;
    room.blueprints = std::make_shared<Json>(rules);
    room.slabs.push_back({{-20,-20},{20,20},-.15f,0});
    for (const auto& [id, authored] : rules.at("npcs").items()) {
        const auto point = authored.at("position").get<std::array<float,3>>();
        PlacedActor npc;
        npc.id = id;
        npc.modelId = "pessoa";
        npc.feet = {point[0],point[1],point[2]};
        room.npcs.push_back(std::move(npc));
        Thing thing;
        thing.id = id;
        thing.kind = Target::Kind::Npc;
        thing.at = room.npcs.back().feet;
        room.things.push_back(std::move(thing));
    }
    View view{{0,1.6f,0},{0,0,-1}}; // Todo o elenco está atrás da câmera.
    view.motion.fill({1,0,0,0});
    Exploration player(room,view);
    const std::filesystem::path folder = plan.at("pacote").get<std::string>();
    player.bindAnimations(folder);
    PlayerActions keys;
    keys.adopt(&rules);
    SceneTargets targets;
    Systems systems;
    systems.actions = &keys;
    systems.targets = &targets;
    systems.domains = {&targets};
    player.join(&systems);
    targets.open(player,room,view,[](std::string_view, glm::vec3, float, float) {});
    targets.frame(view);
    const SessionScene session{player,view,nullptr};
    bool paused = false;
    const auto then = [&](int frames) {
        for (int i = 0; i < frames; ++i) {
            constexpr float dt = 1.f / 60.f;
            player.circuits(view,dt);
            player.animate(folder,dt);
            targets.frame(view);
        }
        if (!player.failure().empty()) throw std::runtime_error(player.failure());
    };
    Json results = Json::array();
    for (const auto& [unused, step] : plan.at("steps").items()) {
        const auto& verb = step.begin().key();
        const auto& input = step.begin().value();
        if (verb == "tecla") {
            const auto key = keys.at(PlayerActions::keyNamed(input.get_ref<const std::string&>()), false);
            if (!key || !player.request(*key, false)) throw std::runtime_error("ação não recebida: " + input.dump());
        } else if (verb == "pausa") paused = input.get<bool>();
        else if (verb == "quadros") {
            if (!paused) then(input.get<int>());
        }
        else if (verb == "revisao") ++room.revision;
        else if (verb == "salvar") results.push_back(saveSession(input.get<std::string>(),session));
        else if (verb == "carregar") {
            const auto result = loadSession(input.get<std::string>(),session);
            if (result.empty()) player.returned(view);
            results.push_back(result);
        } else if (verb == "estado") {
            Json state;
            Snapshot::save(state,player,view);
            state["visiveis"] = Json::array();
            for (const auto& actor : player.npcs()) state["visiveis"].push_back(actor.id);
            results.push_back(std::move(state));
        } else throw std::runtime_error("passo não reconhecido: " + verb);
        if (!player.failure().empty()) throw std::runtime_error(player.failure());
    }
    std::cout << results << '\n';
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
