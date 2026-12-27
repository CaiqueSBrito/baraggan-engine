#include "editor.hpp"
#include "editor_ui.hpp"
#include "renderer.hpp"
#include <imgui_internal.h>
#include <utility>

namespace venn {
namespace {
constexpr const char* question = "Alterações não salvas";

std::string title(const nlohmann::json& place) {
    if (place.value("op","") == "projects") return "Projetos";
    if (place.contains("new")) return place.at("new").get<std::string>();
    auto name = place.at("source").get<std::string>();
    if (name.ends_with(".json")) name.resize(name.size()-5);
    const auto casa = place.find("casa");
    if (casa == place.end()) return name;
    return name+(casa->is_null() ? ", bairro inteiro" : ", casa "+casa->get<std::string>());
}
} // namespace

void Editor::perform(Json action) {
    if (action.is_null()) return;
    const auto& op = action.at("op").get_ref<const std::string&>();
    if (op == "open" || op == "new") visit(std::move(action));
    else request("occurrence",house,action);
}

void Editor::visit(Json place) {
    if (!destination.is_null()) abandon(); // Vale a última escolha.
    destination = std::move(place);
    consent = 0;
    nextOpen = 0;
}

void Editor::reopen() {
    Json place{{"op","reopen"},{"source",source}};
    if (!district.is_null()) place["casa"] = district.at("open");
    visit(std::move(place));
}

bool Editor::staying() const {
    const auto op = destination.value("op","");
    if (op == "projects") return false;
    if (op == "new") return true; // Ocorrência nova no lugar aberto.
    if (op == "reopen") return false;
    if (destination.contains("new") || destination.at("source") != source) return false;
    if (district.is_null()) return true;
    const auto casa = destination.find("casa");
    return casa != destination.end() && *casa == district.at("open");
}

void Editor::abandon() {
    if (tasks.running("abrir")) {
        tasks.update({Task::State::Done,"abrir","Abrir "+title(destination),"Cancelado."});
        request("stay",house);
    }
    destination = nullptr;
    asking = false;
}

// Vai ao destino. Sem o pacote pronto, só pede de novo mais tarde: o lugar atual segue valendo.
void Editor::depart(View& view) {
    if (destination.value("op","") == "projects") {
        destination = nullptr;
        reopenProjects = true;
        quit = true;
        return;
    }
    const bool stays = staying(), again = destination.value("op","") == "reopen";
    if (!stays) {
        // Reabrir mantém o que o autor via; `enter` limpa tudo para um lugar novo.
        const auto chosen = occurrences.opened(), path = occurrences.selection();
        const auto unseen = hidden, fixed = locked;
        Json place = Json::object();
        for (const char* key : {"source","casa","new"}) if (destination.contains(key)) place[key] = destination.at(key);
        const auto name = title(place);
        const bool waited = tasks.running("abrir");
        if (!request("open",house,place)) {
            if (waited) tasks.update({Task::State::Failed,"abrir","Abrir "+name,"Não foi possível abrir. Veja Problemas."});
            destination = nullptr;
            return;
        }
        if (!opened) {
            // O arquivo novo já existe; daqui em diante é um lugar como os outros.
            if (place.contains("new")) destination = {{"source",place.at("new").get<std::string>()+".json"}};
            tasks.update({Task::State::Running,"abrir","Abrindo "+title(destination),
                          arriving.stage+", "+std::to_string(arriving.percent())+"%. O lugar atual continua aberto."});
            return;
        }
        if (waited) tasks.update({Task::State::Done,"abrir","Abrir "+name,"Aberto."});
        occurrences.reset();
        if (again) {
            destination = nullptr;
            hidden = unseen;
            locked = fixed;
            applyHidden();
            // A lista em memória é a de antes: o manifesto também pode ter mudado no disco.
            if (!chosen.empty() && request("occurrence",house,{{"op","list"}})) perform(occurrences.choose(chosen));
            occurrences.select(path);
            notify("Lugar lido de novo do disco.");
            return;
        }
        view.eye = renderer->initial.eye;
        view.forward = renderer->initial.forward;
        if (area() && !destination.contains("id")) overview(view);
    }
    const Json target = std::exchange(destination,nullptr);
    const auto id = target.find("id");
    if (stays && (id != target.end() || target.contains("op")) && occurrences.dirty()) occurrences.reset();
    if (target.value("op","") == "new") occurrences.create(camera(view));
    else if (id != target.end()) {
        occurrences.choose(id->get<std::string>());
        if (!stays) occurrences.begin(view.eye,view.forward);
    }
}

// Aviso sobre a área central, em qualquer aba, enquanto o próximo lugar é gerado.
void Editor::arrivalBanner() {
    if (!tasks.running("abrir") || destination.is_null()) return;
    const auto& center = workspace.center;
    const float width = std::min(ui::px(460),center.size.x-ui::px(24));
    if (width < ui::px(160)) return;
    ImGui::SetNextWindowPos({center.at.x+center.size.x*.5f,center.at.y+ui::px(14)},ImGuiCond_Always,{.5f,0});
    ImGui::SetNextWindowSize({width,0});
    ImGui::SetNextWindowBgAlpha(.94f);
    ImGui::PushStyleColor(ImGuiCol_PlotHistogram,ui::accent);
    ImGui::Begin("##chegada",nullptr,ui::fixed);
    ImGui::TextColored(ui::accent,"Abrindo %s",title(destination).c_str());
    ImGui::ProgressBar(arriving.share,{-FLT_MIN,ui::px(6)},"");
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%s · %d%%",arriving.stage.c_str(),arriving.percent());
    ImGui::SameLine(ImGui::GetWindowWidth()-ImGui::GetStyle().WindowPadding.x-ui::buttonWidth("Cancelar"));
    const bool cancel = ImGui::Button("Cancelar");
    if (!ImGui::IsPopupOpen("",ImGuiPopupFlags_AnyPopup)) ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
    ImGui::End();
    ImGui::PopStyleColor();
    if (cancel) abandon();
}

void Editor::switching(View& view) {
    // Escolher no painel ou no marcador solta o que estava escolhido na cena; o contrário acontece em `select`.
    if (!occurrences.selection().empty() && (selected >= 0 || !element.empty() || surface.layer >= 0 || decal >= 0)) {
        const auto path = occurrences.selection();
        select(-1);
        occurrences.select(path);
    }
    const auto query = occurrences.update(camera(view),dirty());
    recordOccurrence();
    if (!query.is_null()) request("occurrence",house,query);
    if (occurrences.changed()) {
        problems.report("ocorrência",occurrences.problems());
        for (auto& task : occurrences.tasks()) tasks.update(std::move(task));
    }
    if (destination.is_null()) return;

    if (!asking) {
        if (ImGui::GetTime() < nextOpen || dragging || occurrences.interacting() || ImGui::IsAnyItemActive() ||
            ImGui::IsPopupOpen("",ImGuiPopupFlags_AnyPopup)) return;
        nextOpen = ImGui::GetTime()+.5;
        const bool toProjects = destination.value("op","") == "projects";
        recordStudio();
        recordOccurrence(true);
        if (toProjects) recordCreature(true);
        const bool stays = staying();
        const bool pendingWork = toProjects
            ? modified()
            : ((!stays && dirty()) || (occurrences.dirty() && (!stays || destination.contains("op"))));
        // Quem mexeu em algo depois de aceitar perder as alterações é perguntado de novo.
        if (!pendingWork || consent == revision) return depart(view);
        asking = true;
        ImGui::OpenPopup(question);
    }
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos({size.x*.5f,size.y*.5f},ImGuiCond_Appearing,{.5f,.5f});
    ImGui::SetNextWindowSizeConstraints({ui::px(420),0},{FLT_MAX,FLT_MAX});
    if (ImGui::BeginPopupModal(question,nullptr,ImGuiWindowFlags_AlwaysAutoResize)) {
        const bool toProjects = destination.value("op","") == "projects";
        const bool stays = staying(), scene = !stays && dirty(), creature = toProjects && creatures.dirty();
        std::string where;
        int left = int(scene)+int(occurrences.dirty())+int(creature);
        for (const auto& [unsaved,name] : {std::pair{scene,"na cena"},{occurrences.dirty(),"na ocorrência"},{creature,"na criatura"}})
            if (unsaved) where += std::string(where.empty() ? "" : left == 1 ? " e " : ", ")+name, --left;
        ImGui::Text("Há alterações não salvas %s.",where.c_str());
        if (!stays) ImGui::TextDisabled(destination.value("op","") == "reopen" ? "Reabrir do disco: %s" : "Destino: %s",
                                        title(destination).c_str());
        ui::foot({"Cancelar","Descartar","Salvar"});
        if (ui::choice("Cancelar")) {
            ImGui::CloseCurrentPopup();
            abandon();
        }
        ImGui::SameLine();
        ui::redButton();
        const bool discard = ImGui::Button("Descartar");
        ImGui::PopStyleColor(4);
        if (discard) {
            ImGui::CloseCurrentPopup();
            consent = revision;
            asking = false;
            nextOpen = 0;
        }
        ImGui::SameLine();
        const bool write = ui::primary("Salvar");
        if (write) {
            ImGui::CloseCurrentPopup();
            // O destino continua marcado durante a gravação: salvar em outro local não muda para onde se vai.
            if (stays ? request("occurrence",house,occurrences.save()) : save()) {
                asking = false;
                nextOpen = 0;
            } else abandon();
        }
        ImGui::EndPopup();
    }
    if (asking && !ImGui::IsPopupOpen(question)) abandon(); // Esc fechou a pergunta.
}
} // namespace venn
