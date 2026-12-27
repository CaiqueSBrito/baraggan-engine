#include "editor.hpp"
#include "editor_ui.hpp"
#include <algorithm>
#include <utility>

namespace venn {
namespace {
constexpr const char* question = "Criatura não salva";

std::string describe(const nlohmann::json& job, const std::string& species) {
    const auto& op = job.at("op").get_ref<const std::string&>();
    if (op == "import") return job.at("alvo") == "modelo" ? "Importar o modelo de "+species : "Importar as animações de "+species;
    return (op == "publish" ? "Publicar " : "Preparar a vista de ")+species;
}
} // namespace

void Editor::creatureSpace() {
    auto action = creatures.draw(workspace);
    if (action.is_null()) return;
    const auto& op = action.at("op").get_ref<const std::string&>();
    if (op == "pick") importModel(action.at("alvo"));
    else if (op == "publish") speciesJob = std::move(action);
    else openSpecies(std::move(action));
}

void Editor::openSpecies(Json action) {
    nextSpecies = std::move(action); // Vale a última escolha.
    askingSpecies = false;
}

void Editor::editSpecies(const std::string& id) {
    workspace.space = Space::Creatures;
    workspace.clean = false;
    if (creatures.opened() != id) openSpecies({{"op","open"},{"id",id}});
}

void Editor::createSpecies() {
    workspace.space = Space::Creatures;
    workspace.clean = false;
    creatures.propose();
}

std::string Editor::placementBlocked(const std::string& id) const {
    if (!occurrences.active()) return "Abra uma ocorrência na aba Ocorrências antes de pôr uma criatura na cena.";
    const auto& shelf = creatures.listing();
    if (!shelf.is_object()) return "Aguarde a leitura das espécies.";
    const auto& rows = shelf.at("itens");
    const auto row = std::ranges::find_if(rows,[&](const Json& entry) { return entry.at("id") == id; });
    if (row == rows.end()) return "Esta espécie não existe mais.";
    return row->at("estado") == "rascunho" ? "A espécie ainda é um rascunho. Publique-a na etapa 7 da aba Criaturas." : "";
}

void Editor::placeCreature(const std::string& id, glm::vec3 at) {
    if (const auto why = placementBlocked(id); !why.empty()) return notify(why);
    recordOccurrence(true); // O que estava em edição é outro passo.
    select(-1);
    occurrences.bring(id,at);
    recordOccurrence(true);
    workspace.inspectorOpen = true;
    const auto& rows = creatures.listing().at("itens");
    const auto row = std::ranges::find_if(rows,[&](const Json& entry) { return entry.at("id") == id; });
    notify(row->at("estado") == "alterada" ? "Criatura posta. A espécie mudou depois de publicada: publique de novo antes de jogar." :
                                             "Criatura posta na ocorrência. Ajuste o indivíduo no inspetor.");
}

// Leitura do modelo, importação e publicação param a janela até o Python responder.
bool Editor::runSpecies(const Json& job) {
    const auto& op = job.at("op").get_ref<const std::string&>();
    if (op == "import") return request("species",house,creatures.import(job.at("alvo"),job.at("arquivo")));
    if (op == "mesh") return request("species",house,job);
    recordCreature(true);
    if (creatures.dirty() && !request("species",house,creatures.save())) return false;
    if (!request("species",house,creatures.publication())) return false;
    notify("Espécie publicada. Arraste da Biblioteca para a cena de uma ocorrência.");
    return true;
}

void Editor::followCreatures() {
    recordCreature();
    if (creatures.changed()) {
        problems.report("criatura",creatures.problems());
        occurrences.outdate();
    }
    if (const auto id = occurrences.unread(); !id.empty())
        request("species",house,{{"op","open"},{"id",id},{"consulta",true}});
    if (speciesJob.is_null()) {
        auto query = creatures.update(workspace.space == Space::Creatures);
        if (!query.is_null() && query.at("op") == "mesh") speciesJob = std::move(query);
        else if (!query.is_null()) request("species",house,query);
    }
    if (!speciesJob.is_null()) {
        const auto title = describe(speciesJob,creatures.opened());
        // A tarefa aparece antes de a janela parar.
        if (speciesDelay++ < 2) tasks.update({Task::State::Running,"criatura",title,"A janela para até terminar."});
        else {
            speciesDelay = 0;
            const bool done = runSpecies(std::exchange(speciesJob,{}));
            tasks.update({done ? Task::State::Done : Task::State::Failed,"criatura",title,done ? "Pronto." : "Nada mudou. Veja Problemas."});
        }
        return;
    }

    if (nextSpecies.is_null()) return;
    auto open = [&] {
        const Json action = std::exchange(nextSpecies,nullptr);
        askingSpecies = false;
        if (request("species",house,action) && action.contains("path")) creatures.select(action.at("path").get_ref<const std::string&>());
    };
    if (!askingSpecies) {
        if (dragging || ImGui::IsAnyItemActive() || ImGui::IsPopupOpen("",ImGuiPopupFlags_AnyPopup)) return;
        if (!creatures.dirty()) return open();
        askingSpecies = true;
        ImGui::OpenPopup(question);
    }
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos({size.x*.5f,size.y*.5f},ImGuiCond_Appearing,{.5f,.5f});
    ImGui::SetNextWindowSizeConstraints({ui::px(420),0},{FLT_MAX,FLT_MAX});
    if (ImGui::BeginPopupModal(question,nullptr,ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("Há alterações não salvas em %s.",creatures.opened().c_str());
        ui::foot({"Cancelar","Descartar","Salvar"});
        const bool cancel = ui::choice("Cancelar");
        ImGui::SameLine();
        ui::redButton();
        const bool discard = ImGui::Button("Descartar");
        ImGui::PopStyleColor(4);
        ImGui::SameLine();
        const bool write = ui::primary("Salvar");
        if (cancel || discard || write) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        if (discard || (write && request("species",house,creatures.save()))) return open();
        if (cancel || write) nextSpecies = nullptr;
    }
    if (askingSpecies && !ImGui::IsPopupOpen(question)) { // Esc fechou a pergunta.
        askingSpecies = false;
        nextSpecies = nullptr;
    }
}
} // namespace venn
