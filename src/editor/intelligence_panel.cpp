#include "intelligence_panel.hpp"
#include "../platform/text_input.hpp"
#include "../ui/editor_ui.hpp"

#include <algorithm>
#include <array>
#include <cfloat>
#include <string_view>
#include <utility>

namespace venn {
namespace {
using Json = nlohmann::json;

const Json& member(const Json& object, const char* key) {
    static const Json missing;
    const auto it = object.find(key);
    return it == object.end() ? missing : *it;
}

const std::string& text(const Json& value) {
    static const std::string empty;
    return value.is_string() ? value.get_ref<const std::string&>() : empty;
}

const std::string& text(const Json& object, const char* key) { return text(member(object,key)); }

Json subject(const std::string& id) { return id.empty() ? Json(nullptr) : Json(id); }

bool includes(const Json& list, const Json& item) {
    return list.is_array() && std::ranges::find(list,item) != list.end();
}

void wrap(const std::string& line) {
    ImGui::PushTextWrapPos();
    ImGui::TextUnformatted(line.c_str());
    ImGui::PopTextWrapPos();
}

void namedText(const char* label, const std::string& value) {
    if (value.empty()) return;
    ui::group(label);
    wrap(value);
}

bool detail(const char* title, bool open = false) {
    return ImGui::CollapsingHeader(title,open ? ImGuiTreeNodeFlags_DefaultOpen : ImGuiTreeNodeFlags_None);
}

void valueTree(const char* label, const Json& value) {
    if (value.is_structured() && !value.empty()) {
        ImGui::PushID(label);
        if (ImGui::TreeNodeEx("##valor",ImGuiTreeNodeFlags_SpanAvailWidth,"%s",label)) {
            if (value.is_array()) {
                std::size_t index = 0;
                for (const auto& item : value) valueTree(std::to_string(++index).c_str(),item);
            } else {
                for (auto it = value.begin(); it != value.end(); ++it) valueTree(it.key().c_str(),*it);
            }
            ImGui::TreePop();
        }
        ImGui::PopID();
    } else {
        wrap(std::string(label) + ": " + value.dump());
    }
}

void namedValue(const Json& object, const char* key, const char* label) {
    if (const auto it = object.find(key); it != object.end()) valueTree(label,*it);
}

std::string pathLabel(const Json& field) {
    std::string label;
    for (const auto& part : field) {
        if (!label.empty()) label += " / ";
        label += text(part);
    }
    return label;
}

bool stringArray(const Json& value) {
    return value.is_array() && std::ranges::all_of(value,[](const Json& item) {
        return item.is_string() && !text(item).empty();
    });
}

bool readPath(const std::string& input, Json& path, std::string& problem) {
    path = Json::parse(input,nullptr,false);
    if (stringArray(path) && !path.empty()) return true;
    problem = "Caminho inválido. Use um vetor JSON de segmentos, por exemplo [\"regras\",\"id\"].";
    return false;
}

bool button(const char* title, bool available = true, bool main = false) {
    ImGui::BeginDisabled(!available);
    const bool pressed = main ? ui::primary(title,{-1.f,0.f}) : ImGui::Button(title,{-1.f,0.f});
    ImGui::EndDisabled();
    return pressed;
}

// O rótulo completo continua consultável quando o seletor for estreito.
bool option(const char* label, bool selected) {
    const bool pressed = ImGui::Selectable(label,selected);
    if (selected) ImGui::SetItemDefaultFocus();
    ImGui::SetItemTooltip("%s",label);
    return pressed;
}

bool pickId(const char* title, const Json& entries, std::string& id, const char* none,
            const char* key = nullptr, bool focus = false) {
    ui::group(title);
    if (!id.empty()) wrap(id);
    ImGui::PushID(title);
    if (focus) ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(-FLT_MIN);
    bool changed = false;
    if (ImGui::BeginCombo("##id",id.empty() ? none : id.c_str())) {
        if (!key && option(none,id.empty()) && !id.empty()) {
            id.clear();
            changed = true;
        }
        for (const auto& entry : entries) {
            const auto& choice = key ? text(entry,key) : text(entry);
            if (!choice.empty() && option(choice.c_str(),choice == id) && choice != id) {
                id = choice;
                changed = true;
            }
        }
        ImGui::EndCombo();
    }
    ImGui::PopID();
    return changed;
}

std::string_view bindingOf(const Json& profiles, const std::string& id) {
    for (const auto& profile : profiles)
        if (std::ranges::any_of(member(profile,"individuals"),[&id](const Json& item) { return text(item) == id; }))
            return text(profile,"id");
    return {};
}

const char* actionName(std::string_view op) {
    if (op == "list" || op == "show" || op == "catalog") return "Consultar biblioteca";
    if (op == "bind") return "Revisar vínculo";
    if (op == "edit") return "Revisar edição";
    if (op == "protect") return "Alterar proteção";
    if (op == "select") return "Revisar seleção";
    if (op == "compare") return "Comparar proposta";
    if (op == "validate") return "Validar";
    if (op == "apply") return "Aprovar e aplicar";
    if (op == "history") return "Consultar histórico";
    if (op == "undo") return "Desfazer";
    if (op == "redo") return "Refazer";
    if (op == "check") return "Conferir pacote";
    if (op == "bake") return "Publicar fontes aprovadas";
    if (op == "plan") return "Preparar envio";
    if (op == "generate") return "Confirmar envio";
    if (op == "cancel") return "Cancelar geração";
    if (op == "poll") return "Consultar geração";
    if (op == "simulate") return "Ensaiar";
    if (op == "explain") return "Explicar trilha";
    if (op == "replay") return "Reproduzir trilha";
    if (op == "bench") return "Medir escala em CPU";
    return "Inteligência";
}

bool trialOperation(std::string_view op) {
    return op == "simulate" || op == "explain" || op == "replay" || op == "bench";
}

const char* recovery(std::string_view code, std::string_view op = {}) {
    if (code == "stale_revision" || code == "source_changed") return "A fonte, as proteções ou a cena mudaram. Recarregue a biblioteca e gere outra prévia.";
    if (code == "no_changes") return "Nenhuma alteração para aplicar. Revise o campo e o valor.";
    if (code == "empty_history") return "Não há alteração nessa direção. Consulte o histórico.";
    if (code == "confirmation_invalid" || code == "lot_consumed") return "O plano não pode ser confirmado. Prepare outro plano; o envio não será repetido automaticamente.";
    if (code == "budget_exhausted") return "O teto não cobre outra tentativa. Revise o escopo e a reserva antes de preparar outro envio.";
    if (code == "tariff_invalid") return "A tarifa não está vigente. Confira a configuração da rota antes de planejar.";
    if (code == "credential_missing") return "A rota não está disponível na sessão. Confira a configuração autorizada antes de tentar.";
    if (code == "provider_output_invalid" || code == "provider_contract" || code == "provider_incomplete" || code == "provider_refused")
        return "A geração não entregou uma proposta válida. Revise a descrição e os limites antes de preparar outro envio.";
    if (code == "provider_transport") return "Não foi possível concluir a geração. Confira o estado do lote antes de planejar outro envio.";
    if (code == "intelligence_profile_not_found" || code == "intelligence_individual_not_bound") return "O perfil ou vínculo não está disponível. Recarregue a biblioteca e escolha um ID válido.";
    if (code == "intelligence_not_published") return "Não há pacote cognitivo publicado para usar como referência.";
    if (code == "intelligence_trial_cancelled") return "O diagnóstico foi cancelado.";
    if (op == "plan") return "Plano recusado. Confira a rota, o teto, os campos, as proteções e os IDs permitidos.";
    if (op == "bind") return "Vínculo recusado. Confira se o indivíduo e os IDs usados pelo perfil existem na cena.";
    if (op == "protect" || op == "edit" || op == "select") return "Alteração recusada. Confira o caminho do campo, o escopo e a revisão.";
    if (trialOperation(op)) {
        if (code == "bridge_unavailable") return "A ponte do Editor está ocupada ou indisponível. Nenhum diagnóstico foi reenviado.";
        return "Diagnóstico recusado. Confira o indivíduo, o cenário local e a origem da trilha.";
    }
    if (op == "check" || op == "bake") return "Pacote não confirmado. Confira a fonte aprovada e repita a validação antes de publicar.";
    return "Operação recusada. Confira a seleção, a revisão e os limites da ação antes de tentar novamente.";
}

const char* jobState(std::string_view state) {
    if (state == "running") return "Geração em andamento; nenhuma proposta foi aplicada.";
    if (state == "completed") return "Geração concluída; confira o resultado antes de aplicar.";
    if (state == "cancelled") return "Geração cancelada. Cancelar não garante estorno de um envio já feito.";
    if (state == "failed") return "Geração não concluída.";
    return "";
}
} // namespace

void IntelligencePanel::reset() { *this = IntelligencePanel{}; }

bool IntelligencePanel::busy() const { return jobUncertain || text(job,"state") == "running"; }

Json IntelligencePanel::dispatch(Json request) {
    pending = text(request,"op");
    pendingTrialPoll = pending == "poll" && text(request,"task") == "trial";
    if (pendingTrialPoll) nextTrialPoll = ImGui::GetTime() + .25;
    else if (pending == "generate" || pending == "cancel" || pending == "poll")
        nextPoll = ImGui::GetTime() + .25;
    if (pending != "poll") problem.clear();
    return request;
}

void IntelligencePanel::selectTarget(std::string nextProfile, std::string nextIndividual) {
    if (profile != nextProfile || individual != nextIndividual) {
        fieldPath.clear();
        fieldValue.clear();
        editingPath = nullptr;
        changes = Json::array();
        generationFields = Json::array();
        extraField.clear();
        includeDraft = false;
        plan = nullptr;
        confirmPublication = false;
    }
    profile = std::move(nextProfile);
    individual = std::move(nextIndividual);
    shown = nullptr;
    fields.clear();
    needShow = !profile.empty();
}

void IntelligencePanel::loadFields() {
    fields.clear();
    const auto& effective = individual.empty() ? member(shown,"base") : member(shown,"effective");
    const auto add = [this](Json path) {
        auto label = pathLabel(path);
        fields.push_back({std::move(path),std::move(label)});
    };
    for (const char* category : {"tracos", "objetivos", "regras"}) {
        const auto& entries = member(effective,category);
        for (auto it = entries.begin(); it != entries.end(); ++it) {
            add(Json::array({category,it.key()}));
            if (std::string_view(category) == "regras") {
                for (const char* key : {"acao", "objetivo", "prioridade", "condicoes", "efeitos", "fatores", "execucao"})
                    if (it->contains(key)) add(Json::array({category,it.key(),key}));
            }
        }
    }
    if (effective.contains("conhecimento")) add(Json::array({"conhecimento"}));
}

void IntelligencePanel::loadReview(Json result) {
    if (!member(result,"proposal").is_object()) return;
    stale = false;
    allFields = Json::array();
    for (const auto& change : member(result.at("proposal"),"changes")) {
        if (const auto& field = member(change,"field"); field.is_array()) allFields.push_back(field);
    }
    selectedFields = allFields;
    review = std::move(result);
    reviewFocus = true;
}

void IntelligencePanel::loadTrial(const Json& request, Json receipt) {
    trialPollBlocked = false;
    const auto& op = text(receipt,"op");
    const auto& state = text(receipt,"state");
    if (state == "running") {
        if (trial.empty()) {
            trial = op;
            trialIndividual = text(request,"individual");
            nextTrialPoll = ImGui::GetTime() + .25;
        }
        return;
    }

    trial.clear();
    if (state == "completed") {
        auto& report = receipt.at("report");
        if (op == "simulate" && trialIndividual == trialSubject) trace = member(report,"trace");
        diagnosticTitle = actionName(op);
        diagnostics = Json::object();
        diagnostics["report"] = std::move(report);
    } else if (state == "failed") {
        refuseAction(op,text(receipt,"code"));
    }
    trialIndividual.clear();
}

void IntelligencePanel::refuseAction(const std::string& op, const std::string& code) {
    // Consumimos códigos públicos. Exceção, corpo do provedor e payload nunca viram texto do painel.
    problem = std::string(actionName(op)) + ": " + recovery(code,op);
    if (!trialOperation(op) && (code == "stale_revision" || code == "source_changed")) {
        stale = !review.is_null();
        sourceStale = true;
        plan = nullptr;
        confirmPublication = false;
    }
    if ((op == "generate" || op == "cancel") && busy()) jobUncertain = true;
    if (op == "generate" || op == "cancel" || op == "poll") pollPaused = true;
}

void IntelligencePanel::refuse(std::string message) {
    if (pending.empty()) return;
    if (std::exchange(pendingTrialPoll,false)) {
        pending.clear();
        trialPollBlocked = true;
        return;
    }
    refuseAction(std::exchange(pending,{}),message);
}

void IntelligencePanel::reply(const Json& request, Json result) {
    const auto& op = text(request,"op");
    if (op.empty() || pending != op) return;
    pending.clear();
    const bool trialPoll = std::exchange(pendingTrialPoll,false);
    if (member(result,"ok") == false) {
        const auto& code = text(result,"code");
        if (trialPoll) {
            trialPollBlocked = false;
            trialIndividual.clear();
            refuseAction(std::exchange(trial,{}),code);
        } else refuseAction(op,code);
        return;
    }
    if (op != "poll") problem.clear();
    if (auto receipt = result.find("trial"); receipt != result.end()) {
        loadTrial(request,std::move(*receipt));
        return;
    }
    if (op == "list") {
        profiles = std::move(result["profiles"]);
        const auto current = std::ranges::find_if(profiles,[this](const Json& item) { return text(item,"id") == profile; });
        const auto chosen = current == profiles.end() ? profiles.begin() : current;
        if (chosen == profiles.end()) {
            selectTarget({},{});
            scope = nullptr;
            canPublish = false;
            confirmPublication = false;
        } else {
            auto next = includes(member(*chosen,"individuals"),individual) ? individual : std::string{};
            selectTarget(text(*chosen,"id"),std::move(next));
        }
    } else if (op == "show") {
        shown = std::move(result);
        scope = member(shown,"scope");
        sourceStale = false;
        const auto& subjects = member(scope,"individuals");
        if (!includes(subjects,bindingSubject)) bindingSubject = individual;
        std::erase_if(bindingGroup,[&subjects](const std::string& id) {
            return std::ranges::none_of(subjects,[&id](const Json& item) { return text(item) == id; });
        });
        if (!includes(subjects,trialSubject)) {
            trialSubject = individual;
            trace = nullptr;
        }
        const auto& published = member(shown,"publication");
        canPublish = member(published,"available") == true;
        if (published.contains("status")) publication = published;
        const auto& envelope = member(review,"proposal");
        if (!envelope.is_null() && member(envelope,"revision") != member(shown,"revision")) stale = true;
        loadFields();
    } else if (op == "catalog") {
        capabilities = std::move(result["capabilities"]);
    } else if (op == "compare" && !request.contains("proposal")) {
        diagnosticTitle = "Pacote publicado → fonte aprovada";
        if (result.contains("publication")) publication = result.at("publication");
        diagnostics = std::move(result);
    } else if (op == "edit" || op == "bind" || op == "select" || op == "compare") {
        loadReview(std::move(result));
    } else if (op == "apply" || op == "undo" || op == "redo" || op == "protect") {
        if (op == "apply") {
            notice = member(result,"diff").empty()
                ? "Nenhuma alteração gravada nas fontes aprovadas."
                : "Proposta aplicada às fontes aprovadas. O pacote não foi publicado.";
            const auto& envelope = review.at("proposal");
            if (text(envelope,"profile") == profile && member(envelope,"individual") == subject(individual)) {
                const auto& applied = member(envelope,"changes");
                for (auto it = changes.begin(); it != changes.end();) {
                    if (includes(applied,*it)) it = changes.erase(it);
                    else ++it;
                }
            }
            review = nullptr;
            selectedFields = allFields = nullptr;
            stale = false;
        } else {
            stale = !review.is_null();
            notice = std::string(actionName(op)) + ": recibo recebido; recarregando a fonte.";
        }
        if (result.contains("history")) history = std::move(result.at("history"));
        if (op == "protect") needShow = !profile.empty();
        else needList = true;
        plan = nullptr;
        confirmPublication = false;
    } else if (op == "history") {
        history = std::move(result["history"]);
    } else if (op == "plan") {
        plan = std::move(result["plan"]);
    } else if (op == "generate" || op == "poll" || op == "cancel") {
        job = std::move(result["job"]);
        jobUncertain = pollPaused = false;
        const auto& state = text(job,"state");
        const auto& generated = member(job,"result");
        const auto& code = text(generated,"code").empty() ? text(job,"code") : text(generated,"code");
        if (code == "source_changed" || code == "stale_revision") refuseAction(op,code);
        if (state == "completed") {
            if (member(generated,"proposal").is_object()) {
                loadReview(generated);
                notice = "Geração concluída. A proposta aguarda sua revisão.";
            }
        }
    } else if (trialOperation(op) || op == "check" || op == "validate" || op == "bake") {
        diagnosticTitle = actionName(op);
        if (op == "validate") notice = "Validação concluída. Consulte o recibo em Diagnóstico.";
        if (op == "simulate") trace = member(member(result,"report"),"trace");
        if (result.contains("publication")) publication = result.at("publication");
        diagnostics = std::move(result);
    }
}

Json IntelligencePanel::libraryForm() {
    if (profiles.is_null() || profiles.empty()) {
        wrap(profiles.is_null() ? "Biblioteca ainda não carregada." : "Nenhum perfil cognitivo na biblioteca.");
        return {};
    }
    auto nextProfile = profile;
    auto nextIndividual = individual;
    ImGui::BeginDisabled(busy());
    const bool focus = focusProfile && pending.empty() && !busy();
    const bool profileChanged = pickId("Perfil",profiles,nextProfile,"Escolha um perfil","id",focus);
    if (focus) focusProfile = false;
    const bool individualChanged = pickId("Vista do perfil",member(shown,"individuals"),nextIndividual,"Base do perfil");
    ImGui::EndDisabled();
    if (profileChanged || individualChanged) {
        selectTarget(std::move(nextProfile),profileChanged ? std::string{} : std::move(nextIndividual));
        if (needShow) {
            needShow = false;
            return {{"op","show"},{"profile",profile},{"individual",subject(individual)}};
        }
    }
    if (shown.is_null()) return {};

    namedText("Revisão da autoria",text(shown,"revision"));
    wrap(individual.empty() ? "Editando a base compartilhada." : "Editando o ajuste de " + individual + " no perfil " + profile + ".");
    if (detail("Base, ajuste e referências")) {
        namedValue(shown,"base","Base aprovada");
        namedValue(shown,"adjustment","Ajuste aprovado");
        namedValue(shown,"effective","Perfil efetivo aprovado");
        namedValue(shown,"voices","Vozes vinculadas");
        namedValue(shown,"references","IDs referenciados");
        namedValue(shown,"protected","Caminhos protegidos");
    }

    const bool ready = !sourceStale && !busy();
    const auto& revision = member(shown,"revision");
    if (detail("Vínculo por indivíduo")) {
        pickId("Indivíduo do projeto",member(scope,"individuals"),bindingSubject,"Escolha um indivíduo");
        if (!bindingSubject.empty()) {
            const auto bound = bindingOf(profiles,bindingSubject);
            wrap(bound.empty() ? "Indivíduo sem perfil vinculado." : "Perfil vinculado: " + std::string(bound));
            if (button("Prévia de vincular ao perfil selecionado",ready && bound != profile))
                return {{"op","bind"},{"profile",profile},{"individual",bindingSubject},{"revision",revision}};
            if (button("Prévia de desvincular",ready && !bound.empty()))
                return {{"op","bind"},{"profile",nullptr},{"individual",bindingSubject},{"revision",revision}};
        }
    }
    if (detail("Vínculo em grupo")) {
        const auto& subjects = member(scope,"individuals");
        if (subjects.empty()) wrap("Nenhum indivíduo no escopo desta cena.");
        else wrap("Marque para incluir no grupo e desmarque para remover. A prévia reúne todos os IDs selecionados.");

        bool canBind = false, canUnbind = false;
        for (const auto& entry : subjects) {
            const auto& id = text(entry);
            const auto bound = bindingOf(profiles,id);
            const auto selected = std::ranges::find(bindingGroup,id);
            bool included = selected != bindingGroup.end();
            ImGui::PushID(id.c_str());
            wrap(id);
            wrap(bound.empty() ? "Sem perfil vinculado." : "Perfil vinculado: " + std::string(bound));
            if (ImGui::Checkbox("Incluir no grupo",&included)) {
                if (included) bindingGroup.push_back(id);
                else bindingGroup.erase(selected);
            }
            ImGui::PopID();
            if (included) {
                canBind |= bound != profile;
                canUnbind |= !bound.empty();
            }
        }
        wrap("Selecionados: " + std::to_string(bindingGroup.size()));
        if (button("Limpar grupo",!bindingGroup.empty())) bindingGroup.clear();
        if (button("Prévia de vincular grupo",ready && !bindingGroup.empty() && canBind))
            return {{"op","bind"},{"profile",profile},{"individuals",bindingGroup},{"revision",revision}};
        if (button("Prévia de desvincular grupo",ready && !bindingGroup.empty() && canUnbind))
            return {{"op","bind"},{"profile",nullptr},{"individuals",bindingGroup},{"revision",revision}};
    }

    if (!detail("Editar campos",true)) return {};
    if (!ready) wrap("Edição indisponível durante a geração ou até recarregar a fonte.");
    if (sourceStale) wrap("Recarregue a biblioteca para trabalhar na revisão atual.");
    ui::group("Campo existente");
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::BeginCombo("##campo_existente","Escolher traço, objetivo, regra ou conhecimento")) {
        for (const auto& field : fields) {
            if (option(field.label.c_str(),editingPath == field.path)) {
                editingPath = field.path;
                fieldPath = field.path.dump();
                const Json* current = &shown.at(individual.empty() ? "base" : "effective");
                for (const auto& part : field.path) current = &current->at(text(part));
                const auto existing = std::ranges::find_if(changes,[&](const Json& change) { return change.at("field") == field.path; });
                fieldValue = (existing == changes.end() ? *current : existing->at("value")).dump();
            }
        }
        ImGui::EndCombo();
    }
    ui::group("Caminho JSON (editar ou inserir)");
    if (inputText("##caminho","[\"regras\",\"id\"] para editar a regra inteira",fieldPath))
        editingPath = Json::parse(fieldPath,nullptr,false);
    ui::group("Valor JSON");
    inputText("##valor","Número, texto entre aspas, booleano, lista ou objeto",fieldValue);
    if (button("Guardar campo no rascunho",ready && !fieldPath.empty())) {
        Json path;
        if (!readPath(fieldPath,path,problem)) return {};
        Json value = Json::parse(fieldValue,nullptr,false);
        if (value.is_discarded()) {
            problem = "Valor JSON inválido. Use aspas duplas para texto e confira vírgulas e delimitadores.";
            return {};
        }
        const auto found = std::ranges::find_if(changes,[&](const Json& change) { return change.at("field") == path; });
        Json change{{"field",std::move(path)},{"value",std::move(value)}};
        if (found == changes.end()) changes.push_back(std::move(change));
        else *found = std::move(change);
        problem.clear();
        plan = nullptr;
    }
    if (stringArray(editingPath) && !editingPath.empty()) {
        const bool protectedHere = includes(member(shown,"protected"),editingPath);
        wrap(protectedHere ? "Este caminho tem proteção explícita." : "Sem proteção explícita neste caminho; confira os ramos protegidos na fonte.");
        if (button(protectedHere ? "Desproteger campo" : "Proteger campo",ready && !revision.is_null()))
            return {{"op","protect"},{"profile",profile},{"individual",subject(individual)},{"field",editingPath},
                    {"enabled",!protectedHere},{"revision",revision}};
    }
    if (changes.empty()) wrap("Rascunho vazio. A edição só entra na fonte depois da revisão e aprovação.");
    else {
        ui::group("Rascunho local");
        for (std::size_t i = 0; i < changes.size();) {
            auto& change = changes[i];
            const auto key = change.at("field").dump();
            ImGui::PushID(key.c_str());
            valueTree(pathLabel(change.at("field")).c_str(),change.at("value"));
            const bool remove = button("Remover do rascunho",!busy());
            ImGui::PopID();
            if (remove) {
                changes.erase(changes.begin() + static_cast<Json::difference_type>(i));
                plan = nullptr;
            } else ++i;
        }
        if (button("Revisar edição",ready,true))
            return {{"op","edit"},{"profile",profile},{"individual",subject(individual)},
                    {"changes",changes},{"revision",revision}};
    }
    return {};
}

