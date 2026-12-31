#include "intelligence_text.hpp"
#include "../platform/text_input.hpp"
#include "../ui/editor_ui.hpp"

#include <cfloat>
#include <charconv>
#include <cmath>
#include <cstdio>

namespace venn::mind {

const Json& member(const Json& object, const char* key) {
    static const Json missing;
    const auto it = object.find(key);
    return it == object.end() ? missing : *it;
}

const std::string& text(const Json& value) {
    static const std::string empty;
    return value.is_string() ? value.get_ref<const std::string&>() : empty;
}

void toggle(Json& list, const Json& item) {
    if (const auto it = std::ranges::find(list,item); it != list.end()) list.erase(it);
    else list.push_back(item);
}

const char* capabilityName(std::string_view id) {
    if (id == "npc.andar") return "Andar";
    if (id == "npc.falar") return "Falar";
    if (id == "npc.andando") return "Já está andando";
    if (id == "pessoa.estado") return "O corpo consegue andar";
    if (id == "relogio.entre") return "Dentro do horário";
    if (id == "npc.expressao") return "Mudar a expressão do rosto";
    if (id == "animacao.parametro") return "Mudar um parâmetro da animação";
    return "";
}

const char* actionName(std::string_view op) {
    if (op == "list" || op == "show" || op == "catalog") return "Carregar os perfis";
    if (op == "create") return "Criar perfil";
    if (op == "duplicate") return "Duplicar perfil";
    if (op == "rename") return "Renomear perfil";
    if (op == "delete") return "Excluir perfil";
    if (op == "bind") return "Mudar vínculo";
    if (op == "edit") return "Revisar mudanças";
    if (op == "protect") return "Mudar proteção";
    if (op == "select") return "Aprovar uma parte";
    if (op == "compare") return "Comparar";
    if (op == "validate") return "Validar";
    if (op == "apply") return "Aprovar";
    if (op == "history") return "Consultar histórico";
    if (op == "undo") return "Desfazer";
    if (op == "redo") return "Refazer";
    if (op == "routes") return "Consultar as rotas";
    if (op == "estimate") return "Calcular o custo";
    if (op == "check") return "Conferir pacote";
    if (op == "bake") return "Publicar";
    if (op == "plan") return "Preparar envio";
    if (op == "generate") return "Confirmar envio";
    if (op == "cancel") return "Cancelar geração";
    if (op == "poll") return "Consultar geração";
    if (op == "simulate") return "Ensaiar";
    if (op == "explain") return "Explicar a decisão";
    if (op == "replay") return "Repetir o ensaio";
    if (op == "bench") return "Medir escala";
    return "Inteligência";
}

bool trialOperation(std::string_view op) {
    return op == "simulate" || op == "explain" || op == "replay" || op == "bench";
}

const char* recognized(std::string_view code) {
    if (code == "stale_revision" || code == "source_changed")
        return "os perfis ou a cena mudaram nesse meio-tempo. A área foi recarregada e seu rascunho continua aqui; repita a ação.";
    if (code == "intelligence_profile_exists") return "já existe um perfil com esse nome. Escolha outro.";
    if (code == "no_changes") return "não há nada diferente do que já foi aprovado.";
    if (code == "empty_history") return "não há mudança nessa direção.";
    if (code == "confirmation_invalid" || code == "lot_consumed") return "este plano já não vale. Prepare outro; nada foi reenviado.";
    if (code == "budget_exhausted") return "o teto não cobre outra tentativa. Aumente o teto ou reduza o pedido.";
    if (code == "tariff_invalid") return "a tarifa desta rota não está vigente. Confira a configuração da rota.";
    if (code == "credential_missing") return "esta rota não tem credencial nesta sessão.";
    if (code == "provider_output_invalid" || code == "provider_contract" || code == "provider_incomplete" || code == "provider_refused")
        return "a resposta não trouxe uma proposta válida. Reveja a descrição e os limites.";
    if (code == "provider_transport") return "não foi possível falar com o serviço da rota.";
    if (code == "intelligence_profile_not_found" || code == "intelligence_individual_not_bound")
        return "o perfil ou o vínculo não existe mais. Recarregue.";
    if (code == "intelligence_not_published") return "ainda não há inteligência publicada.";
    if (code == "intelligence_trial_cancelled") return "ensaio cancelado.";
    if (code == "bridge_unavailable") return "o Editor está ocupado com outro trabalho. Tente de novo quando ele terminar.";
    return "";
}

const char* recovery(std::string_view code, std::string_view op) {
    if (const char* known = recognized(code); *known) return known;
    if (code == "intelligence_profile_bound") return "há personagens usando este perfil. Desvincule-os antes de excluir.";
    if (op == "create" || op == "duplicate" || op == "rename")
        if (code == "invalid_value" || code == "invalid_intelligence_source" || code == "invalid_intelligence_request")
            return "nome inválido. Use um nome não vazio, sem barras.";
    if (op == "plan") return "plano recusado. Confira o teto, os campos marcados e o que a geração pode usar. Campos do rascunho e campos protegidos não podem ser gerados.";
    if (op == "bind") return "vínculo recusado. Um destino ou uma fala do perfil não existe para esse personagem nesta cena.";
    if (op == "protect" || op == "edit" || op == "select")
        return "mudança recusada. Confira os destinos, as falas e os nomes usados nas regras.";
    if (trialOperation(op)) return "não foi possível ensaiar. Confira o personagem e o cenário.";
    if (op == "check" || op == "bake") return "o pacote não foi confirmado. Valide os perfis e tente de novo.";
    return "operação recusada. Nada foi gravado.";
}

const char* jobState(std::string_view state) {
    if (state == "running") return "Geração em andamento. Nada foi aplicado.";
    if (state == "completed") return "Geração concluída. A proposta está em Revisão.";
    if (state == "cancelled") return "Geração cancelada. Um envio já feito pode ter sido cobrado.";
    if (state == "failed") return "A geração não terminou.";
    return "";
}

std::string sentence(std::string_view cause, std::string_view fix) {
    std::string result;
    for (auto part : {cause,fix}) {
        while (!part.empty() && (part.back() == '.' || part.back() == ' ')) part.remove_suffix(1);
        if (!part.empty()) result.append(result.empty() ? "" : " ").append(part).append(".");
    }
    return result;
}

std::string shortId(std::string_view id) {
    std::string result;
    for (size_t from = id.find('/'); from != id.npos;) {
        const size_t next = id.find('/',++from);
        const auto part = id.substr(from,next == id.npos ? next : next-from);
        if (part != "room" && part != "asset" && part != "instance" && part != "object" && part != "wall" && part != "npc")
            result.append(result.empty() ? "" : "/").append(part);
        from = next;
    }
    return result.empty() ? std::string(id) : result;
}

std::string counted(size_t count, const char* one, const char* many) {
    return std::to_string(count)+" "+(count == 1 ? one : many);
}

std::string decimal(double value, int places) {
    char shown[48];
    std::snprintf(shown,sizeof shown,"%.*f",places,value);
    std::string result(shown);
    std::ranges::replace(result,'.',',');
    return result;
}

std::string amount(double value) {
    char shown[32];
    std::snprintf(shown,sizeof shown,"%.4g",value);
    std::string result(shown);
    std::ranges::replace(result,'.',',');
    return result;
}

std::string dollars(const Json& microUsd) {
    if (!microUsd.is_number()) return "—";
    const double value = microUsd.get<double>()/1e6;
    return "US$ "+decimal(value,value < .01 ? 6 : 4);
}

bool clockTime(std::string_view typed, std::string& result) {
    const auto colon = typed.find(':');
    if (colon == typed.npos || colon == 0 || colon > 2 || typed.size() != colon+3) return false;
    const auto digits = [&](size_t from, size_t to, int& value) {
        const auto end = typed.data()+to;
        const auto read = std::from_chars(typed.data()+from,end,value);
        return read.ec == std::errc{} && read.ptr == end && value >= 0;
    };
    int hour = 0, minute = 0;
    if (!digits(0,colon,hour) || !digits(colon+1,typed.size(),minute) || hour > 23 || minute > 59) return false;
    char shown[8];
    std::snprintf(shown,sizeof shown,"%02d:%02d",hour,minute);
    result = shown;
    return true;
}

std::string trimmed(std::string_view value) {
    const auto from = value.find_first_not_of(" \t");
    if (from == value.npos) return {};
    return std::string(value.substr(from,value.find_last_not_of(" \t")-from+1));
}

bool matches(std::string_view value, std::string_view query) {
    const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? char(c-'A'+'a') : c; };
    return !std::ranges::search(value,query,{},lower,lower).empty() || query.empty();
}

