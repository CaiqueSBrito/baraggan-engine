#include "editor.hpp"
#include "../ui/editor_ui.hpp"
#include "../render/renderer.hpp"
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
    else if (op == "house") openHouse(action.at("id").get_ref<const std::string&>());
    else if (op == "play") playOccurrence();
    else request("occurrence",house,action);
}

void Editor::selectLaunch(Launch choice) {
    if (launch == choice) return;
    cancelPlay();
    launch = choice;
}

void Editor::playOccurrence() {
    selectLaunch(Launch::Occurrence);
    if (blockedPlay()) return;
    const std::string id = occurrences.opened();
    const auto& token = occurrences.authorToken();
    if (playIntent && playIntent->id == id && playIntent->token == token &&
        playIntent->source == source && playIntent->house == house && playIntent->revision == revision) return;
    cancelPlay();
    if (!destination.is_null() || closing || quit || command == Command::Quit)
        return notify("Conclua a troca de lugar ou o fechamento antes de jogar.");
    if (const auto why = occurrences.blocked("play",dirty()); !why.empty()) return notify(why);
    Json start = occurrences.operate("play");
    start["phase"] = "start";
    start["token"] = token;
    start["title"] = occurrences.title();
    if (!request("occurrence",house,start)) return;
    const auto& job = *occurrences.playTask();
    if (job.at("state") != "failed")
        playIntent.emplace(PlayIntent{job.at("ticket").get<uint64_t>(),revision,id,source,house,token});
}

void Editor::cancelPlay() {
    if (!playIntent) return;
    const auto ticket = playIntent->ticket;
    playIntent.reset();
    request("occurrence",house,{{"op","play"},{"phase","cancel"},{"ticket",ticket}});
}

void Editor::advancePlay() {
    if (playIntent) {
        const auto& job = *occurrences.playTask();
        const auto& intent = *playIntent;
        if (job.at("ticket") != intent.ticket || job.at("id") != intent.id ||
            job.at("state") == "failed" || job.at("state") == "cancelled")
            playIntent.reset();
        else if (launch != Launch::Occurrence || !destination.is_null() || closing || quit || command == Command::Quit ||
                 intent.source != source || intent.house != house || intent.revision != revision ||
                 intent.id != occurrences.opened() || intent.token != occurrences.authorToken() ||
                 dirty() || occurrences.dirty()) cancelPlay();
        else if (job.at("state") == "ready" && mode == Editing && command == Command::None &&
                 !dragging && !occurrences.interacting() && !lots.interacting() &&
                 !ImGui::IsMouseDown(0) && !ImGui::IsMouseDown(1) && !ImGui::IsMouseDown(2) &&
                 !ImGui::IsDragDropActive() && !ImGui::IsAnyItemActive() &&
                 !ImGui::IsPopupOpen("",ImGuiPopupFlags_AnyPopup)) {
            const auto ticket = intent.ticket;
            playIntent.reset(); // A autorização vale uma vez, mesmo quando a abertura é recusada.
            request("occurrence",house,{{"op","play"},{"phase","launch"},{"ticket",ticket}});
        }
    }
    if (!occurrences.playChanged()) return;
    const auto& job = *occurrences.playTask();
    const auto& phase = job.at("state");
    if (phase == "failed")
        notify("Não foi possível jogar "+job.at("title").get<std::string>()+". Veja Tarefas ou Problemas.");
    else if (phase == "playing" || phase == "cancelled")
        notify(job.at("message").get<std::string>());
}