Json IntelligencePanel::reviewForm() {
    if (review.is_null()) {
        wrap("Nenhuma proposta em revisão. Prepare uma edição, vínculo ou geração para comparar com a fonte aprovada.");
        return {};
    }
    const auto& proposal = review.at("proposal");
    wrap("Fonte aprovada → candidato (não aplicado)");
    namedValue(proposal,"profile","Perfil do candidato");
    namedValue(proposal,"individual",member(proposal,"individual").is_array() ? "Indivíduos do grupo" : "Indivíduo do candidato");
    namedValue(proposal,"revision","Revisão de base");
    if (stale) wrap("Prévia obsoleta. Recarregue a biblioteca e prepare outra proposta antes de aprovar.");
    if (detail("Diferenças por campo",true)) {
        for (const auto& change : member(review,"diff")) {
            const auto& field = member(change,"field");
            const auto key = field.dump();
            ImGui::PushID(key.c_str());
            wrap(pathLabel(field));
            namedValue(change,"before","Antes (aprovado)");
            namedValue(change,"after","Depois (candidato)");
            ImGui::Separator();
            ImGui::PopID();
        }
        if (member(review,"diff").empty()) wrap("O serviço não relatou diferenças nesta prévia.");
    }
    namedValue(review,"affected","Afetados");
    namedValue(review,"regenerate","Derivados a regenerar");
    namedValue(review,"published","Pacote publicado → candidato (não aplicado)");

    if (!allFields.empty() && detail("Mudanças para aprovação parcial",true)) {
        for (const auto& field : allFields) {
            const auto key = field.dump();
            ImGui::PushID(key.c_str());
            wrap(pathLabel(field));
            auto it = std::ranges::find(selectedFields,field);
            bool on = it != selectedFields.end();
            if (ImGui::Checkbox("Incluir campo",&on)) {
                if (on) selectedFields.push_back(field);
                else selectedFields.erase(it);
            }
            ImGui::PopID();
        }
    }
    const bool subset = selectedFields.size() != allFields.size();
    const bool ready = !stale && !busy();
    if (subset) wrap("Revise a seleção para obter uma nova prévia antes de aplicar. A seleção não grava a fonte.");
    if (!allFields.empty() && button("Revisar seleção",ready && subset && !selectedFields.empty()))
        return {{"op","select"},{"proposal",proposal},{"fields",selectedFields}};
    if (button("Comparar proposta",ready && !subset)) return {{"op","compare"},{"proposal",proposal}};
    if (button("Comparar à última publicação",ready && !subset))
        return {{"op","compare"},{"proposal",proposal},{"source","published"}};
    if (button("Validar proposta",ready && !subset)) return {{"op","validate"},{"proposal",proposal}};
    if (button("Aprovar e aplicar",ready && !subset,true)) return {{"op","apply"},{"proposal",proposal}};
    return {};
}