void wrap(const std::string& line) {
    ImGui::PushTextWrapPos();
    ImGui::TextUnformatted(line.c_str());
    ImGui::PopTextWrapPos();
}

void soft(const std::string& line) {
    ImGui::PushStyleColor(ImGuiCol_Text,skin::soft);
    wrap(line);
    ImGui::PopStyleColor();
}

void warn(const std::string& line) {
    ImGui::PushStyleColor(ImGuiCol_Text,ui::notice);
    wrap(line);
    ImGui::PopStyleColor();
}

void cell(const std::string& value, float width, const std::string& hint) {
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float height = ImGui::GetFrameHeight(), right = at.x+width;
    ImGui::Dummy({width,height});
    ImGui::RenderTextEllipsis(ImGui::GetWindowDrawList(),{at.x,at.y+ImGui::GetStyle().FramePadding.y},{right,at.y+height},
                              right,right,value.c_str(),value.c_str()+value.size(),nullptr);
    ImGui::SetItemTooltip("%s",hint.empty() ? value.c_str() : hint.c_str());
}

void field(const char* label) {
    const float from = ImGui::GetCursorPosX(), gap = ui::px(10);
    const float column = std::min(ui::px(150),ImGui::GetContentRegionAvail().x*.4f);
    const float wide = ImGui::CalcTextSize(label).x+gap;
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(skin::soft,"%s",label);
    ImGui::SameLine();
    ImGui::SetCursorPosX(from+std::max(column,wide));
    ImGui::SetNextItemWidth(std::clamp(ImGui::GetContentRegionAvail().x,ui::px(60),ui::px(360)));
}