void Editor::playBanner() {
    if (!playIntent) return;
    const auto& job = *occurrences.playTask();
    if (job.at("failed") == true) return;
    const auto& center = workspace.center;
    const float width = std::min(ui::px(460),center.size.x-ui::px(24));
    if (width < ui::px(160)) return;
    ImGui::SetNextWindowPos({center.at.x+center.size.x*.5f,center.at.y+ui::px(14)},ImGuiCond_Always,{.5f,0});
    ImGui::SetNextWindowSize({width,0});
    ImGui::SetNextWindowBgAlpha(.94f);
    ImGui::PushStyleColor(ImGuiCol_PlotHistogram,ui::accent);
    ImGui::Begin("##abrir jogo",nullptr,ui::fixed);
    ImGui::PushStyleColor(ImGuiCol_Text,ui::accent);
    ImGui::TextWrapped("%s",occurrences.playTaskTitle().c_str());
    ImGui::PopStyleColor();
    if (job.at("state") != "ready")
        ImGui::ProgressBar(-float(ImGui::GetTime()),{-FLT_MIN,ui::px(6)},"");
    const bool cancel = ImGui::Button("Cancelar abertura");
    if (!ImGui::IsPopupOpen("",ImGuiPopupFlags_AnyPopup)) ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
    ImGui::End();
    ImGui::PopStyleColor();
    if (cancel) cancelPlay();
}

void Editor::visit(Json place) {
    cancelPlay();
    if (!destination.is_null()) abandon(); // Vale a última escolha.
    destination = std::move(place);
    arrivalShown = 0;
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
        const bool leavingWorld = worldProject && area();
        const Vantage seen{view.eye+viewOrigin,view.forward};
        // Reabrir mantém o que o autor via; `enter` limpa tudo para um lugar novo.
        const auto chosen = occurrences.opened(), path = occurrences.selection();
        const auto unseen = hidden, fixed = locked;
        Json place = Json::object();
        for (const char* key : {"source","casa","new","empty"}) if (destination.contains(key)) place[key] = destination.at(key);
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
        if (leavingWorld && !area()) worldView = seen;
        view.eye = renderer->initial.eye;
        view.forward = renderer->initial.forward;
        if (worldProject) { // Entrar numa casa a enquadra; sair devolve a câmera do mundo.
            if (!area()) frameHouse(view);
            else if (worldView) {
                view.eye = worldView->eye-viewOrigin;
                view.forward = worldView->forward;
            } else overview(view);
        } else if (area() && !destination.contains("id")) overview(view);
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
    arrivalShown = skin::smoothProgress(arrivalShown,arriving.share,ImGui::GetIO().DeltaTime);
    ImGui::ProgressBar(arrivalShown,{-FLT_MIN,ui::px(6)},"");
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%s · %d%%",arriving.stage.c_str(),int(std::round(arrivalShown*100)));
    ImGui::SameLine(ImGui::GetWindowWidth()-ImGui::GetStyle().WindowPadding.x-ui::buttonWidth("Cancelar"));
    const bool cancel = ImGui::Button("Cancelar");
    if (!ImGui::IsPopupOpen("",ImGuiPopupFlags_AnyPopup)) ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
    ImGui::End();
    ImGui::PopStyleColor();
    if (cancel) abandon();
}

bool Editor::saveAll() {
    leaveNote.clear();
    // Com a prévia do relevo aberta só ele pode ser gravado; o controlador volta à pergunta em seguida.
    if (animationGraph.dirty() && !terrainTool.preview) {
        animationGraph.clearNotice(); // Um aviso antigo não é o motivo desta falha.
        // A Biblioteca pode ter mudado o catálogo com o quadro fora da tela; a leitura mantém o rascunho e,
        // se o projeto já tem o mesmo conteúdo, não sobra nada a aplicar.
        if (!syncAnimationGraph() || (animationGraph.dirty() && !request("animation",house,animationGraph.save()))) {
            leaveNote = "O controlador não foi aplicado e nada mais foi salvo.";
            if (const auto& why = animationGraph.refusal(); !why.empty()) leaveNote += ' '+why;
            return false;
        }
    }
    if (save()) return true;
    leaveNote = "Ainda falta salvar o que está acima. Veja o motivo em Problemas.";
    return false;
}