Json IntelligencePanel::generationForm() {
    const auto& state = text(job,"state");
    if (!state.empty()) wrap(jobState(state));
    if (jobUncertain) wrap("Estado do lote não confirmado. Consulte o estado antes de planejar outro envio.");
    if (!job.is_null() && detail("Diagnóstico da geração")) {
        const auto& result = member(job,"result");
        const auto& code = text(result,"code").empty() ? text(job,"code") : text(result,"code");
        if (!code.empty() && code != "ok") wrap(recovery(code));
        const auto& provenance = member(result,"provenance");
        namedValue(provenance,"route","Rota");
        namedValue(provenance,"model","Modelo");
        namedValue(provenance,"reserved_microusd","Reserva efetuada (micro-USD)");
        namedValue(provenance,"attempts","Tentativas");
        namedValue(provenance,"usage","Uso de tokens");
    }
    if (busy()) {
        if (pollPaused && button("Consultar estado do lote")) {
            pollPaused = false;
            problem.clear();
            return {{"op","poll"}};
        }
        if (button("Cancelar")) return {{"op","cancel"}};
        return {};
    }
    if (shown.is_null() || sourceStale) {
        wrap("Carregue um perfil na Biblioteca para preparar a geração.");
        return {};
    }

    if (plan.is_object()) {
        wrap("Plano pronto. Nenhum pedido foi enviado. Confirmar pode consumir a reserva indicada e não aplica a proposta.");
        namedValue(plan,"route","Rota");
        namedValue(plan,"model","Modelo");
        namedValue(plan,"destination","Destino");
        namedValue(plan,"ceiling","Teto (micro-USD)");
        namedValue(plan,"reservation","Reserva por tentativa (micro-USD)");
        namedValue(plan,"max_reserved","Reserva máxima do lote (micro-USD)");
        namedValue(plan,"max_attempts","Máximo de tentativas");
        namedValue(plan,"dependents","Indivíduos afetados");
        namedValue(plan,"selectors","Seletores enviados");
        namedValue(plan,"protected","Campos protegidos");
        namedValue(plan,"catalog","Recorte do catálogo");
        if (plan.contains("scope")) namedValue(plan,"scope","Escopo do envio");
        else valueTree("Escopo da vista (referência)",scope);
        if (button("Confirmar envio",!text(plan,"token").empty(),true)) {
            auto token = text(plan,"token");
            plan = nullptr;
            job = nullptr;
            jobUncertain = true;
            return {{"op","generate"},{"token",std::move(token)}};
        }
        if (button("Cancelar")) {
            plan = nullptr;
            return {{"op","cancel"}};
        }
        return {};
    }

    wrap(individual.empty() ? "Alvo: base de " + profile : "Alvo: " + individual + " no perfil " + profile);
    static constexpr std::array routes{"openai","openrouter"};
    ui::group("Rota");
    ImGui::SetNextItemWidth(-FLT_MIN);
    ui::combo("##rota",&route,routes);
    ui::group("Descrição");
    inputText("##descricao","Descreva somente a mudança a propor",description);
    ui::group("Teto do lote (micro-USD)");
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputScalar("##teto",ImGuiDataType_S64,&ceiling);

    if (detail("Campos para gerar",true)) {
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::BeginCombo("##gerar_campo","Adicionar um campo existente")) {
            for (const auto& field : fields) {
                const bool included = includes(generationFields,field.path);
                if (option(field.label.c_str(),included) && !included) generationFields.push_back(field.path);
            }
            ImGui::EndCombo();
        }
        inputText("##novo_seletor","Ou digite um caminho JSON",extraField);
        if (button("Adicionar seletor",!extraField.empty())) {
            Json path;
            if (readPath(extraField,path,problem)) {
                if (!includes(generationFields,path)) generationFields.push_back(std::move(path));
                extraField.clear();
                problem.clear();
            }
        }
        if (generationFields.empty()) wrap("Nenhum campo selecionado.");
        for (std::size_t i = 0; i < generationFields.size();) {
            const auto& field = generationFields[i];
            const auto key = field.dump();
            ImGui::PushID(key.c_str());
            wrap(pathLabel(field));
            const bool remove = button("Retirar seletor");
            ImGui::PopID();
            if (remove) generationFields.erase(generationFields.begin() + static_cast<Json::difference_type>(i));
            else ++i;
        }
    }
    ui::group("IDs autorizados para o envio (objeto JSON)");
    wrap("Informe listas explícitas por categoria. Categorias omitidas não concedem IDs.");
    inputText("##permitidos","{\"acoes\": [], \"fatos\": []}",allowed);
    if (detail("Catálogo de capacidades e escopo real")) {
        if (button(capabilities.is_null() ? "Consultar catálogo" : "Recarregar catálogo")) return {{"op","catalog"}};
        valueTree("Capacidades",capabilities);
        valueTree("Escopo da vista (referência, não concessão)",scope);
        namedValue(shown,"protected","Caminhos protegidos");
    }
    ImGui::BeginDisabled(changes.empty());
    ImGui::Checkbox("Incluir rascunho de correção na prévia",&includeDraft);
    ImGui::EndDisabled();
    if (includeDraft && !changes.empty()) valueTree("Correções explicitamente incluídas",changes);
    if (button("Preparar plano",!description.empty() && ceiling > 0 && !generationFields.empty(),true)) {
        auto permitted = Json::parse(allowed,nullptr,false);
        if (!permitted.is_object() || !std::ranges::all_of(permitted,stringArray)) {
            problem = "IDs autorizados inválidos. Use um objeto JSON com listas de IDs em texto.";
            return {};
        }
        Json action{{"op","plan"},{"profile",profile},{"individual",subject(individual)},{"route",routes[route]},
                    {"description",description},{"max_cost_microusd",ceiling},{"fields",generationFields},
                    {"allowed",std::move(permitted)}};
        if (includeDraft && !changes.empty()) action["draft"] = changes;
        return action;
    }
    return {};
}

