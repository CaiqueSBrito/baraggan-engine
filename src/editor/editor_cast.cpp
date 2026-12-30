#include "editor.hpp"
#include "../actors/actors.hpp"
#include "../ui/editor_ui.hpp"
#include "../gameplay/playable.hpp"
#include "../render/renderer.hpp"
#include <cmath>
#include <cstdio>
#include <stdexcept>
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
        request("cast", house, {{"op", "report"}});
        return;
    }
    if (op == "priority") {
        if (!reply.at("aplicado").get<bool>()) castUrged.clear(); // O preparo ainda não corria: vai de novo na próxima consulta.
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
            // A abertura também prepara, sem ninguém ter pedido aqui.
            castRebuilding = true;
            tasks.update({Task::State::Running, "elenco", "Preparar personagens",
                          stage + " (" + std::to_string(int(share * 100.f)) + "%)"});
            urgeCast();
            return;
        }
        const bool awaited = std::exchange(castRebuilding, false);
        castUrged.clear();
        const std::string error = reply.value("error", std::string{});
        if (!error.empty()) {
            if (!awaited && error == castFailure) return;
            castFailure = error;
            tasks.update({Task::State::Failed, "elenco", "Preparar personagens", error});
            fail("elenco", error, {}, reply.value("fix", std::string{}));
            return;
        }
        castFailure.clear();
        const uint64_t rev = reply.value("revision", uint64_t{0});
        if (reply.value("done", false) && rev > castRevision) {
            castRevision = rev;
            if (!reloadCast(reply.value("package", std::string{}))) return;
            tasks.update({Task::State::Done, "elenco", "Preparar personagens", "Pronto."});
            request("cast", house, {{"op", "list"}});
            notify("Personagens atualizados. Arraste da aba Personagens para a cena.");
        } else if (awaited) {
            tasks.update({Task::State::Done, "elenco", "Preparar personagens", "Pronto."});
        }
    }
}

// Quem está selecionado, na Biblioteca ou na cena, é preparado antes dos outros.
void Editor::urgeCast() {
    static const std::string none;
    const std::string& chosen = !castPanel.selectedId().empty() ? castPanel.selectedId() :
                                selected >= 0 && objects[size_t(selected)].isNpc ? objects[size_t(selected)].npcModel : none;
    if (chosen.empty() || chosen == castUrged) return;
    castUrged = chosen;
    request("cast", house, {{"op", "priority"}, {"id", castUrged}});
}

bool Editor::reloadCast(const std::string& packagePath) {
    if (!actors || packagePath.empty()) return false;
    fallen.reset();
    fallKeys.clear();
    fallWaiting.clear();
    motionPreview.crowd.reset();
    std::string error;
    try { actors->reload(packagePath); }
    catch (const std::runtime_error& refused) { error = refused.what(); } // O elenco anterior continua em cena.
    fallen.emplace(*actors);
    if (!error.empty()) {
        tasks.update({Task::State::Failed, "elenco", "Preparar personagens", error});
        fail("elenco", error, {}, "Refaça o preparo do elenco na Biblioteca, em Personagens.");
        return false;
    }
    setUsualPlayable(actors->usual());
    movementsChanged = true;
    return true;
}

void Editor::followCast(const View& view) {
    if (castPanel.needsListing()) request("cast", house, {{"op", "list"}});
    if (auto action = castPanel.importForm(); !action.is_null()) useCast(std::move(action), view);
    // Sem preparo conhecido, uma consulta de vez em quando acha o que a abertura ou outra janela começou.
    if (ImGui::GetTime() >= nextCastCheck) {
        nextCastCheck = ImGui::GetTime() + (castRebuilding ? 0.25 : 2.0);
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
    notify("Personagem posto na cena. Ctrl+Z desfaz; Ctrl+S salva.");
}
} // namespace venn