Editor::Leave Editor::leaveForm(bool scene, bool creature, bool controller, const std::string& detail, const char* confirm) {
    if (ImGui::IsWindowAppearing()) leaveNote.clear();
    const std::pair<bool,const char*> parts[] = {{scene,"na cena"},{occurrences.dirty(),"na ocorrência"},{creature,"na criatura"},
                                                 {controller,"no controlador de animação"}};
    std::string where;
    int left = 0;
    for (const auto& part : parts) left += part.first;
    for (const auto& [pending,name] : parts)
        if (pending) where += std::string(where.empty() ? "" : left == 1 ? " e " : ", ")+name, --left;
    ImGui::PushTextWrapPos(0);
    ImGui::Text("Há alterações não salvas %s.",where.c_str());
    if (!detail.empty()) ImGui::TextDisabled("%s",detail.c_str());
    if (controller) {
        ImGui::Text("Controlador: %s",animationGraph.name().c_str());
        if (animationGraph.shared()) {
            ImGui::TextUnformatted("Salvar muda a animação de todos que o usam:");
            animationGraph.users(actors ? actors->characters() : std::span<const CharacterInfo>{});
        }
    }
    if (!leaveNote.empty()) ImGui::TextColored(ui::warning,"%s",leaveNote.c_str());
    ImGui::PopTextWrapPos();
    ui::foot({"Cancelar","Descartar",confirm});
    auto answer = ui::choice("Cancelar") ? Leave::Cancel : Leave::None;
    ImGui::SameLine();
    ui::redButton();
    if (ImGui::Button("Descartar")) answer = Leave::Discard;
    ImGui::PopStyleColor(4);
    ImGui::SameLine();
    if (ui::primary(confirm)) answer = Leave::Save;
    return answer;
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
    if (!query.is_null()) request("occurrence",house,query); // Sonda apenas; o fim do quadro decide se ainda pode abrir o jogo.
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
        // Com a prévia aberta, `request` recusaria a troca depois da pergunta: a recusa vem antes dela.
        if (terrainTool.preview && !stays) {
            abandon();
            notify("Salve ou cancele o relevo antes de trocar o rascunho ou o lugar.");
            return;
        }
        const bool pendingWork = toProjects
            ? unsaved()
            : ((!stays && dirty()) || (occurrences.dirty() && (!stays || destination.contains("op"))));
        // Quem mexeu em algo depois de aceitar perder as alterações é perguntado de novo.
        if (!pendingWork || consent == revision) return depart(view);
        asking = true;
        ImGui::OpenPopup(question);
    }
    ui::dialogBounds();
    if (ImGui::BeginPopupModal(question,nullptr,ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove)) {
        const auto op = destination.value("op","");
        const bool toProjects = op == "projects", stays = staying();
        const auto detail = stays ? std::string{} : (op == "reopen" ? "Reabrir do disco: " : "Destino: ")+title(destination);
        const auto answer = leaveForm(!stays && dirty(),toProjects && creatures.dirty(),toProjects && animationGraph.dirty(),detail,"Salvar");
        // O destino continua marcado durante a gravação: salvar em outro local não muda para onde se vai.
        const bool done = answer == Leave::Save && (stays ? request("occurrence",house,occurrences.save()) : toProjects ? saveAll() : save());
        if (answer == Leave::Discard) consent = revision;
        if (done || answer == Leave::Discard) {
            ImGui::CloseCurrentPopup();
            asking = false;
            nextOpen = 0;
        } else if (answer == Leave::Cancel || (answer == Leave::Save && !toProjects)) {
            ImGui::CloseCurrentPopup();
            abandon();
        } // A recusa na troca de projeto fica na pergunta, com o motivo.
        ImGui::EndPopup();
    }
    if (asking && !ImGui::IsPopupOpen(question)) abandon(); // Esc fechou a pergunta.
}
} // namespace venn