Json IntelligencePanel::diagnosticForm() {
    if (detail("Histórico da fonte aprovada",true)) {
        if (button("Consultar histórico")) return {{"op","history"}};
        namedValue(history,"undo","Alterações para desfazer");
        namedValue(history,"redo","Alterações para refazer");
        const auto& revision = member(shown,"revision");
        const auto historyAction = [&revision](Json action) {
            if (!revision.is_null()) action["revision"] = revision;
            return action;
        };
        if (button("Desfazer",!busy() && !sourceStale && member(history,"undo") > 0))
            return historyAction({{"op","undo"}});
        if (button("Refazer",!busy() && !sourceStale && member(history,"redo") > 0))
            return historyAction({{"op","redo"}});
    }
    if (detail("Validação e pacote",true)) {
        if (button("Validar fonte aprovada")) return {{"op","validate"}};
        if (button("Conferir pacote publicado")) return {{"op","check"}};
        if (button("Comparar fonte aprovada à última publicação")) return {{"op","compare"},{"source","published"}};
        namedValue(publication,"status","Estado da publicação");
        namedValue(publication,"bytes","Tamanho em bytes");
        namedValue(publication,"digest","Digest publicado");
        if (canPublish) {
            const auto& revision = member(shown,"revision");
            const bool ready = !busy() && !sourceStale && !revision.is_null();
            if (confirmPublication) {
                wrap("Publicar compila as fontes já aprovadas. A proposta em revisão não entra no pacote.");
                if (button("Confirmar publicação",ready,true)) {
                    confirmPublication = false;
                    return {{"op","bake"},{"revision",revision}};
                }
                if (button("Voltar sem publicar")) confirmPublication = false;
            } else if (button("Publicar fontes aprovadas",ready)) confirmPublication = true;
        }
    }
    if (detail("Ensaio local e trilha",true)) {
        const bool trialReady = trial.empty();
        ImGui::BeginDisabled(!trialReady);
        if (pickId("Indivíduo do ensaio",member(scope,"individuals"),trialSubject,"Escolha um indivíduo")) trace = nullptr;
        ui::group("Cenário local (ID ou endereço relativo)");
        inputText("##cenario_local","Cenário de ensaio",scenario);
        static constexpr std::array sources{"Fonte aprovada","Candidato em revisão","Pacote publicado"};
        ui::group("Origem do ensaio");
        ImGui::SetNextItemWidth(-FLT_MIN);
        ui::combo("##origem_ensaio",&trialSource,sources);
        ImGui::EndDisabled();
        const bool candidate = trialSource == 1;
        const bool canUse = !candidate || (!review.is_null() && !stale && selectedFields.size() == allFields.size());
        if (!canUse) wrap("Não há uma prévia vigente para ensaiar. Revise o candidato ou escolha outra origem.");
        const bool readyScenario = trialReady && !scenario.empty() && canUse;
        const bool hasTrace = trialReady && !trialSubject.empty() && !trace.is_null();
        auto withScenario = [&](Json action) {
            action["scenario"] = scenario;
            action["source"] = trialSource == 2 ? "published" : candidate ? "candidate" : "approved";
            if (candidate) action["proposal"] = review.at("proposal");
            return action;
        };
        if (button("Ensaiar",readyScenario && !trialSubject.empty(),true))
            return withScenario({{"op","simulate"},{"individual",trialSubject}});
        if (button("Explicar trilha do último ensaio",hasTrace))
            return {{"op","explain"},{"individual",trialSubject},{"trace",trace}};
        if (button("Reproduzir última trilha",readyScenario && hasTrace))
            return withScenario({{"op","replay"},{"individual",trialSubject},{"trace",trace}});
        ui::group("Escala em CPU");
        wrap("A população deve corresponder aos indivíduos vinculados na cena. O aquecimento deve terminar antes do fim do roteiro.");
        ImGui::BeginDisabled(!trialReady);
        ImGui::InputInt("População",&trialPopulation);
        ImGui::InputInt("Aquecimento (ticks)",&trialWarmupTicks);
        ImGui::EndDisabled();
        trialPopulation = std::clamp(trialPopulation,1,1000);
        trialWarmupTicks = std::clamp(trialWarmupTicks,0,120);
        if (button("Medir escala em CPU",readyScenario))
            return withScenario({{"op","bench"},{"population",trialPopulation},{"warmup_ticks",trialWarmupTicks}});
    }
    if (!diagnostics.is_null()) {
        ui::group(diagnosticTitle.c_str());
        namedValue(diagnostics,"published","Diferenças em relação ao pacote publicado");
        const auto& error = text(member(member(diagnostics,"report"),"error"),"code");
        if (error == "replay_divergence") wrap("A reprodução divergiu. Consulte a primeira diferença no relatório.");
        else if (error == "identity_mismatch") wrap("A trilha e o ensaio têm origens diferentes. Confira o roteiro e as revisões.");
        else if (error == "trace_incomplete") wrap("A trilha está incompleta. Faça um novo ensaio.");
        namedValue(diagnostics,"report","Relatório nativo");
        namedValue(diagnostics,"status","Estado");
        namedValue(diagnostics,"revision","Revisão");
        namedValue(diagnostics,"valid","Válido");
        namedValue(diagnostics,"affected","Afetados");
        namedValue(diagnostics,"regenerate","Derivados a regenerar");
        namedValue(diagnostics,"individuos","Indivíduos conferidos");
        namedValue(diagnostics,"bytes","Bytes conferidos");
    }
    return {};
}

