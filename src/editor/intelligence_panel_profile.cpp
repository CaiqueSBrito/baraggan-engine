#include "intelligence_panel.hpp"
#include "intelligence_text.hpp"
#include "../platform/text_input.hpp"
#include "../ui/editor_ui.hpp"

#include <algorithm>
#include <cfloat>
#include <cmath>

// Coluna do meio: traços, objetivos e regras do perfil no rascunho local.
namespace venn {
using namespace mind;

namespace {
constexpr const char* moods[] = {
#define VENN_MOOD(label, id) label,
#include "../catalog/moods.inc"
#undef VENN_MOOD
};
constexpr int priorityLimit = 32767;
constexpr size_t reviewLimit = 16; // Campos que o serviço aceita numa proposta.

bool priorityField(const char* id, Json& value) {
    int shown = value.is_number() ? value.get<int>() : 0;
    if (!ImGui::InputInt(id,&shown)) return false;
    value = std::clamp(shown,-priorityLimit-1,priorityLimit);
    return true;
}

// Largura do controle deslizante quando o número fica ao lado dele.
float track(float whole) { return std::max(ui::px(40),whole-ui::px(60)); }

// Controle e número lado a lado: o cursor nunca cobre o valor.
bool slider(const char* id, Json& value, double low, double high, const char* hint) {
    const float whole = ImGui::CalcItemWidth();
    double shown = value.is_number() ? value.get<double>() : low;
    ImGui::PushID(id);
    ImGui::SetNextItemWidth(track(whole));
    bool changed = ImGui::SliderScalar("##controle",ImGuiDataType_Double,&shown,&low,&high,"",
                                       ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoInput);
    if (changed) shown = std::round(shown*100)/100;
    ImGui::SetItemTooltip("%s",hint);
    ImGui::SameLine(0,ui::px(4));
    changed |= decimalField("##numero",shown,low,high,2,ui::px(56));
    ImGui::SetItemTooltip("%s",hint);
    ImGui::PopID();
    if (changed) value = shown;
    return changed;
}

// O que significam as pontas dos controles de -1 a 1 da coluna; `from` é onde ela começa.
void sliderEnds(float from, float whole) {
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float size = std::round(ImGui::GetFontSize()*.85f), wide = track(whole);
    auto* font = ImGui::GetFont();
    const char *low = "-1 oposto", *high = "1 máximo";
    const auto measure = [&](const char* value) { return font->CalcTextSizeA(size,FLT_MAX,0,value).x; };
    if (measure(low)+measure(high)+ui::px(6) > wide) low = "-1", high = "1";
    auto& list = *ImGui::GetWindowDrawList();
    const ImU32 ink = ImGui::GetColorU32(skin::dim);
    list.AddText(font,size,{at.x+from,at.y},ink,low);
    list.AddText(font,size,{at.x+from+wide-measure(high),at.y},ink,high);
    ImGui::Dummy({1,size});
}

// Campo HH:MM: só um horário completo e válido chega ao valor.
bool clockField(const char* id, Json& value) {
    std::string shown = text(value), typed;
    ImGui::SetNextItemWidth(ui::px(64));
    if (!inputText(id,"HH:MM",shown,ui::px(64)) || !clockTime(shown,typed) || value == typed) return false;
    value = std::move(typed);
    return true;
}

bool removeButton(const char* why, const char* hint) {
    ImGui::PushID("retirar");
    const bool pressed = ui::act(ICON_X,why,hint,ImGui::GetFrameHeight());
    ImGui::PopID();
    return pressed;
}
} // namespace

bool IntelligencePanel::inherited(const char* category, const std::string& id) const {
    if (individual.empty()) return false;
    const auto& base = member(member(shown,"base"),category);
    const auto it = base.find(id);
    return it != base.end() && *it == member(member(draft,category),id.c_str());
}

bool IntelligencePanel::differs(const char* category, const std::string& id) const {
    return member(member(draft,category),id.c_str()) != member(member(approved(),category),id.c_str());
}

std::string IntelligencePanel::removalBlocked(const char* category, const std::string& id) const {
    if (inherited(category,id)) return "Vem da base do perfil. Para retirar, escolha a vista Base.";
    if (!individual.empty() && member(member(shown,"base"),category).contains(id)) return {}; // Volta ao valor da base.
    const std::string_view kind = category;
    if (kind == "regras") return {};
    const auto& rules = member(draft,"regras");
    for (auto it = rules.begin(); it != rules.end(); ++it)
        if (kind == "tracos" ? member(*it,"fatores").contains(id) : text(*it,"objetivo") == id)
            return "Em uso pela regra “"+it.key()+"”.";
    return {};
}

void IntelligencePanel::remove(const char* category, const std::string& id) {
    const auto& base = member(member(shown,"base"),category);
    if (const auto original = base.find(id); !individual.empty() && original != base.end()) draft[category][id] = *original;
    else draft[category].erase(id);
}

nlohmann::json IntelligencePanel::lockedParts(const std::string& rule) const {
    const Json path{"regras",rule};
    Json parts = Json::array();
    for (const auto& own : member(shown,"protected")) {
        if (startsWith(path,own)) return Json::array();
        if (startsWith(own,path)) parts.push_back(own[2]);
    }
    return parts;
}

nlohmann::json IntelligencePanel::lock(const char* category, const std::string& id) {
    const Json path{category,id};
    const bool on = includes(member(shown,"protected"),path);
    const bool saved = member(approved(),category).contains(id);
    const bool rule = std::string_view(category) == "regras";
    const Json parts = rule ? lockedParts(id) : Json::array();
    const auto protect = [&](Json field, bool enabled) -> Json {
        return {{"op","protect"},{"profile",profile},{"individual",subject(individual)},{"field",std::move(field)},
                {"enabled",enabled},{"revision",revision}};
    };
    Json action;
    ImGui::PushID("cadeado");
    const float side = ImGui::GetFrameHeight();
    ImGui::BeginDisabled(!saved || busy());
    const bool pressed = ui::choice(on || !parts.empty() ? ICON_LOCK : ICON_LOCK_OPEN,on,{side,side});
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        std::string partial;
        for (const auto& [key,label] : ruleParts) if (includes(parts,key)) partial += (partial.empty() ? "" : ", ")+std::string(label);
        if (!partial.empty()) partial = "Protegido em parte: "+partial+". Clique para escolher o que a geração não pode mudar.";
        ImGui::SetTooltip("%s",!saved ? "Aprove este item antes de protegê-lo." : !partial.empty() ? partial.c_str() :
                                on ? "Protegido: a geração não pode mudar. Clique para liberar." : "Liberado para a geração. Clique para proteger.");
    }
    if (pressed && parts.empty()) action = protect(path,!on);
    else if (pressed) ImGui::OpenPopup("##partes");
    if (rule) {
        ImGui::SetNextWindowSize({ui::px(240),0});
        if (ImGui::BeginPopup("##partes")) {
            soft("A geração não pode mudar:");
            for (const auto& [key,label] : ruleParts)
                if (const bool held = includes(parts,key); tick(label,held)) action = protect({"regras",id,key},!held);
            ImGui::EndPopup();
        }
    }
    ImGui::PopID();
    return action;
}

