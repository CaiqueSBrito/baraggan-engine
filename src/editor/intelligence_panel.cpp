#include "intelligence_panel.hpp"
#include "intelligence_text.hpp"
#include "../platform/text_input.hpp"
#include "../ui/editor_ui.hpp"

#include <cfloat>

namespace venn {
using namespace mind;

namespace {
constexpr const char* reviewFirst = "Revise ou descarte o rascunho antes.";
constexpr const char* generating = "Aguarde a geração terminar ou cancele-a.";
}

bool IntelligencePanel::busy() const { return jobUncertain || text(job,"state") == "running"; }

const nlohmann::json& IntelligencePanel::approved() const { return member(shown,individual.empty() ? "base" : "effective"); }

const nlohmann::json& IntelligencePanel::people() const {
    return individuals.is_array() ? individuals : member(scope,"individuals");
}

std::string IntelligencePanel::boundProfile(const std::string& id) const {
    for (const auto& entry : profiles) if (includes(member(entry,"individuals"),Json(id))) return text(entry,"id");
    return {};
}

const std::string& IntelligencePanel::known(const std::string& id, bool line) {
    auto [at,added] = labels.try_emplace(line ? "\n"+id : id);
    if (added && scene) at->second = (*scene)(id,line);
    return at->second;
}

std::string IntelligencePanel::name(const std::string& id, bool line) {
    const auto& given = known(id,line);
    if (given.empty()) return "“"+(line ? id : shortId(id))+"”";
    return line ? "“"+given+"”" : given;
}

std::string IntelligencePanel::cited(std::string message) {
    std::vector<const std::string*> ids;
    for (const auto* list : {&people(),&member(scope,"places")})
        for (const auto& id : *list) if (message.find(text(id)) != message.npos) ids.push_back(&text(id));
    // Um ID pode ser o começo de outro: os longos primeiro.
    std::ranges::sort(ids,std::ranges::greater{},[](const auto* id) { return id->size(); });
    for (const auto* id : ids) {
        const auto shownName = name(*id);
        for (size_t at = 0; (at = message.find(*id,at)) != message.npos; at += shownName.size())
            message.replace(at,id->size(),shownName);
    }
    return message;
}

size_t IntelligencePanel::ignoredRules() const {
    size_t count = 0;
    for (const auto& entry : profiles) count += member(entry,"incomplete").size();
    return count;
}

std::string IntelligencePanel::ignored() const {
    constexpr size_t most = 6;
    std::string listed, idle;
    size_t count = 0;
    for (const auto& entry : profiles) {
        const auto missing = member(entry,"incomplete").size();
        if (!missing || ++count > most) continue;
        const auto& id = text(entry,"id");
        listed += (listed.empty() ? "" : ", ")+id+" ("+counted(missing,"regra","regras")+")";
        if (member(entry,"rules") == missing) idle += " "+id+" não decide nada.";
    }
    if (listed.empty()) return {};
    if (count > most) listed += " e mais "+counted(count-most,"perfil","perfis");
    return "O jogo vai ignorar: "+listed+"."+idle;
}

std::string IntelligencePanel::nameList(const Json& ids, size_t most) {
    std::string result;
    size_t shownCount = 0;
    for (const auto& id : ids) {
        if (shownCount++ == most) return result+" e mais "+std::to_string(ids.size()-most);
        result += (result.empty() ? "" : ", ")+name(text(id));
    }
    return result;
}

void IntelligencePanel::relocate(const std::string& source) {
    labels.clear();
    needList = needState = true;
    if (place == source) return;
    place = source;
    // O serviço é recriado para cada cena: o que estava em curso nele não existe mais.
    pending.clear();
    pendingTrialPoll = quiet = jobUncertain = pollPaused = false;
    trial.clear();
    trialIndividual.clear();
    trialSubject.clear();
    forgetTrial();
    diagnostics = job = plan = review = queued = nullptr;
    sizing = estimate = nullptr;
    sizingDue = false;
    needRoutes = true;
    group = Json::array();
    individuals = shown = draft = nullptr;
    needShow = false;
}

bool IntelligencePanel::cancelInteraction() {
    if (prompt == Prompt::None && !confirmPublication) return false;
    prompt = Prompt::None;
    confirmPublication = false;
    return true;
}

bool IntelligencePanel::stepReady(const char* direction) const {
    const auto& count = member(steps,direction);
    return pending.empty() && queued.is_null() && !busy() && changes.empty() && count.is_number() && count > 0;
}

void IntelligencePanel::step(bool redo) {
    if (!stepReady(redo ? "redo" : "undo")) return;
    queued = redo ? Json{{"op","redo"}} : Json{{"op","undo"}};
    if (!revision.is_null()) queued["revision"] = revision;
}

nlohmann::json IntelligencePanel::dispatch(Json request, bool silent) {
    pending = text(request,"op");
    pendingTrialPoll = pending == "poll" && text(request,"task") == "trial";
    quiet = silent || pending == "poll";
    if (pendingTrialPoll) nextTrialPoll = ImGui::GetTime()+.25;
    else if (pending == "generate" || pending == "cancel" || pending == "poll") nextPoll = ImGui::GetTime()+.25;
    if (!quiet) {
        problem.clear();
        notice.clear();
        if (trialOperation(pending)) trialProblem.clear();
    }
    return request;
}

nlohmann::json IntelligencePanel::poll() {
    if (!pending.empty()) return {};
    const double now = ImGui::GetTime();
    const bool watchTrial = !trial.empty() && now >= nextTrialPoll;
    if (busy() && !pollPaused && now >= nextPoll && (!watchTrial || nextPoll <= nextTrialPoll))
        return dispatch({{"op","poll"}});
    if (watchTrial) return dispatch({{"op","poll"},{"task","trial"}});
    return {};
}

void IntelligencePanel::selectTarget(std::string nextProfile, std::string nextIndividual) {
    if (profile != nextProfile || individual != nextIndividual) {
        if (!profile.empty()) {
            if (changes.empty()) drafts.erase({profile,individual});
            else drafts[{profile,individual}] = std::move(changes);
        }
        changes = Json::array();
        if (auto kept = drafts.extract({nextProfile,nextIndividual})) changes = std::move(kept.mapped());
        generationFields = Json::array();
        permitted = Json::object();
        extraField.clear();
        fresh.clear();
        includeDraft = false;
        shown = draft = plan = nullptr;
    }
    profile = std::move(nextProfile);
    individual = std::move(nextIndividual);
    needShow = !profile.empty();
}

void IntelligencePanel::applyDraft() {
    draft = approved();
    if (!draft.is_object()) return;
    const auto& base = member(shown,"base");
    for (const auto& change : changes) {
        const auto& path = change.at("field");
        const auto& value = change.at("value");
        const auto& category = text(path[0]);
        if (path.size() == 1) {
            draft[category] = value;
            continue;
        }
        const auto& id = text(path[1]);
        const auto& original = member(member(base,category.c_str()),id.c_str());
        if (!value.is_null()) draft[category][id] = value;
        else if (!individual.empty() && !original.is_null()) draft[category][id] = original;
        else if (draft[category].is_object()) draft[category].erase(id);
    }
    touched();
}

// O rascunho é uma cópia inteira da vista; o que o serviço recebe é só a diferença dela para a fonte.
void IntelligencePanel::touched() {
    const auto& source = approved();
    const auto& base = member(shown,"base");
    Json next = Json::array();
    for (const char* category : {"tracos","objetivos","regras"}) {
        const auto &now = member(draft,category), &before = member(source,category), &shared = member(base,category);
        for (auto it = now.begin(); it != now.end(); ++it) {
            if (const auto old = before.find(it.key()); old != before.end() && *old == *it) continue;
            const auto original = shared.find(it.key());
            const bool reverted = !individual.empty() && original != shared.end() && *original == *it;
            next.push_back({{"field",{category,it.key()}},{"value",reverted ? Json(nullptr) : *it}});
        }
        for (auto it = before.begin(); it != before.end(); ++it)
            if (!now.contains(it.key())) next.push_back({{"field",{category,it.key()}},{"value",nullptr}});
    }
    if (const auto& facts = member(draft,"conhecimento"); facts != member(source,"conhecimento"))
        next.push_back({{"field",Json::array({"conhecimento"})},{"value",facts}});
    if (next == changes) return;
    changes = std::move(next);
    plan = nullptr;
}

void IntelligencePanel::loadReview(Json result) {
    if (!member(result,"proposal").is_object()) return;
    stale = false;
    allFields = Json::array();
    for (const auto& change : member(result.at("proposal"),"changes"))
        if (const auto& path = member(change,"field"); path.is_array()) allFields.push_back(path);
    selectedFields = allFields;
    review = std::move(result);
    side = Review;
}

void IntelligencePanel::loadTrial(const Json& request, Json receipt) {
    const auto& op = text(receipt,"op");
    const auto& state = text(receipt,"state");
    if (state == "running") {
        if (trial.empty()) {
            trial = op;
            trialIndividual = text(request,"individual");
            nextTrialPoll = ImGui::GetTime()+.25;
        }
        return;
    }
    trial.clear();
    if (state == "completed") {
        auto report = member(receipt,"report");
        if (op == "simulate" && trialIndividual == trialSubject) {
            forgetTrial();
            trace = member(report,"trace");
            trialNotes = member(report,"notes");
            explain();
        }
        diagnosticTitle = actionName(op);
        diagnostics = Json::object();
        diagnostics["report"] = std::move(report);
    } else if (state == "failed") refuseAction(op,text(receipt,"code"),receipt);
    trialIndividual.clear();
}

void IntelligencePanel::refuseAction(const std::string& op, const std::string& code, const Json& refusal) {
    // A causa só aparece no que é local. Nas rotas valem os códigos: o corpo do provedor nunca chega à tela.
    const bool rehearsal = trialOperation(op);
    const bool local = rehearsal || op == "create" || op == "duplicate" || op == "rename" || op == "delete" || op == "bind" ||
                       op == "edit" || op == "select" || op == "protect" || op == "apply";
    std::string reason = recognized(code);
    if (reason.empty() && local) reason = sentence(text(refusal,"cause"),text(refusal,"fix"));
    if (reason.empty()) reason = recovery(code,op);
    auto message = std::string(actionName(op))+": "+reason;
    if (rehearsal) trialProblem = message;
    if (!rehearsal || side != Trial) problem = std::move(message);
    citing = true;
    applySelection = false;
    if (!rehearsal && (code == "stale_revision" || code == "source_changed")) {
        stale = !review.is_null();
        needList = needState = true;
        plan = nullptr;
        confirmPublication = false;
    }
    if ((op == "generate" || op == "cancel") && busy()) jobUncertain = true;
    if (op == "generate" || op == "cancel" || op == "poll") pollPaused = true;
}

void IntelligencePanel::refuse(std::string message) {
    if (pending.empty()) return;
    const auto op = std::exchange(pending,{});
    if (std::exchange(pendingTrialPoll,false)) return; // Só a consulta falhou: o ensaio segue e é consultado de novo.
    if (op == "estimate") {
        sizingAt = ImGui::GetTime()+2; // A ponte estava ocupada: a consulta se repete sozinha.
        return;
    }
    if (op == "generate") jobUncertain = true;         // O pedido pode ter saído antes de a ponte cair.
    refuseAction(op,message);
}

void IntelligencePanel::reply(const Json& request, Json result) {
    const auto& op = text(request,"op");
    if (op.empty() || pending != op) return;
    pending.clear();
    // O pedido mudou enquanto o custo era calculado: vale a próxima resposta.
    if (op == "estimate") {
        if (!sizing.is_object()) return;
        Json current = request;
        current.update(sizing);
        if (current != request) return;
    }
    const bool trialPoll = std::exchange(pendingTrialPoll,false), silent = std::exchange(quiet,false);
    const bool published = op == "compare" && !request.contains("proposal");
    if (member(result,"ok") == false) {
        const auto& code = text(result,"code");
        if (published && silent) {
            publication = code == "intelligence_not_published" ? Publication::Never : Publication::Unknown;
            return;
        }
        if (trialPoll) {
            trialIndividual.clear();
            return refuseAction(std::exchange(trial,{}),code,result);
        }
        if (op == "estimate") {
            sizingProblem = recovery(code,"plan");
            if (code == "stale_revision" || code == "source_changed") needList = needState = true;
            return;
        }
        return refuseAction(op,code,result);
    }
    if (const auto receipt = result.find("trial"); receipt != result.end()) return loadTrial(request,std::move(*receipt));
    if (const auto count = result.find("history"); count != result.end()) steps = *count;

    if (op == "list") {
        profiles = std::move(result["profiles"]);
        if (result.contains("individuals")) individuals = std::move(result["individuals"]);
        if (result.contains("revision")) revision = std::move(result["revision"]);
        labels.clear();
        const auto current = std::ranges::find_if(profiles,[this](const Json& item) { return text(item,"id") == profile; });
        const auto chosen = current == profiles.end() ? profiles.begin() : current;
        if (chosen == profiles.end()) {
            selectTarget({},{});
            scope = nullptr;
        } else {
            auto next = text(*chosen,"id") == profile && includes(member(*chosen,"individuals"),Json(individual)) ? individual : std::string{};
            selectTarget(text(*chosen,"id"),std::move(next));
        }
    } else if (op == "show") {
        shown = std::move(result);
        scope = member(shown,"scope");
        revision = member(shown,"revision");
        const auto& present = people();
        std::erase_if(group.get_ref<Json::array_t&>(),[&](const Json& id) { return !includes(present,id); });
        if (!includes(present,Json(trialSubject))) {
            trialSubject = !individual.empty() ? individual : text(member(shown,"individuals").empty() ? Json() : shown["individuals"][0]);
            forgetTrial();
        }
        if (const auto& proposal = member(review,"proposal"); !proposal.is_null() && member(proposal,"revision") != revision) stale = true;
        applyDraft();
    } else if (op == "catalog") {
        capabilities = std::move(result["capabilities"]);
    } else if (op == "routes") {
        routes = std::move(result["routes"]);
        if (!routes.empty() && std::ranges::none_of(routes,[this](const Json& item) { return text(item,"id") == route; }))
            route = text(routes[0],"id");
    } else if (op == "estimate") {
        estimate = std::move(result["estimate"]);
    } else if (published) {
        const auto& comparison = member(result,"published");
        publication = member(comparison,"diff").empty() ? Publication::Published : Publication::Changed;
        if (!silent) {
            diagnosticTitle = "Publicado → aprovado";
            diagnostics = std::move(result);
        }
    } else if (op == "select") {
        loadReview(std::move(result));
        if (std::exchange(applySelection,false) && !review.is_null())
            queued = {{"op","apply"},{"proposal",review.at("proposal")}};
    } else if (op == "edit" || op == "bind" || op == "compare") {
        loadReview(std::move(result));
    } else if (op == "apply" || op == "undo" || op == "redo" || op == "protect") {
        if (op == "apply") {
            const auto& proposal = member(review,"proposal");
            notice = "Mudança aprovada. Publique para ela valer no jogo.";
            if (text(proposal,"kind") == "bind") group = Json::array();
            review = nullptr;
            stale = false;
        } else {
            stale = !review.is_null();
            if (op == "undo") notice = "Mudança desfeita.";
            else if (op == "redo") notice = "Mudança refeita.";
            else if (member(request,"enabled") == false && includes(member(result,"protected"),member(request,"field")))
                notice = "A proteção vem da base do perfil. Escolha a vista Base para retirá-la.";
        }
        // O que já foi aprovado sai do rascunho quando `show` o compara com a fonte nova.
        if (op == "protect") needShow = !profile.empty();
        else needList = needState = needHistory = true;
        plan = nullptr;
        confirmPublication = false;
    } else if (op == "create" || op == "duplicate" || op == "rename" || op == "delete") {
        prompt = Prompt::None;
        const auto old = text(request,"profile"), now = text(result,"profile");
        if (op == "rename" || op == "delete") {
            std::map<std::pair<std::string,std::string>,Json> kept;
            if (op == "rename" && old == profile && !changes.empty()) kept[{now,individual}] = std::move(changes);
            for (auto& [target,saved] : drafts)
                if (target.first != old) kept[target] = std::move(saved);
                else if (op == "rename") kept[{now,target.second}] = std::move(saved);
            drafts = std::move(kept);
            if (old == profile) {
                changes = Json::array();
                profile.clear();
            }
        }
        const auto view = op == "rename" ? individual : std::string{};
        if (!now.empty()) selectTarget(now,view);
        else {
            shown = draft = nullptr;
            individual.clear();
        }
        needShow = false; // A lista vem antes e abre o escolhido.
        needList = needState = needHistory = true;
        stale = !review.is_null();
        notice = op == "create" ? "Perfil criado. Acrescente traços, objetivos e regras." : op == "duplicate" ? "Perfil duplicado." :
                 op == "rename" ? "Perfil renomeado." : "Perfil excluído.";
    } else if (op == "plan") {
        plan = std::move(result["plan"]);
    } else if (op == "generate" || op == "poll" || op == "cancel") {
        job = std::move(result["job"]);
        jobUncertain = pollPaused = false;
        const auto& generated = member(job,"result");
        const auto& code = text(generated,"code").empty() ? text(job,"code") : text(generated,"code");
        if (code == "source_changed" || code == "stale_revision") refuseAction(op,code);
        if (text(job,"state") == "completed" && member(generated,"proposal").is_object()) {
            loadReview(generated);
            notice = "Geração concluída. A proposta aguarda sua revisão.";
        }
    } else if (op == "bake") {
        publication = Publication::Published;
        notice = "Inteligência publicada.";
    } else if (op == "check" || op == "validate") {
        const auto& status = text(result,"status");
        notice = op == "validate" ? "Validação concluída: nenhum problema." :
                 status == "absent" ? "Ainda não há pacote publicado." : "O pacote publicado corresponde aos perfis aprovados.";
        diagnosticTitle = actionName(op);
        diagnostics = std::move(result);
    }
}

nlohmann::json IntelligencePanel::profileColumn() {
    Json action;
    ui::title("Perfis");
    const float square = ImGui::GetFrameHeight();
    ImGui::SameLine();
    ImGui::SetCursorPosX(ImGui::GetCursorPosX()+std::max(0.f,ImGui::GetContentRegionAvail().x-square));
    if (ui::choice(ICON_REFRESH_CW "##recarregar",false,{square,0})) needList = needState = needHistory = true;
    ImGui::SetItemTooltip("Recarregar os perfis");

    const bool chosen = !profile.empty();
    const char* wait = busy() ? generating : "";
    const char* missing = *wait ? wait : chosen ? "" : "Escolha um perfil.";
    struct Entry { const char *text, *hint; Prompt prompt; };
    constexpr Entry entries[] = {{"Criar","Criar um perfil vazio",Prompt::Create},{"Duplicar","Copiar o perfil escolhido",Prompt::Duplicate},
                                 {"Renomear","Trocar o nome; os vínculos vão junto",Prompt::Rename},{"Excluir","Excluir o perfil escolhido",Prompt::Delete}};
    const float half = std::floor((ImGui::GetContentRegionAvail().x-ImGui::GetStyle().ItemSpacing.x)*.5f);
    for (int i = 0; i < 4; ++i) {
        const auto& entry = entries[i];
        if (i%2) ImGui::SameLine();
        if (ui::act(entry.text,i ? missing : wait,entry.hint,half)) {
            prompt = entry.prompt;
            typed = prompt == Prompt::Create ? "" : prompt == Prompt::Duplicate ? profile+" 2" : profile;
            focusName = true;
        }
    }

    if (prompt == Prompt::Delete) {
        const auto& linked = member(shown,"individuals");
        if (!linked.empty()) warn("Em uso por "+nameList(linked,4)+". Desvincule na aba Vínculos antes de excluir.");
        else {
            warn("Excluir “"+profile+"”? Desfazer traz o perfil de volta.");
            ui::redButton();
            if (ImGui::Button("Excluir perfil",{half,0})) {
                action = {{"op","delete"},{"profile",profile}};
                if (!revision.is_null()) action["revision"] = revision;
            }
            ImGui::PopStyleColor(4);
            ImGui::SameLine();
        }
        if (ImGui::Button("Cancelar",{half,0})) prompt = Prompt::None;
    } else if (prompt != Prompt::None) {
        const char* label = prompt == Prompt::Create ? "Criar" : prompt == Prompt::Duplicate ? "Duplicar" : "Renomear";
        soft(prompt == Prompt::Create ? "Nome do perfil" : prompt == Prompt::Duplicate ? "Nome da cópia" : "Novo nome");
        if (std::exchange(focusName,false)) ImGui::SetKeyboardFocusHere();
        bool confirm = inputText("##nome_do_perfil","Ex.: Vizinho curioso",typed,-FLT_MIN,ImGuiInputTextFlags_EnterReturnsTrue);
        const bool cancelled = ImGui::IsItemDeactivated() && ImGui::IsKeyPressed(ImGuiKey_Escape,false);
        const auto wanted = trimmed(typed);
        const bool taken = std::ranges::any_of(profiles,[&](const Json& item) { return text(item,"id") == wanted; });
        const bool barred = wanted.find_first_of("/\\") != wanted.npos;
        if (barred) warn("O nome não pode ter barras.");
        else if (taken && (prompt != Prompt::Rename || wanted != profile)) warn("Já existe um perfil com esse nome.");
        const bool valid = !wanted.empty() && !barred && !taken;
        ImGui::PushID("nome");
        ImGui::BeginDisabled(!valid);
        confirm |= ui::primary(label,{half,0});
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Cancelar",{half,0}) || cancelled) prompt = Prompt::None;
        ImGui::PopID();
        if (confirm && valid && prompt != Prompt::None && pending.empty()) {
            if (prompt == Prompt::Create) action = {{"op","create"},{"profile",wanted}};
            else if (prompt == Prompt::Duplicate) action = {{"op","duplicate"},{"profile",profile},{"name",wanted}};
            else action = {{"op","rename"},{"profile",profile},{"name",wanted}};
            if (!revision.is_null()) action["revision"] = revision;
        }
    }

    if (profiles.size() > 12) searchField(profileQuery);
    else profileQuery.clear();
    const float room = ImGui::GetContentRegionAvail().y-footHeight-ImGui::GetStyle().ItemSpacing.y;
    std::string next;
    if (ImGui::BeginChild("##perfis",{0,std::max(ImGui::GetFrameHeight()*3,room)})) {
        for (const auto& entry : profiles) {
            const auto& id = text(entry,"id");
            if (!matches(id,profileQuery)) continue;
            const auto note = counted(member(entry,"individuals").size(),"vinculado","vinculados");
            ImGui::PushID(id.c_str());
            if (ui::row(id.c_str(),id == profile,{.icon = ICON_BRAIN,.note = note.c_str()}) && id != profile) next = id;
            ImGui::SetItemTooltip("%s",id.c_str());
            if (const auto& missing = member(entry,"incomplete"); !missing.empty()) {
                ImGui::Indent(ui::px(21));
                warn((missing.size() == 1 ? "falta " : "faltam ")+counted(missing.size(),"regra","regras"));
                if (ImGui::BeginItemTooltip()) {
                    ImGui::TextUnformatted("Sem destino nem fala, o motor ignora:");
                    for (const auto& rule : missing) ImGui::BulletText("%s",text(rule).c_str());
                    ImGui::EndTooltip();
                }
                ImGui::Unindent(ui::px(21));
            }
            ImGui::PopID();
        }
        if (profiles.is_array() && profiles.empty()) soft("Nenhum perfil.");
    }
    ImGui::EndChild();
    if (!next.empty() && !busy()) {
        prompt = Prompt::None;
        selectTarget(std::move(next),{});
    }

    const float top = ImGui::GetCursorPosY();
    if (auto foot = profileFoot(); !foot.is_null()) action = std::move(foot);
    footHeight = ImGui::GetCursorPosY()-top;
    return action;
}

nlohmann::json IntelligencePanel::profileFoot() {
    Json action;
    ImGui::Separator();
    const float half = std::floor((ImGui::GetContentRegionAvail().x-ImGui::GetStyle().ItemSpacing.x)*.5f);
    for (const bool redo : {false,true}) {
        const bool ready = redo ? canRedo() : canUndo();
        const char* why = ready ? "" : busy() ? generating : !changes.empty() ? reviewFirst : redo ? "Nada a refazer." : "Nada a desfazer.";
        if (redo) ImGui::SameLine();
        if (ui::act(redo ? "Refazer" : "Desfazer",why,redo ? "Refazer a última mudança aprovada" : "Desfazer a última mudança aprovada",half)) step(redo);
    }
    switch (publication) {
    case Publication::Unknown: soft("Estado da publicação não consultado"); break;
    case Publication::Never: soft("Nunca publicado"); break;
    case Publication::Changed: warn("Há mudanças não publicadas"); break;
    case Publication::Published:
        if (const auto count = ignoredRules(); !count) soft("Publicado");
        else {
            warn("Publicado, com "+counted(count,"regra ignorada","regras ignoradas"));
            if (ImGui::BeginItemTooltip()) {
                ImGui::TextUnformatted(ignored().c_str());
                ImGui::EndTooltip();
            }
        }
        break;
    }
    const bool possible = !busy() && profiles.is_array() && !profiles.empty() && publication != Publication::Published;
    if (!confirmPublication) {
        if (button("Publicar",possible)) confirmPublication = true;
        return action;
    }
    soft("O jogo passa a usar os perfis aprovados. Rascunhos e propostas em revisão ficam de fora.");
    if (const auto left = ignored(); !left.empty()) warn(left);
    ImGui::BeginDisabled(!possible);
    if (ui::primary("Publicar agora",{half,0})) {
        confirmPublication = false;
        action = {{"op","bake"}};
        if (!revision.is_null()) action["revision"] = revision;
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Cancelar##publicar",{half,0})) confirmPublication = false;
    return action;
}

nlohmann::json IntelligencePanel::draw(const Area& area, bool available, const Naming& naming, const Standing& stand) {
    if (area.size.x <= 0 || area.size.y <= 0) return {};
    scene = &naming;
    standing = &stand;
    // A cena e os perfis podem ter mudado com a aba fechada.
    const int frame = ImGui::GetFrameCount();
    if (std::exchange(lastFrame,frame) != frame-1) needList = needState = needHistory = needRoutes = true;
    if (std::exchange(citing,false)) {
        problem = cited(std::move(problem));
        trialProblem = cited(std::move(trialProblem));
    }

    const float whole = area.size.x;
    const float spare = std::max(0.f,whole-ui::px(480));
    const float leftWanted = ui::px(247), rightWanted = ui::px(371);
    const float fit = std::min(1.f,spare/(leftWanted+rightWanted));
    const float left = std::floor(std::min(std::max(leftWanted*fit,ui::px(190)),whole*.28f));
    const float right = std::floor(std::min(std::max(rightWanted*fit,ui::px(270)),whole*.38f));

    Json action;
    const auto take = [&action](Json next) { if (action.is_null()) action = std::move(next); };
    ui::panel(area,"##inteligencia",{0,0},skin::center);
    ImGui::BeginDisabled(!available || (!pending.empty() && !quiet));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,{ui::px(10),ui::px(8)});
    constexpr ImGuiChildFlags padded = ImGuiChildFlags_AlwaysUseWindowPadding;

    ImGui::PushStyleColor(ImGuiCol_ChildBg,skin::panel);
    if (ImGui::BeginChild("##coluna_perfis",{left,0},padded)) take(profileColumn());
    ImGui::EndChild();
    ImGui::PopStyleColor();

    ImGui::SameLine(0,1);
    if (ImGui::BeginChild("##coluna_centro",{whole-left-right-2,0},ImGuiChildFlags_None,ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
        const bool editing = draft.is_object();
        const float bar = editing ? ImGui::GetFrameHeight()+ui::px(17) : 0;
        const float least = ui::px(340);
        const float inner = whole-left-right-2;
        if (inner < least) ImGui::SetNextWindowContentSize({least-ui::px(20),0});
        if (ImGui::BeginChild("##perfil",{0,ImGui::GetContentRegionAvail().y-bar},padded,ImGuiWindowFlags_HorizontalScrollbar)) {
            if (!available) warn("O Editor está ocupado com o relevo. A área volta quando ele terminar.");
            if (!problem.empty()) warn(problem);
            if (!notice.empty()) soft(notice);
            if (editing) take(profileForm());
            else if (profiles.is_array() && profiles.empty()) {
                ui::headline(ICON_BRAIN,"Nenhum perfil ainda");
                wrap("Um perfil diz como um personagem decide sozinho o que fazer: para onde vai, o que fala e em que horário.");
                ImGui::BeginDisabled(busy());
                if (ui::primary("Criar o primeiro perfil")) {
                    prompt = Prompt::Create;
                    typed.clear();
                    focusName = true;
                }
                ImGui::EndDisabled();
            } else if (problem.empty()) soft("Carregando...");
            else if (ImGui::Button("Tentar de novo")) needList = needState = needHistory = true;
        }
        ImGui::EndChild();
        if (editing) {
            ImGui::PushStyleColor(ImGuiCol_ChildBg,skin::strip);
            if (ImGui::BeginChild("##rascunho",{0,0},padded,ImGuiWindowFlags_NoScrollbar)) take(draftBar());
            ImGui::EndChild();
            ImGui::PopStyleColor();
        }
    }
    ImGui::EndChild();

    ImGui::SameLine(0,1);
    ImGui::PushStyleColor(ImGuiCol_ChildBg,skin::panel);
    if (ImGui::BeginChild("##coluna_tarefas",{right,0},padded)) take(sideColumn());
    ImGui::EndChild();
    ImGui::PopStyleColor();

    ImGui::PopStyleVar();
    ImGui::EndDisabled();
    ImGui::End();
    scene = nullptr;
    standing = nullptr;

    if (!pending.empty() || !available) {
        if (!action.is_null()) queued = std::move(action); // Clique dado durante uma consulta da própria área.
        return {};
    }
    if (!action.is_null()) return dispatch(std::move(action));
    if (!queued.is_null()) return dispatch(std::exchange(queued,nullptr));
    if (std::exchange(needList,false)) return dispatch({{"op","list"}},true);
    if (std::exchange(needShow,false)) return dispatch({{"op","show"},{"profile",profile},{"individual",subject(individual)}},true);
    if (std::exchange(needCatalog,false)) return dispatch({{"op","catalog"}},true);
    if (std::exchange(needRoutes,false)) return dispatch({{"op","routes"}},true);
    if (std::exchange(needHistory,false)) return dispatch({{"op","history"}},true);
    if (std::exchange(needState,false)) return dispatch({{"op","compare"},{"source","published"}},true);
    if (sizingDue && side == Generate && plan.is_null() && !busy() && ImGui::GetTime() >= sizingAt) {
        sizingDue = false;
        Json request{{"op","estimate"},{"profile",profile}};
        request.update(sizing);
        return dispatch(std::move(request),true);
    }
    return poll();
}

} // namespace venn