Json IntelligencePanel::draw() {
    if (pending.empty()) {
        if (std::exchange(needList,false)) return dispatch({{"op","list"}});
        if (std::exchange(needShow,false)) return dispatch({{"op","show"},{"profile",profile},{"individual",subject(individual)}});
    }

    ImGui::PushID("inteligencia");
    ui::title("Inteligência");
    if (!notice.empty()) wrap(notice);
    if (!problem.empty()) wrap(problem);
    if (sourceStale) wrap("Vista desatualizada. Recarregue a Biblioteca antes de alterar a fonte.");
    if (!pending.empty()) wrap(std::string("Aguardando: ") + actionName(pendingTrialPoll ? trial : pending));
    if (busy()) wrap(jobUncertain ? "Estado da geração a confirmar." : "Geração em andamento.");
    if (!trial.empty()) wrap(std::string("Em andamento: ") + actionName(trial));
    if (trialPollBlocked) wrap("Consulta do diagnóstico recusada: a ponte do Editor está ocupada ou indisponível.");

    Json action;
    ImGui::BeginDisabled(!pending.empty());
    if (button("Recarregar Biblioteca",!busy())) {
        confirmPublication = false;
        plan = nullptr;
        action = {{"op","list"}};
    }
    if (action.is_null() && ImGui::BeginTabBar("##areas",ImGuiTabBarFlags_FittingPolicyScroll)) {
        if (ImGui::BeginTabItem("Biblioteca")) {
            action = libraryForm();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Revisão",nullptr,reviewFocus ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None)) {
            reviewFocus = false;
            if (action.is_null()) action = reviewForm();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Geração")) {
            if (action.is_null()) action = generationForm();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Diagnóstico")) {
            if (action.is_null()) action = diagnosticForm();
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::EndDisabled();
    ImGui::PopID();
    if (!pending.empty()) return {};
    if (!action.is_null()) return dispatch(std::move(action));
    const double now = ImGui::GetTime();
    const bool pollTrial = !trial.empty() && now >= nextTrialPoll;
    if (busy() && !pollPaused && now >= nextPoll && (!pollTrial || nextPoll <= nextTrialPoll))
        return dispatch({{"op","poll"}});
    if (pollTrial) return dispatch({{"op","poll"},{"task","trial"}});
    return {};
}

} // namespace venn