void IntelligencePanel::addition(int category, const char* hint, const char* why, const Json& value) {
    constexpr const char* categories[] = {"tracos","objetivos","regras"};
    auto& typedName = additions[category];
    auto& entries = draft[categories[category]];
    ImGui::PushID("novo");
    const float wide = ui::buttonWidth("Adicionar");
    const float room = std::max(ui::px(80),ImGui::GetContentRegionAvail().x-wide-ImGui::GetStyle().ItemSpacing.x);
    ImGui::BeginDisabled(*why);
    bool confirm = inputText("##nome",hint,typedName,room,ImGuiInputTextFlags_EnterReturnsTrue);
    const auto id = trimmed(typedName);
    const char* refused = *why ? why : id.empty() ? "Escreva o nome antes." : id.find_first_of("/\\") != id.npos ? "O nome não pode ter barras." :
                          entries.contains(id) ? "Esse nome já existe." : "";
    ImGui::EndDisabled();
    ImGui::SameLine();
    confirm |= ui::act("Adicionar",refused,"Acrescentar ao rascunho",wide);
    if (*refused && (*why || !id.empty())) soft(refused);
    if (confirm && !*refused) {
        entries[id] = value;
        if (category == 2) fresh = id;
        typedName.clear();
    }
    ImGui::PopID();
}