bool decimalField(const char* id, double& value, double low, double high, int places, float width) {
    auto shown = decimal(value,places);
    if (!inputText(id,"",shown,width,ImGuiInputTextFlags_AutoSelectAll)) return false;
    auto typed = trimmed(shown);
    std::ranges::replace(typed,',','.');
    double next = 0;
    const auto end = typed.data()+typed.size();
    const auto read = std::from_chars(typed.data(),end,next);
    if (read.ec != std::errc{} || read.ptr != end || !std::isfinite(next)) return false;
    const double scale = std::pow(10.,places);
    next = std::round(std::clamp(next,low,high)*scale)/scale;
    if (next == value) return false;
    value = next;
    return true;
}

bool button(const char* title, bool available, bool main) {
    ImGui::BeginDisabled(!available);
    const bool pressed = main ? ui::primary(title,{-FLT_MIN,0}) : ImGui::Button(title,{-FLT_MIN,0});
    ImGui::EndDisabled();
    return pressed;
}

bool tick(const std::string& label, bool on, const std::string& hint) {
    ImGui::PushID(label.c_str());
    ImGui::PushID(hint.c_str());
    bool changed = ui::checkbox("##marcar",&on);
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    wrap(label);
    changed |= ImGui::IsItemClicked();
    if (!hint.empty()) ImGui::SetItemTooltip("%s",hint.c_str());
    ImGui::PopID();
    ImGui::PopID();
    return changed;
}

bool tick(const std::string& label, Json& list, const Json& item, const std::string& hint) {
    if (!tick(label,includes(list,item),hint)) return false;
    toggle(list,item);
    return true;
}

bool option(const std::string& label, const std::string& id, bool selected) {
    ImGui::PushID(id.c_str());
    const bool pressed = ImGui::Selectable(label.c_str(),selected);
    if (selected) ImGui::SetItemDefaultFocus();
    ImGui::SetItemTooltip("%s",id.empty() ? label.c_str() : id.c_str());
    ImGui::PopID();
    return pressed;
}

bool searchField(std::string& query) { return inputText("##busca","Buscar",query); }

bool advanced(const char* id) {
    ImGui::PushID(id);
    const bool open = ImGui::TreeNodeEx("Avançado",ImGuiTreeNodeFlags_NoTreePushOnOpen | ImGuiTreeNodeFlags_SpanAvailWidth);
    ImGui::PopID();
    return open;
}

void valueTree(const char* label, const Json& value) {
    if (!value.is_structured() || value.empty()) return wrap(std::string(label)+": "+value.dump());
    ImGui::PushID(label);
    if (ImGui::TreeNodeEx("##valor",ImGuiTreeNodeFlags_SpanAvailWidth,"%s",label)) {
        if (value.is_array()) {
            size_t index = 0;
            for (const auto& item : value) valueTree(std::to_string(++index).c_str(),item);
        } else for (auto it = value.begin(); it != value.end(); ++it) valueTree(it.key().c_str(),*it);
        ImGui::TreePop();
    }
    ImGui::PopID();
}

void namedValue(const Json& object, const char* key, const char* label) {
    if (const auto it = object.find(key); it != object.end()) valueTree(label,*it);
}

} // namespace venn::mind
