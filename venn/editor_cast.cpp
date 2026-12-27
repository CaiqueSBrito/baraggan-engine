#include "editor.hpp"
#include "actors.hpp"
#include "editor_ui.hpp"
#include "playable.hpp"
#include "renderer.hpp"
#include <cmath>
#include <cstdio>
#include <utility>

namespace venn {
using glm::vec3;

void Editor::useCast(Json action, const View& view) {
    if (action.is_null() || !action.contains("op")) return;
    const std::string op = action.at("op");
    if (op == "cast_inspect") {
        select(-1);
        return;
    }
    if (op == "cast_pick") {
        importModel(action.at("target").get<std::string>());
        return;
    }
    if (op == "cast_place") {
        float depth = 80.f;
        if (pick(mesh, view.eye, view.forward, depth) < 0) depth = 2.f;
        placeCharacter(action.at("id").get<std::string>(), view.eye + view.forward * depth, view);
        return;
    }
    if (op == "check" || op == "add" || op == "set" || op == "remove" || op == "undo") {
        request("cast", house, action);
    }
}

void Editor::offerCastFile(const std::string& target, std::string path) {
    castPanel.offerFile(target, std::move(path));
}

void Editor::receiveCast(const Json& operation, const Json& reply) {
    castPanel.receive(operation, reply);
    const std::string op = operation.at("op");
    if (op == "list") {
        setMovements(reply.at("movements"));
        checkBlueprints();
        return;
    }
    // Um movimento não está no pacote do elenco: nada a refazer.
    if (op == "movement_set" || op == "movement_remove" || (op == "undo" && !reply.at("reconstruir"))) {
        request("cast", house, {{"op", "list"}});
        return;
    }
    if (op == "add" || op == "set" || op == "remove" || op == "undo") {
        castRebuilding = true;
        nextCastCheck = 0;
        tasks.update({Task::State::Running, "elenco", "Preparar personagens", "Iniciando..."});
        request("cast", house, {{"op", "list"}});
        return;
    }
    if (op == "status") {
        const bool running = reply.value("running", false);
        const std::string stage = reply.value("stage", std::string{});
        const float share = reply.value("share", 0.f);
        castPanel.setStatus(running, stage, share);
        if (running) {
            tasks.update({Task::State::Running, "elenco", "Preparar personagens",
                          stage + " (" + std::to_string(int(share * 100.f)) + "%)"});
            return;
        }
        if (!castRebuilding) return;
        castRebuilding = false;
        const std::string error = reply.value("error", std::string{});
        if (!error.empty()) {
            tasks.update({Task::State::Failed, "elenco", "Preparar personagens", error});
            fail("elenco", error, {}, reply.value("fix", std::string{}));
            return;
        }
        const uint64_t rev = reply.value("revision", uint64_t{0});
        if (reply.value("done", false) && rev > castRevision) {
            castRevision = rev;
            reloadCast(reply.value("package", std::string{}));
            tasks.update({Task::State::Done, "elenco", "Preparar personagens", "Pronto."});
            request("cast", house, {{"op", "list"}});
            notify("Personagens atualizados. Arraste da aba Personagens para a cena.");
        }
    }
}

void Editor::reloadCast(const std::string& packagePath) {
    if (!actors || packagePath.empty()) return;
    fallen.reset();
    fallKeys.clear();
    fallWaiting.clear();
    motionPreview.crowd.reset();
    actors->reload(packagePath);
    fallen.emplace(*actors);
    setUsualPlayable(actors->usual());
    movementsChanged = true;
    if (renderer) renderer->reloadActors();
}

void Editor::followCast(const View& view) {
    if (castPanel.needsListing()) request("cast", house, {{"op", "list"}});
    if (auto action = castPanel.importForm(); !action.is_null()) useCast(std::move(action), view);
    if (castRebuilding && ImGui::GetTime() >= nextCastCheck) {
        nextCastCheck = ImGui::GetTime() + 0.25;
        request("cast", house, {{"op", "status"}});
    }
}

void Editor::placeCharacter(const std::string& id, vec3 at, const View& view) {
    if (const char* why = insertBlocked(); why != nullptr) {
        notify(why);
        return;
    }
    auto& npcs = draft["npcs"];
    if (!npcs.is_object()) npcs = Json::object();
    std::string newId;
    for (int i = 1; i < 10000; ++i) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "npc-%03d", i);
        std::string candidate = houses[house] + "/npc/" + buf;
        if (!npcs.contains(candidate)) {
            newId = std::move(candidate);
            break;
        }
    }
    std::string name = id;
    float height = 1.7f;
    float radius = 0.25f;
    if (const CharacterInfo* info = actors ? actors->findCharacter(id) : nullptr) {
        name = info->name;
        height = info->height;
        radius = info->radius;
    } else if (const Json* row = castPanel.findCharacter(id)) {
        name = row->value("name", id);
        height = row->value("height", 1.7f);
        radius = row->value("radius", 0.25f);
    }
    const float yaw = glm::degrees(std::atan2(-view.forward.x, -view.forward.z));
    npcs[newId] = {
        {"name", name},
        {"position", {at.x, at.y, at.z}},
        {"yaw", yaw},
        {"model", id},
        {"height", height},
        {"radius", radius},
        {"categories", Json::array()},
    };
    if (!request("show", house)) {
        draft = checkpoint;
        return;
    }
    recordStudio();
    for (size_t i = 0; i < objects.size(); ++i) {
        if (objects[i].id == newId) {
            select(int(i));
            break;
        }
    }
    workspace.inspectorOpen = true;
    notify("Personagem posto na cena. Ctrl+Z desfaz; Ctrl+S publica.");
}
} // namespace venn