nlohmann::json IntelligencePanel::traits() {
    Json action;
    auto& entries = draft["tracos"];
    if (entries.empty()) soft("Traços são tendências do personagem, de -1 a 1. As regras usam o peso deles para desempatar.");
    const float side = ImGui::GetFrameHeight(), gap = ImGui::GetStyle().ItemSpacing.x;
    const float room = ImGui::GetContentRegionAvail().x-2*(side+gap), wide = std::floor(room*.42f);
    const float control = std::max(ui::px(100),room-wide-gap);
    if (!entries.empty()) sliderEnds(wide+gap,control);
    std::string removed;
    for (auto it = entries.begin(); it != entries.end(); ++it) {
        const auto& id = it.key();
        ImGui::PushID(id.c_str());
        if (differs("tracos",id)) ImGui::PushStyleColor(ImGuiCol_Text,ui::accent);
        else ImGui::PushStyleColor(ImGuiCol_Text,inherited("tracos",id) ? skin::soft : skin::text);
        cell(id,wide);
        ImGui::PopStyleColor();
        ImGui::SameLine();
        ImGui::SetNextItemWidth(control);
        slider("##valor",*it,-1,1,"-1 é o oposto do traço, 0 é neutro e 1 é o máximo.");
        ImGui::SameLine();
        if (auto change = lock("tracos",id); !change.is_null()) action = std::move(change);
        ImGui::SameLine();
        if (removeButton(removalBlocked("tracos",id).c_str(),individual.empty() ? "Retirar o traço" : "Retirar o ajuste")) removed = id;
        ImGui::PopID();
    }
    if (!removed.empty()) remove("tracos",removed);
    addition(0,"Novo traço. Ex.: coragem","",0);
    return action;
}

nlohmann::json IntelligencePanel::objectives() {
    Json action;
    auto& entries = draft["objetivos"];
    if (entries.empty()) soft("Objetivos dizem o que importa mais. Entre as regras que valem agora, vence a do objetivo de maior prioridade.");
    const float side = ImGui::GetFrameHeight(), gap = ImGui::GetStyle().ItemSpacing.x;
    std::string removed;
    for (auto it = entries.begin(); it != entries.end(); ++it) {
        const auto& id = it.key();
        const float room = ImGui::GetContentRegionAvail().x-2*(side+gap), wide = std::floor(room*.5f);
        ImGui::PushID(id.c_str());
        ImGui::PushStyleColor(ImGuiCol_Text,differs("objetivos",id) ? ui::accent : inherited("objetivos",id) ? skin::soft : skin::text);
        cell(id,wide);
        ImGui::PopStyleColor();
        ImGui::SameLine();
        ImGui::SetNextItemWidth(std::max(ui::px(90),room-wide-gap));
        priorityField("##prioridade",*it);
        ImGui::SetItemTooltip("Prioridade: o maior número vence.");
        ImGui::SameLine();
        if (auto change = lock("objetivos",id); !change.is_null()) action = std::move(change);
        ImGui::SameLine();
        if (removeButton(removalBlocked("objetivos",id).c_str(),individual.empty() ? "Retirar o objetivo" : "Retirar o ajuste")) removed = id;
        ImGui::PopID();
    }
    if (!removed.empty()) remove("objetivos",removed);
    addition(1,"Novo objetivo. Ex.: segurança","",0);
    return action;
}

std::string IntelligencePanel::summary(const Json& rule) {
    const auto& execution = member(rule,"execucao");
    const auto& goal = member(execution,"alvo");
    const bool speaks = text(rule,"acao") == "npc.falar";
    if (goal.is_null()) return speaks ? "Falar: escolha a fala" : "Andar: escolha o destino";
    std::string result = speaks ? "Falar "+name(text(goal),true) :
                         goal.is_object() ? "Andar até quem pediu ajuda" : "Andar até "+name(text(goal));
    if (const auto& time = member(execution,"horario"); time.is_object()) result += " das "+text(time,"de")+" às "+text(time,"ate");
    if (const auto& stay = member(execution,"permanencia"); stay.is_number()) result += ", fica "+amount(stay.get<double>())+" min";
    return result;
}

void IntelligencePanel::ruleSummary(const Json& rule) {
    soft(summary(rule));
    if (const auto& goal = text(member(member(rule,"execucao"),"alvo")); !goal.empty()) ImGui::SetItemTooltip("%s",goal.c_str());
}

bool IntelligencePanel::target(Json& rule) {
    const bool speaks = text(rule,"acao") == "npc.falar";
    const auto& options = member(scope,speaks ? "lines" : "places");
    auto& execution = rule["execucao"];
    const Json now = member(execution,"alvo");
    bool changed = false;
    const auto choose = [&](Json value) {
        if (!execution.is_object()) {
            // Regra antiga sem destino: a execução nasce coerente com o que ela já marca.
            execution = {{"ritmo",speaks ? Json(nullptr) : Json(1.)},{"expressao",nullptr}};
            rule["efeitos"] = Json::array();
            if (includes(member(rule,"condicoes"),"relogio.entre")) execution["horario"] = {{"de","22:00"},{"ate","06:00"}};
        }
        execution["alvo"] = std::move(value);
        changed = true;
    };
    field(speaks ? "Fala" : "Destino");
    const std::string label = now.is_null() ? "Escolher..." : now.is_object() ? "Pedido de ajuda" : name(text(now),speaks);
    if (ui::beginCombo("##alvo",label.c_str(),ImGuiComboFlags_HeightLarge)) {
        if (ImGui::IsWindowAppearing()) {
            filter.clear();
            ImGui::SetKeyboardFocusHere();
        }
        searchField(filter);
        if (!speaks && matches("Pedido de ajuda",filter) && option("Pedido de ajuda",{},now.is_object()))
            choose({{"percepcao","pedido_ajuda"},{"validade",5}});
        for (const auto& entry : options) {
            const auto& id = text(entry);
            const auto shownName = name(id,speaks);
            if ((matches(shownName,filter) || matches(id,filter)) && option(shownName,id,now == entry)) choose(entry);
        }
        ImGui::EndCombo();
    }
    if (now.is_string()) ImGui::SetItemTooltip("%s",text(now).c_str());
    if (options.empty())
        soft(member(shown,"individuals").empty() ? "Vincule um personagem a este perfil para ver os lugares e as falas dele." :
             speaks ? "Os personagens deste perfil não têm falas em comum." : "Os personagens deste perfil não têm lugares em comum.");
    else if (now.is_string() && !includes(options,now)) warn("Este alvo não existe para todos os personagens do perfil nesta cena.");
    if (!changed && execution.is_object() && execution["alvo"].is_object()) {
        field("Lembrar por (s)");
        changed |= slider("##validade",execution["alvo"]["validade"],.25,30,"Tempo em que um pedido de ajuda percebido ainda leva o personagem até lá.");
    }
    return changed;
}

bool IntelligencePanel::schedule(Json& rule) {
    auto& execution = rule["execucao"];
    const bool timed = execution.contains("horario");
    bool changed = false;
    if (tick("Só neste horário",timed)) {
        auto& conditions = rule["condicoes"];
        if (timed == includes(conditions,"relogio.entre")) toggle(conditions,"relogio.entre");
        if (timed) execution.erase("horario");
        else execution["horario"] = {{"de","22:00"},{"ate","06:00"}};
        changed = true;
    }
    const auto time = execution.find("horario");
    if (time == execution.end()) return changed;
    ImGui::Indent(ui::px(24));
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Das");
    ImGui::SameLine();
    changed |= clockField("##de",(*time)["de"]);
    ImGui::SameLine();
    ImGui::TextUnformatted("às");
    ImGui::SameLine();
    changed |= clockField("##ate",(*time)["ate"]);
    if ((*time)["de"] == (*time)["ate"]) warn("Início e fim iguais: a regra nunca vale.");
    else if (text(*time,"de") > text(*time,"ate")) soft("Passa da meia-noite.");
    ImGui::Unindent(ui::px(24));
    return changed;
}

bool IntelligencePanel::factors(Json& rule) {
    auto& weights = rule["fatores"];
    bool changed = false;
    std::string removed;
    const float side = ImGui::GetFrameHeight(), gap = ImGui::GetStyle().ItemSpacing.x;
    constexpr const char* curves[] = {"Linear","Quadrática"};
    const float room = ImGui::GetContentRegionAvail().x-side-gap, curveWidth = ui::px(118);
    const bool stacked = room < ui::px(400); // Sem largura para tudo, o nome do traço fica na linha de cima.
    const float wide = stacked ? 0 : std::floor((room-curveWidth)*.4f), from = stacked ? 0 : wide+gap;
    const float control = std::max(ui::px(100),room-curveWidth-from-gap);
    if (!weights.empty()) sliderEnds(from,control);
    for (auto it = weights.begin(); it != weights.end(); ++it) {
        ImGui::PushID(it.key().c_str());
        cell(it.key(),stacked ? room : wide);
        if (!stacked) ImGui::SameLine();
        ImGui::SetNextItemWidth(control);
        changed |= slider("##peso",(*it)["peso"],-1,1,"Peso: positivo favorece a regra quando o traço é alto; negativo, quando ele é baixo.");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(curveWidth);
        int curve = text(*it,"curva") == "quadratica";
        if (ui::combo("##curva",&curve,curves)) {
            (*it)["curva"] = curve ? "quadratica" : "linear";
            changed = true;
        }
        ImGui::SetItemTooltip("Quadrática: traços fracos quase não contam.");
        ImGui::SameLine();
        if (removeButton("","Retirar o peso")) removed = it.key();
        ImGui::PopID();
    }
    if (!removed.empty()) {
        weights.erase(removed);
        changed = true;
    }
    const auto& all = member(draft,"tracos");
    if (all.empty()) soft("Crie um traço para dar peso a esta regra.");
    else if (weights.size() < all.size()) {
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ui::beginCombo("##novo_peso","Dar peso a um traço...")) {
            for (auto it = all.begin(); it != all.end(); ++it)
                if (!weights.contains(it.key()) && option(it.key(),it.key(),false)) {
                    weights[it.key()] = {{"peso",.5},{"curva","linear"}};
                    changed = true;
                }
            ImGui::EndCombo();
        }
    }
    return changed;
}

bool IntelligencePanel::ruleFields(Json& rule) {
    constexpr const char* actions[] = {"Andar","Falar"};
    bool changed = false;
    int speaks = text(rule,"acao") == "npc.falar";
    if (aimless(rule)) warn(speaks ? "Sem fala, o motor ignora esta regra." : "Sem destino, o motor ignora esta regra.");
    field("Ação");
    if (ui::combo("##acao",&speaks,actions)) {
        rule["acao"] = speaks ? "npc.falar" : "npc.andar";
        if (auto& execution = rule["execucao"]; execution.is_object()) {
            execution["alvo"] = nullptr;
            execution["ritmo"] = speaks ? Json(nullptr) : Json(1.);
            execution.erase("permanencia");
        }
        changed = true;
    }
    changed |= target(rule);

    auto& execution = rule["execucao"];
    if (execution.is_object()) {
        if (!speaks) {
            field("Ritmo");
            changed |= slider("##ritmo",execution["ritmo"],.25,3,"1 é o passo normal do personagem; 2 é o dobro da velocidade.");
            const bool stays = execution.contains("permanencia");
            if (tick("Ficar por um tempo e depois ceder a vez",stays)) {
                if (stays) execution.erase("permanencia");
                else execution["permanencia"] = 5.;
                changed = true;
            }
            if (const auto stay = execution.find("permanencia"); stay != execution.end()) {
                field("Permanência (min)");
                double minutes = stay->get<double>();
                if (decimalField("##permanencia",minutes,.25,720,2,ui::px(80))) {
                    *stay = minutes;
                    changed = true;
                }
                ImGui::SetItemTooltip("Minutos do relógio do mundo no destino, de 0,25 a 720.");
            }
        }
        changed |= schedule(rule);
        if (!speaks || !execution["expressao"].is_null() || rule["efeitos"].empty()) {
            field("Expressão");
            const auto& mood = member(execution,"expressao");
            if (ui::beginCombo("##expressao",mood.is_null() ? "Não mudar" : text(mood).c_str())) {
                Json next = mood;
                if (option("Não mudar",{},mood.is_null())) next = nullptr;
                for (const char* entry : moods) if (option(entry,{},mood == entry)) next = entry;
                if (next != mood) {
                    rule["efeitos"] = next.is_null() ? Json::array() : Json::array({"npc.expressao"});
                    execution["expressao"] = std::move(next);
                    changed = true;
                }
                ImGui::EndCombo();
            }
        }
    }

    ui::group("Só vale se");
    changed |= tick("O personagem já está andando",rule["condicoes"],"npc.andando");
    changed |= tick("O corpo dele consegue andar",rule["condicoes"],"pessoa.estado");

    ui::group("Escolha entre as regras");
    field("Objetivo");
    const auto& goal = text(rule,"objetivo");
    if (ui::beginCombo("##objetivo",goal.empty() ? "Escolher..." : goal.c_str())) {
        std::string next;
        const auto& goals = member(draft,"objetivos");
        for (auto it = goals.begin(); it != goals.end(); ++it)
            if (option(it.key(),it.key(),it.key() == goal) && it.key() != goal) next = it.key();
        if (!next.empty()) {
            rule["objetivo"] = std::move(next);
            changed = true;
        }
        ImGui::EndCombo();
    }
    field("Prioridade");
    changed |= priorityField("##prioridade",rule["prioridade"]);
    ImGui::SetItemTooltip("Desempata entre regras cujos objetivos têm a mesma prioridade.");
    soft("Pesos dos traços: o último desempate");
    changed |= factors(rule);
    if (advanced("regra")) {
        valueTree("Regra",rule);
        const auto& facts = member(draft,"conhecimento");
        if (!facts.empty()) valueTree("Fatos conhecidos pelo perfil",facts);
    }
    return changed;
}

nlohmann::json IntelligencePanel::rules() {
    Json action;
    auto& entries = draft["regras"];
    if (entries.empty()) soft("Regras dizem o que o personagem faz. Sem regra, este perfil é válido, mas não decide nada.");
    const float side = ImGui::GetFrameHeight(), gap = ImGui::GetStyle().ItemSpacing.x;
    auto& stored = *ImGui::GetStateStorage();
    std::string removed;
    for (auto it = entries.begin(); it != entries.end(); ++it) {
        const auto& id = it.key();
        ImGui::PushID(id.c_str());
        const ImGuiID key = ImGui::GetID("aberta");
        if (fresh == id) {
            stored.SetInt(key,1);
            fresh.clear();
        }
        bool open = stored.GetInt(key,0);
        const float room = std::max(ui::px(80),ImGui::GetContentRegionAvail().x-2*(side+gap));
        const ImVec2 at = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddRectFilled(at,{at.x+ImGui::GetContentRegionAvail().x,at.y+side},ImGui::GetColorU32(skin::strip),2);
        if (ImGui::InvisibleButton("##cartao",{room,side})) stored.SetInt(key,open = !open);
        if (ImGui::IsItemHovered()) ImGui::GetWindowDrawList()->AddRectFilled(at,{at.x+room,at.y+side},ImGui::GetColorU32(skin::hover),2);
        const bool idle = aimless(*it);
        ImGui::SetItemTooltip(idle ? "%s\nSem destino ou fala, o motor ignora esta regra." : "%s",id.c_str());
        const float y = at.y+ImGui::GetStyle().FramePadding.y, end = at.x+room-(idle ? ui::px(24) : 0);
        auto& list = *ImGui::GetWindowDrawList();
        if (idle) list.AddText({end+ui::px(3),y},ImGui::GetColorU32(ui::notice),ICON_TRIANGLE_ALERT);
        list.AddText({at.x+ui::px(6),y},ImGui::GetColorU32(skin::soft),open ? ICON_CHEVRON_DOWN : ICON_CHEVRON_RIGHT);
        ImGui::PushFont(ui::type.bold);
        ImGui::PushStyleColor(ImGuiCol_Text,differs("regras",id) ? ui::accent : inherited("regras",id) ? skin::soft : skin::text);
        ImGui::RenderTextEllipsis(&list,{at.x+ui::px(26),y},{end,at.y+side},end,end,id.c_str(),id.c_str()+id.size(),nullptr);
        ImGui::PopStyleColor();
        ImGui::PopFont();
        ImGui::SameLine();
        if (auto change = lock("regras",id); !change.is_null()) action = std::move(change);
        ImGui::SameLine();
        if (removeButton(removalBlocked("regras",id).c_str(),individual.empty() ? "Retirar a regra" : "Retirar o ajuste")) removed = id;

        ImGui::Indent(ui::px(26));
        ruleSummary(*it);
        if (open) {
            // Um objeto à parte: consultar um campo ausente não pode mudar o rascunho.
            Json edited = *it;
            const bool executes = edited.contains("execucao");
            if (ruleFields(edited)) {
                if (!executes && edited["execucao"].is_null()) edited.erase("execucao");
                *it = std::move(edited);
            }
        }
        ImGui::Unindent(ui::px(26));
        ImGui::Dummy({0,ui::px(2)});
        ImGui::PopID();
    }
    if (!removed.empty()) remove("regras",removed);
    const auto& goals = member(draft,"objetivos");
    const Json blank{{"acao","npc.andar"},{"objetivo",goals.empty() ? std::string{} : goals.begin().key()},{"prioridade",0},
                     {"condicoes",Json::array()},{"efeitos",Json::array()},{"fatores",Json::object()},
                     {"execucao",{{"alvo",nullptr},{"ritmo",1.},{"expressao",nullptr}}}};
    addition(2,"Nova regra. Ex.: ronda da noite",goals.empty() ? "Crie um objetivo antes: toda regra serve a um." : "",blank);
    return action;
}

nlohmann::json IntelligencePanel::profileForm() {
    const auto linked = member(shown,"individuals");
    const auto detail = linked.empty() ? std::string("Ninguém usa este perfil. Vincule personagens na aba Vínculos.") :
                                        "Usado por "+nameList(linked,6);
    ui::headline(ICON_BRAIN,profile.c_str());
    soft(detail);
    if (!linked.empty()) {
        field("Vista");
        std::string next = individual;
        ImGui::BeginDisabled(busy());
        if (ui::beginCombo("##vista",individual.empty() ? "Base: vale para todos" : ("Ajuste de "+name(individual)).c_str())) {
            if (option("Base: vale para todos",{},individual.empty())) next.clear();
            for (const auto& entry : linked)
                if (const auto& id = text(entry); option("Ajuste de "+name(id),id,id == individual)) next = id;
            ImGui::EndCombo();
        }
        ImGui::EndDisabled();
        if (next != individual) {
            selectTarget(profile,std::move(next));
            return {};
        }
        if (!individual.empty()) soft("O que você muda aqui vale só para este personagem. O que está apagado vem da base.");
    }

    Json action;
    ImGui::BeginDisabled(busy());
    ImGui::PushID("tracos");
    if (ui::section("Traços")) action = traits();
    ImGui::PopID();
    ImGui::PushID("objetivos");
    if (ui::section("Objetivos")) if (auto change = objectives(); !change.is_null()) action = std::move(change);
    ImGui::PopID();
    ImGui::PushID("regras");
    if (ui::section("Regras")) if (auto change = rules(); !change.is_null()) action = std::move(change);
    ImGui::PopID();
    ImGui::EndDisabled();
    touched();
    return action;
}

std::string IntelligencePanel::incomplete() const {
    if (changes.size() > reviewLimit)
        return "Uma revisão aceita até "+std::to_string(reviewLimit)+" mudanças. Retire algumas e revise em partes.";
    for (const auto& change : changes) {
        const auto& path = change.at("field");
        const auto& value = change.at("value");
        if (path.size() != 2 || path[0] != "regras" || !value.is_object()) continue;
        const bool speaks = text(value,"acao") == "npc.falar";
        if (const auto& execution = member(value,"execucao"); execution.is_object() && member(execution,"alvo").is_null())
            return std::string(speaks ? "Escolha a fala" : "Escolha o destino")+" da regra “"+text(path[1])+"”.";
    }
    return {};
}

nlohmann::json IntelligencePanel::draftBar() {
    if (!draft.is_object()) return {};
    const auto count = changes.size();
    const auto why = busy() ? std::string("Aguarde a geração terminar ou cancele-a.") : count ? incomplete() : "Nada mudou no rascunho.";
    const float gap = ImGui::GetStyle().ItemSpacing.x;
    ImGui::PushFont(ui::type.bold);
    const float review = ui::buttonWidth("Revisar mudanças");
    ImGui::PopFont();
    const float discard = ui::buttonWidth("Descartar");
    const auto label = count == 0 ? std::string("Sem mudanças") : count == 1 ? "1 mudança" : std::to_string(count)+" mudanças";
    cell(label,std::max(ui::px(40),ImGui::GetContentRegionAvail().x-review-discard-2*gap),why.empty() ? label : why);
    ImGui::SameLine();
    if (ui::act("Descartar",count ? "" : "Nada mudou no rascunho.","Voltar ao que foi aprovado",discard)) {
        changes = Json::array();
        applyDraft();
        return {};
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!why.empty());
    const bool pressed = ui::primary("Revisar mudanças",{review,0});
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("%s",why.empty() ? "Ver antes e depois. Nada é gravado sem a sua aprovação." : why.c_str());
    if (!pressed) return {};
    return {{"op","edit"},{"profile",profile},{"individual",subject(individual)},{"changes",changes},{"revision",revision}};
}

} // namespace venn
