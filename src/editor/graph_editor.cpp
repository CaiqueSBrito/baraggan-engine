#include "graph_editor.hpp"
#include "../ui/editor_ui.hpp"
#include "../platform/text_input.hpp"
#include "../blueprint/blueprint.hpp"
#include "../gameplay/case_actions.hpp"

#include <imgui_internal.h> // Abertura na janela para a imagem da cena e fim de um arraste.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <functional>
#include <iterator>
#include <map>
#include <numeric>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>

namespace venn {
namespace graphui {
const std::string& text(const Json& value) {
    static const std::string empty;
    const auto* valueText = value.get_ptr<const std::string*>();
    return valueText ? *valueText : empty;
}

const std::string& text(const Json& object, const char* key) {
    return text(field(object,key));
}

void pushKey(std::string_view key) {
    // O ImGui interpreta "###" em IDs textuais; um ID de autoria não é uma label.
    ImGui::PushID(static_cast<int>(std::hash<std::string_view>{}(key)));
}

void issue(const char* message) {
    ImGui::PushStyleColor(ImGuiCol_Text,ui::warning);
    ImGui::TextWrapped("%s",message);
    ImGui::PopStyleColor();
}

std::string plural(std::size_t count, const char* none, const char* one, const char* many) {
    return count == 0 ? none : count == 1 ? std::string("1 ")+one : std::to_string(count)+' '+many;
}

std::string freeName(const Json& used, const std::string& base) {
    auto name = base;
    for (int i = 2; used.contains(name); ++i) name = base+'-'+std::to_string(i);
    return name;
}

void eraseAt(Json& array, std::size_t index) {
    array.erase(array.begin()+static_cast<Json::difference_type>(index));
}

bool region(const char* id, const Area& area, ImGuiWindowFlags flags) {
    if (area.size.x <= 0 || area.size.y <= 0) return false;
    ImGui::SetNextWindowPos(area.at);
    ImGui::SetNextWindowSize(area.size);
    ImGui::Begin(id,nullptr,flags);
    return true;
}

bool strip(const char* id, const Area& area) {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,{ui::px(10),std::max(0.f,(area.size.y-ImGui::GetFrameHeight())*.5f)});
    const bool shown = region(id,area,ui::fixed);
    ImGui::PopStyleVar();
    return shown;
}

bool heading(const char* title, const char* action) {
    ImGui::PushID(title);
    ui::band(title);
    const float side = ImGui::GetFrameHeight();
    ImGui::SameLine(ImGui::GetWindowWidth()-ImGui::GetStyle().WindowPadding.x-side);
    const bool pressed = ui::choice(ICON_PLUS,false,{side,0});
    ImGui::SetItemTooltip("%s",action);
    ImGui::PopID();
    return pressed;
}

bool invite(const Area& area, const char* message, const char* action) {
    const auto middle = area.middle();
    const float wrap = std::max(1.f,area.size.x-ui::px(32));
    const auto size = ImGui::CalcTextSize(message,nullptr,false,wrap);
    const auto at = ImVec2{middle.x-size.x*.5f,middle.y-size.y-ui::px(6)};
    ImGui::GetWindowDrawList()->AddText(nullptr,0,at,ImGui::GetColorU32(ImGuiCol_TextDisabled),message,nullptr,wrap);
    const float width = ui::type.bold->CalcTextSizeA(ImGui::GetFontSize(),FLT_MAX,0,action).x+2*ImGui::GetStyle().FramePadding.x;
    ImGui::SetCursorScreenPos({middle.x-width*.5f,middle.y+ui::px(6)});
    return ui::primary(action);
}

void explain(const char* reason) {
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s",reason);
}

bool listPopup(const char* id, float width) {
    ImGui::SetNextWindowSize({ui::px(width),0});
    return ImGui::BeginPopup(id);
}

bool steering() {
    const auto& io = ImGui::GetIO();
    return (io.ConfigFlags & ImGuiConfigFlags_NavEnableKeyboard) != 0 && io.NavVisible && !io.WantTextInput &&
           ImGui::GetCurrentContext()->NavWindow == ImGui::GetCurrentWindow() &&
           !ImGui::IsPopupOpen("",ImGuiPopupFlags_AnyPopup);
}

bool arrived(std::string_view key) {
    pushKey(key);
    const auto id = ImGui::GetID("##no");
    ImGui::PopID();
    return id == ImGui::GetCurrentContext()->NavJustMovedToId;
}

constexpr const char* optionList = "##opcoes";

bool pickButton(const std::string& label) {
    const bool pressed = ui::menuArrow(label.c_str(),ImGui::GetContentRegionAvail().x);
    if (pressed) ImGui::OpenPopup(optionList);
    return pressed;
}

const search::Entry* pickList(search::Box& box, const char* hint) {
    if (!listPopup(optionList,460)) return nullptr;
    const auto* chosen = box.draw(hint);
    ImGui::EndPopup();
    return chosen;
}

bool modes(bool animation) {
    bool changed = false;
    for (const bool on : {false,true}) {
        if (on) ImGui::SameLine(0,ui::px(2));
        if (ui::choice(on ? ICON_PERSON_STANDING "  Animação" : ICON_WORKFLOW "  Gameplay",animation == on))
            changed = animation != on;
        ImGui::SetItemTooltip("%s",on ? "Estados e transições que animam os personagens do projeto" :
                                        "Blueprints dos objetos e das regras da casa aberta");
    }
    return changed;
}

int toolRow(std::span<const Tool> items, float right) {
    constexpr const char* more = ICON_ELLIPSIS "##mais_botao";
    const float gap = ImGui::GetStyle().ItemSpacing.x;
    float total = 0;
    for (const auto& item : items) total += ui::buttonWidth(item.label)+gap;
    const bool all = ImGui::GetCursorPosX()+total <= right;
    std::size_t next = 0;
    int picked = -1;
    for (; next < items.size(); ++next) {
        const auto& item = items[next];
        if (!all && ImGui::GetCursorPosX()+ui::buttonWidth(item.label)+gap+ui::buttonWidth(more)+gap > right) break;
        ImGui::BeginDisabled(*item.why);
        if (ui::choice(item.label)) picked = static_cast<int>(next);
        ImGui::EndDisabled();
        if (*item.why) explain(item.why);
        else if (*item.hint) ImGui::SetItemTooltip("%s",item.hint);
        ImGui::SameLine();
    }
    if (next == items.size()) return picked;
    if (ui::choice(more)) ImGui::OpenPopup("##mais");
    if (ImGui::BeginPopup("##mais")) {
        for (; next < items.size(); ++next) {
            const auto& item = items[next];
            if (ImGui::MenuItem(item.label,nullptr,false,!*item.why)) picked = static_cast<int>(next);
            if (*item.why) explain(item.why);
        }
        ImGui::EndPopup();
    }
    ImGui::SameLine();
    return picked;
}
} // namespace graphui

float GraphSheet::scale() const { return ui::px(zoom); }

ImVec2 GraphSheet::screen(const Area& area, float x, float y) const {
    return {area.at.x+(x-panX)*scale(),area.at.y+(y-panY)*scale()};
}

ImVec2 GraphSheet::point(const Area& area, ImVec2 at) const {
    return {panX+(at.x-area.at.x)/scale(),panY+(at.y-area.at.y)/scale()};
}

// O ponto do quadro sob `anchor` continua no mesmo lugar da tela.
void GraphSheet::zoomTo(const Area& area, float value, ImVec2 anchor) {
    const float x = (anchor.x-area.at.x)/scale(), y = (anchor.y-area.at.y)/scale();
    const float old = zoom;
    zoom = std::clamp(value,.3f,2.f);
    panX += x-x*old/zoom;
    panY += y-y*old/zoom;
}

void GraphSheet::centerOn(ImVec2 size, float x, float y) {
    panX = x-size.x*.5f/scale();
    panY = y-size.y*.5f/scale();
}

void GraphSheet::fit(ImVec2 size, ImVec2 low, ImVec2 high) {
    const float edge = ui::px(80);
    zoom = std::clamp(std::min((size.x-edge)/ui::px(high.x-low.x),(size.y-edge)/ui::px(high.y-low.y)),.3f,1.f);
    centerOn(size,(low.x+high.x)*.5f,(low.y+high.y)*.5f);
}

void GraphSheet::navigate(const Area& area) {
    const auto& io = ImGui::GetIO();
    const bool over = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
    panning = ImGui::IsMouseDown(2) && (panning || (over && ImGui::IsMouseClicked(2)));
    if (panning) {
        panX -= io.MouseDelta.x/scale();
        panY -= io.MouseDelta.y/scale();
    }
    if (!over || (io.MouseWheel == 0 && io.MouseWheelH == 0)) return;
    if (io.KeyCtrl) return zoomTo(area,zoom*std::pow(1.15f,io.MouseWheel),io.MousePos);
    const float step = 48/zoom;
    panX -= step*(io.KeyShift ? io.MouseWheel : io.MouseWheelH);
    if (!io.KeyShift) panY -= step*io.MouseWheel;
}

void GraphSheet::ground(ImDrawList& list, const Area& whole, const Area& area) const {
    const ImVec2 far{area.at.x+area.size.x,area.at.y+area.size.y};
    list.AddRectFilled(area.at,far,ImGui::GetColorU32(skin::center));
    const float unit = scale();
    float step = 24*unit;
    while (step < ui::px(18)) step *= 2;
    const auto grid = ImGui::GetColorU32(skin::rgb(0x39434a));
    const auto first = [&](float start, float pan, float from) {
        const float zero = start-pan*unit;
        return zero+std::ceil((from-zero)/step)*step;
    };
    const float dot = std::max(1.f,ui::px(1));
    for (float y = first(whole.at.y,panY,area.at.y); y < far.y; y += step)
        for (float x = first(whole.at.x,panX,area.at.x); x < far.x; x += step) list.AddRectFilled({x,y},{x+dot,y+dot},grid);
}

void GraphSheet::wire(ImDrawList& list, ImVec2 a, ImVec2 b, ImU32 tint) const {
    const float unit = scale(), bend = std::max(34*unit,std::abs(b.x-a.x)*.45f);
    if (!ImGui::IsRectVisible({std::min(a.x,b.x-bend),std::min(a.y,b.y)-5},{std::max(a.x+bend,b.x),std::max(a.y,b.y)+5})) return;
    list.AddBezierCubic(a,{a.x+bend,a.y},{b.x-bend,b.y},b,tint,std::max(1.f,2*unit));
}

void GraphSheet::shell(ImDrawList& list, ImVec2 a, ImVec2 b, const Shell& look) const {
    const float unit = scale(), round = 2*unit;
    list.AddRectFilled(a,b,ImGui::GetColorU32(look.hovered ? skin::strip : skin::rgb(0x242a2f)),round);
    list.AddRectFilled(a,{b.x,a.y+headerHeight*unit},ImGui::GetColorU32(look.hovered ? skin::button : skin::rgb(0x2d343a)),round,
                       ImDrawFlags_RoundCornersTop);
    list.AddRectFilled(a,{b.x,a.y+2*unit},ImGui::GetColorU32(look.tone));
    list.AddRect(a,b,look.selected ? ImGui::GetColorU32(ui::accent) : look.edge,round,0,look.selected ? 2.f : 1.f);
    if (look.focused && !look.selected) {
        const float gap = ui::px(3);
        list.AddRect({a.x-gap,a.y-gap},{b.x+gap,b.y+gap},ImGui::GetColorU32(ImGuiCol_Text),round+gap,0,ui::px(2));
    }
}

using namespace graphui;
namespace {
using Json = nlohmann::json;
using Index = std::size_t;
constexpr Index missing = static_cast<Index>(-1);
constexpr float inset = 12, columnGap = 58; // Do quadro a 100%.

// A fonte da interface pode não ter ≠, ≤ e ≥; no quadro aparece a forma curta.
struct Operation { const char *symbol, *brief, *label; };
constexpr Operation operations[] = {
    {"=","a = b","Igual a"},{"≠","a != b","Diferente de"},{"<","a < b","Menor que"},
    {"≤","a <= b","Menor ou igual a"},{">","a > b","Maior que"},{"≥","a >= b","Maior ou igual a"}};
struct Kind { const char *name, *label; ImVec4 color; };
constexpr Kind kinds[] = {
    {"exec","Execução",{.93f,.9f,.82f,1}},{"number","Número",{.52f,.82f,.56f,1}},{"bool","Sim ou não",{.9f,.42f,.4f,1}},
    {"text","Texto",{.86f,.56f,.8f,1}},{"light","Luz",{.98f,.84f,.4f,1}},{"asset","Objeto",{.46f,.72f,.95f,1}},
    {"npc","NPC",{.72f,.62f,.95f,1}},{"lugar","Lugar",{.56f,.82f,.74f,1}},{"alvo","Alvo",{.76f,.92f,.28f,1}}};
// Donos e alvos que não são tipo de pino.
struct Owner { const char *name, *label; };
constexpr Owner owners[] = {{"switch","Interruptor"},{"object","Objeto vazio"},{"sound","Som"},{"regra","Regra da cena"},
                            {"door","Porta"}};
constexpr const char* variableTypes[] = {"number","bool","text"};
constexpr const char* referenceTypes[] = {"light","asset","npc","lugar","alvo"};
constexpr const char* poseNames[] = {
#define VENN_POSE(label, id) label,
#include "../catalog/poses.inc"
#undef VENN_POSE
};
constexpr const char* moodNames[] = {
#define VENN_MOOD(label, id) label,
#include "../catalog/moods.inc"
#undef VENN_MOOD
};
constexpr const char* gestureNames[] = {
#define VENN_GESTURE(label, gesture) label,
#include "../catalog/gestures.inc"
#undef VENN_GESTURE
};
constexpr const char* markKindNames[] = {
#define VENN_MARK_KIND(label, kind) label,
#include "../catalog/mark_kinds.inc"
#undef VENN_MARK_KIND
};
constexpr const char* bodyPartNames[] = {
#define VENN_BODY_PART(label, part) label,
#include "../catalog/body_parts.inc"
#undef VENN_BODY_PART
};
constexpr const char* bodySideNames[] = {
#define VENN_BODY_SIDE(label, side) label,
#include "../catalog/body_sides.inc"
#undef VENN_BODY_SIDE
};

// Lista fixa aceita por um pino de marca; vazia se o pino é livre.
std::span<const char* const> markNames(std::string_view type, std::string_view pin) {
    if (pin == "tipo" && (type == "npc.marcar" || type == "npc.limpar_marcas")) return markKindNames;
    if (type == "npc.marcar" && pin == "parte") return bodyPartNames;
    if (type == "npc.marcar" && pin == "lado") return bodySideNames;
    return {};
}

// Valor com que nasce um número do nó de marca: a mesma ferida que o inspetor do NPC acrescenta.
double markDefault(std::string_view pin) {
    return pin == "altura" ? .5 : pin == "raio" ? .06 : pin == "idade" ? 0. : 1.;
}

// Combo de uma lista fixa; `blank`, se houver, é a opção que tira o valor e devolve "".
std::optional<std::string> nameCombo(const char* id, const std::string& current, std::span<const char* const> names,
                                     const char* hint, const char* blank = nullptr) {
    std::optional<std::string> picked;
    if (ui::beginCombo(id,current.empty() ? (blank ? blank : hint) : current.c_str())) {
        if (blank && ImGui::Selectable(blank,current.empty())) picked = "";
        for (const char* name : names)
            if (ImGui::Selectable(name,current == name)) picked = name;
        ImGui::EndCombo();
    }
    return picked;
}

const Kind* kindOf(std::string_view name) {
    const auto it = std::ranges::find_if(kinds,[&](const Kind& kind) { return name == kind.name; });
    return it == std::end(kinds) ? nullptr : &*it;
}

const char* kindLabel(std::string_view name) {
    if (const auto* kind = kindOf(name)) return kind->label;
    const auto owner = std::ranges::find_if(owners,[&](const Owner& item) { return name == item.name; });
    return owner == std::end(owners) ? "Escolher tipo" : owner->label;
}

// Como cada espécie de nó aparece no quadro.
struct Look { const char *kind, *icon, *category; ImVec4 tone; };
const Look& nodeLook(std::string_view kind) {
    static constexpr Look looks[] = {{"event",ICON_ZAP,"Evento",skin::rgb(0xf2a878)},{"action",ICON_PLAY,"Ação",skin::rgb(0xc5ced3)},
        {"value",ICON_BRACES,"Valor",skin::rgb(0x8fb8f0)},{"",ICON_GIT_BRANCH,"Fluxo",skin::accent}};
    const auto it = std::ranges::find_if(looks,[&](const Look& look) { return kind == look.kind; });
    return it == std::end(looks) ? looks[3] : *it;
}

const Operation* operationOf(std::string_view symbol) {
    const auto it = std::ranges::find_if(operations,[&](const Operation& item) { return symbol == item.symbol; });
    return it == std::end(operations) ? nullptr : &*it;
}

bool reference(std::string_view type) {
    return std::ranges::any_of(referenceTypes,[&](const char* item) { return type == item; });
}

// Um alvo entra em qualquer pino de referência; os demais tipos, só no próprio.
bool joins(std::string_view from, std::string_view to) {
    return from == to || (from == "alvo" && reference(to));
}

// Parâmetro que serve de valor a um pino: o de alvo aceita qualquer referência.
bool holds(std::string_view pin, std::string_view parameter) {
    return pin == "alvo" ? reference(parameter) : pin == parameter;
}

// Erro de um nó ou de uma ligação, com a entrada de que ele fala e a correção.
void troubled(const char* error, std::string_view input, const char* fix) {
    issue(input.empty() ? error : (std::string(error)+' '+std::string(input)+'.').c_str());
    ImGui::TextWrapped("%s",fix);
}

void wrappedTooltip(const char* message) {
    if (ImGui::BeginItemTooltip()) {
        ImGui::PushTextWrapPos(ImGui::GetFontSize()*25);
        ImGui::TextUnformatted(message);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

// Os IDs vindos da autoria são texto literal, inclusive se contiverem "##".
bool choice(std::string_view label, bool selected, std::string_view detail = {}) {
    const auto origin = ImGui::GetCursorScreenPos();
    const float width = std::max(1.f,ImGui::GetContentRegionAvail().x);
    const float wrap = std::max(1.f,width-4);
    const float first = ImGui::CalcTextSize(label.data(),label.data()+label.size(),false,wrap).y;
    const float second = detail.empty() ? 0 :
        ImGui::CalcTextSize(detail.data(),detail.data()+detail.size(),false,wrap).y;
    const bool pressed = ImGui::Selectable("##opcao",selected,0,{width,first+second});
    if (ImGui::IsItemVisible()) {
        auto* list = ImGui::GetWindowDrawList();
        list->AddText(nullptr,0,origin,ImGui::GetColorU32(ImGuiCol_Text),label.data(),label.data()+label.size(),wrap);
        if (!detail.empty()) list->AddText(nullptr,0,{origin.x,origin.y+first},ImGui::GetColorU32(ImGuiCol_TextDisabled),
            detail.data(),detail.data()+detail.size(),wrap);
    }
    return pressed;
}

bool namePopup(const char* popup, const char* prompt, std::string& draft, const Json& used,
               const std::string* original = nullptr) {
    if (!ImGui::BeginPopup(popup)) return false;
    ImGui::TextUnformatted(prompt);
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    const bool enter = inputText("##nome","",draft,ui::px(240),ImGuiInputTextFlags_EnterReturnsTrue);
    const bool same = original && draft == *original;
    const bool duplicate = !same && used.contains(draft);
    if (duplicate) issue("Este ID já existe.");
    const bool invalid = duplicate || same || draft.empty();
    ImGui::BeginDisabled(invalid);
    const bool apply = ImGui::Button("Confirmar") || (enter && !invalid);
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Cancelar") || apply) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    return apply;
}

std::string nextNodeId(const Json& nodes) {
    for (Index i = nodes.size()+1;; ++i) {
        auto id = "no_" + std::to_string(i);
        if (std::none_of(nodes.begin(),nodes.end(),[&](const Json& n) { return text(n,"id") == id; })) return id;
    }
}

// Uma ligação termina em "nó.pino"; o ID do nó pode ter pontos.
std::string_view nodeOf(std::string_view endpoint) {
    const auto dot = endpoint.rfind('.');
    return dot == endpoint.npos ? std::string_view{} : endpoint.substr(0,dot);
}

std::string endpointOf(std::string_view node, std::string_view pin) {
    std::string result(node);
    return result.append(".").append(pin);
}

bool touches(const Json& edge, std::string_view id) {
    return edge.is_array() && std::ranges::any_of(edge,[&](const Json& end) { return nodeOf(text(end)) == id; });
}

bool flag(const Json& object, const char* key) {
    const auto* value = field(object,key).get_ptr<const Json::boolean_t*>();
    return value && *value;
}

bool literal(const Json& value, std::string_view type) {
    return (type == "number" && value.is_number()) || (type == "bool" && value.is_boolean()) ||
        (type == "text" && value.is_string());
}

Json initial(std::string_view type) {
    if (type == "bool") return false;
    if (type == "text") return "";
    return 0.;
}

// Variável com um valor só para todos os blueprints da partida.
bool shared(const Json& variable) { return text(variable,"escopo") == "partida"; }

struct Limits { double low, high; };

// Faixa aceita por um pino de número. As do NPC são as mesmas de scene/blueprint.py.
std::optional<Limits> limitsOf(std::string_view type, std::string_view pin, const Json& spec) {
    if (const auto& low = field(spec,"min"); low.is_number()) return Limits{low.get<double>(),spec.at("max").get<double>()};
    if (type == "npc.derrubar" && pin == "forca") return Limits{0,300};
    if (type != "npc.marcar") return {};
    if (pin == "raio") return Limits{.01,.4};
    return Limits{0,1};
}

bool usesVariable(const Json& entry) {
    for (const char* side : {"inputs","outputs"})
        for (const auto& pin : field(entry,side)) if (text(pin,"type") == "variavel") return true;
    return false;
}

// Campo do valor fixo de um pino ou variável; devolve verdadeiro quando o usuário o altera.
bool valueInput(Json& value, std::string_view type, const std::optional<Limits>& limits = {}, float width = -1) {
    ImGui::SetNextItemWidth(width);
    if (type == "number") {
        double number = value.is_number() ? value.get<double>() : 0;
        const bool changed = ImGui::InputDouble("##valor",&number,0,0,"%.6g") && std::isfinite(number);
        if (limits) ImGui::SetItemTooltip("De %g a %g.",limits->low,limits->high);
        if (changed) value = limits ? std::clamp(number,limits->low,limits->high) : number;
        return changed;
    }
    if (type == "bool") {
        bool changed = false;
        if (ui::beginCombo("##valor",!value.is_boolean() ? "Sem valor" : value.get<bool>() ? "Sim" : "Não")) {
            for (const bool option : {true,false}) {
                if (!ImGui::Selectable(option ? "Sim" : "Não",value.is_boolean() && value.get<bool>() == option)) continue;
                value = option;
                changed = true;
            }
            ImGui::EndCombo();
        }
        return changed;
    }
    auto edited = text(value);
    if (!inputText("##valor","",edited)) return false;
    value = std::move(edited);
    return true;
}

const char* typeChoice(std::span<const char* const> options, std::string_view current) {
    const char* selected = nullptr;
    ImGui::SetNextItemWidth(-1);
    if (ui::beginCombo("##tipo",kindLabel(current))) {
        for (const auto* option : options)
            if (ImGui::Selectable(kindLabel(option),current == option) && current != option) selected = option;
        ImGui::EndCombo();
    }
    return selected;
}

// Lista de tipos de nó por grupo, para criar e para trocar.
const std::string* nodeChoice(const Json& catalog, std::string_view current = {}) {
    const std::string* selected = nullptr;
    for (auto first = catalog.begin(); first != catalog.end(); ++first) {
        const auto& group = text(*first,"group");
        if (std::any_of(catalog.begin(),first,[&](const Json& entry) { return text(entry,"group") == group; })) continue;
        ImGui::SeparatorText(group.c_str());
        for (auto it = first; it != catalog.end(); ++it) {
            if (text(*it,"group") != group) continue;
            pushKey(it.key());
            if (choice(text(*it,"title"),it.key() == current) && it.key() != current) selected = &it.key();
            ImGui::PopID();
        }
    }
    return selected;
}

// Deixa no nó só os campos do tipo dele e preenche os valores fixos que faltam.
void fitNode(Json& node, const Json& entry) {
    auto& values = node["values"];
    if (!values.is_object()) values = Json::object();
    const auto& inputs = field(entry,"inputs");
    for (auto it = values.begin(); it != values.end();) {
        const auto& type = text(field(inputs,it.key()),"type");
        it = literal(*it,type) || (reference(type) && it->is_string()) ? std::next(it) : values.erase(it);
    }
    const auto& kind = text(node,"type");
    for (auto it = inputs.begin(); it != inputs.end(); ++it) {
        const auto& type = text(*it,"type");
        const bool mark = kind == "npc.marcar";
        // Entrada opcional sem valor usa o padrão do nó.
        if (values.contains(it.key()) || (!flag(*it,"required") && !mark)) continue;
        if (type == "number") {
            const auto limits = limitsOf(kind,it.key(),*it);
            const double value = mark ? markDefault(it.key()) : 1;
            values[it.key()] = limits ? std::clamp(value,limits->low,limits->high) : value;
        } else if (type == "text" && markNames(kind,it.key()).empty() && !it->contains("options")) values[it.key()] = "";
    }
    if (!usesVariable(entry)) node.erase("variavel");
    const auto& choices = field(entry,"operations");
    if (choices.empty()) node.erase("operacao");
    else if (std::ranges::find(choices,field(node,"operacao")) == choices.end()) node["operacao"] = choices[0];
}

// Parâmetros ficam em `refs` e variáveis ajustáveis em `values` dos vínculos deste grafo.
void updateBindingKeys(Json& bindings, const char* table, const std::string& graph, const std::string& oldKey,
                       const std::string* newKey) {
    if (!bindings.is_object()) return;
    for (auto& binding : bindings) {
        if (text(binding,"graph") != graph) continue;
        auto entries = binding.find(table);
        if (entries == binding.end() || !entries->is_object()) continue;
        const auto old = entries->find(oldKey);
        if (old == entries->end()) {
            if (newKey) entries->erase(*newKey);
            continue;
        }
        if (newKey) (*entries)[*newKey] = std::move(*old);
        entries->erase(old);
    }
}

void updateBindings(Json& d, const char* table, const std::string& graph, const std::string& oldKey,
                    const std::string* newKey) {
    updateBindingKeys(d.at("bindings"),table,graph,oldKey,newKey);
    for (auto& prefab : d.at("prefabs")) updateBindingKeys(prefab.at("bindings"),table,graph,oldKey,newKey);
}

// Botões e janelas de renomear e remover uma linha; `renamed` indica que `draft` traz o ID novo.
bool renameOrRemove(const std::string& key, const Json& used, std::string& draft, bool& renamed) {
    if (ImGui::SmallButton("Renomear")) {
        draft = key;
        ImGui::OpenPopup("##renomear");
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Remover")) ImGui::OpenPopup("##remover");
    renamed = namePopup("##renomear","Novo ID",draft,used,&key);
    bool remove = false;
    if (ImGui::BeginPopup("##remover")) {
        ImGui::TextUnformatted("Remover também dos nós e objetos que usam?");
        if ((remove = ImGui::Button("Remover"))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    return remove || renamed;
}

std::string_view houseOf(std::string_view id) {
    const auto slash = id.find('/');
    return slash == id.npos ? std::string_view{} : id.substr(0,slash);
}

// Só faz sentido ligar outro objeto, cujo blueprint tenha o evento que recebe a ligação.
bool connectable(const Json& d, const Json& entities, const std::string& owner, const std::string& id) {
    if (id == owner || houseOf(id) != houseOf(owner) || text(field(entities,id),"kind") != "asset") return false;
    const auto& nodes = field(field(d.at("graphs"),text(field(d.at("bindings"),id),"graph")),"nodes");
    return nodes.is_array() && std::ranges::any_of(nodes,[](const Json& node) {
        return text(node,"type") == "objeto.ligado";
    });
}

// O parâmetro escolhe o objeto de um nó Ligar objeto.
bool connects(const Json& graph, const std::string& parameter) {
    return std::ranges::any_of(graph.at("nodes"),[&](const Json& node) {
        return text(node,"type") == "objeto.ligar" && text(field(field(node,"values"),"objeto")) == parameter;
    });
}

std::string_view entityName(const Json& entity, const std::string& id) {
    const auto& name = text(entity,"name");
    if (!name.empty()) return name;
    return std::string_view(id).substr(id.rfind('/')+1);
}

// Eventos dizem que tipo de objeto o blueprint aceita: a mesma regra do validador.
GraphEditor::Refusal refusedFor(const Json& graph, const Json& types, std::string_view kind) {
    bool events = false;
    for (const auto& node : graph.at("nodes")) {
        const auto& entry = field(types,text(node,"type"));
        if (text(entry,"kind") != "event") continue;
        events = true;
        if (const auto& target = text(entry,"target"); !target.empty() && target != kind)
            return {std::string("reage a ")+kindLabel(target)+", e não a "+kindLabel(kind),
                    std::string("Vincule um blueprint feito para ")+kindLabel(kind)+", ou abra este e troque o evento "+
                    text(entry,"title")+'.'};
    }
    if (events) return {};
    return {"não tem nó de evento","Abra o blueprint e acrescente um evento: é ele que diz quando a sequência começa."};
}

bool bindable(std::string_view kind) { return kind == "switch" || kind == "asset" || kind == "npc" || kind == "regra"; }
GraphEditor::Refusal unbindable() {
    return {"só objeto, interruptor, NPC e regra da cena aceitam blueprint",
            "Use uma regra da cena e escolha esta peça como referência dela."};
}

// Criatura solta da cena: o alvo `criatura/<id>` é chave de `creatures`. Sem `casa`, ela serve a qualquer uma.
constexpr std::string_view creaturePrefix = "criatura/";
bool looseCreature(const Json& d, const std::string& owner, const std::string& target) {
    if (!target.starts_with(creaturePrefix)) return false;
    const auto& creature = field(field(d,"creatures"),target.substr(creaturePrefix.size()));
    const auto& home = text(creature,"casa");
    return creature.is_object() && (home.empty() || home == houseOf(owner));
}
// `linking`: o parâmetro escolhe o objeto de um nó Ligar objeto.
bool accepts(const Json& d, const Json& entities, std::string_view type, bool linking, const std::string& owner,
             const std::string& target) {
    if (linking) return connectable(d,entities,owner,target);
    if (type == "alvo" && looseCreature(d,owner,target)) return true;
    const auto house = houseOf(owner);
    const auto& kind = text(field(entities,target),"kind");
    if (house.empty() || houseOf(target) != house || kind.empty()) return false;
    if (type == "lugar") return kind == "asset" || kind == "object" || kind == "npc" || kind == "switch";
    return type == "alvo" || kind == type;
}

const char* lacking(std::string_view type) {
    return type == "asset" ? "Falta escolher um objeto" : type == "light" ? "Falta escolher uma luz" :
           type == "npc" ? "Falta escolher um NPC" : type == "alvo" ? "Falta escolher um alvo" : "Falta escolher um lugar";
}

const char* unusable(std::string_view type, bool linking) {
    return linking ? "O objeto não existe, é de outra casa ou não tem um blueprint que receba ligação" :
           type == "asset" ? "O objeto não existe ou não pertence a esta casa" :
           type == "light" ? "A luz não existe ou não pertence a esta casa" :
           type == "npc" ? "O NPC não existe ou não pertence a esta casa" :
           type == "alvo" ? "O alvo não existe ou não pertence a esta casa" :
                            "O lugar não existe, é de outra casa ou não tem o tipo certo";
}

// Vínculos de um grafo em todas as casas e nos prefabs.
template<class Visit>
void eachBinding(Json& d, const std::string& graph, Visit&& visit) {
    const auto scan = [&](Json& bindings) {
        for (auto it = bindings.begin(); it != bindings.end();)
            it = text(*it,"graph") == graph && visit(*it) ? bindings.erase(it) : std::next(it);
    };
    scan(d.at("bindings"));
    for (auto& prefab : d.at("prefabs")) scan(prefab.at("bindings"));
}

Index users(const Json& d, const std::string& graph) {
    const auto count = [&](const Json& bindings) {
        return static_cast<Index>(std::ranges::count_if(bindings,[&](const Json& b) { return text(b,"graph") == graph; }));
    };
    Index total = count(d.at("bindings"));
    for (const auto& prefab : d.at("prefabs")) total += count(prefab.at("bindings"));
    return total;
}

std::string usage(const Json& d, const std::string& graph) {
    return plural(users(d,graph),"sem uso","uso","usos");
}

Json emptyGraph() {
    return {{"formato",2},{"nodes",Json::array()},{"edges",Json::array()},
            {"parameters",Json::object()},{"variables",Json::object()}};
}

// Falas escritas para o NPC, com ou sem categoria.
std::vector<const Json*> speeches(const Json& d, const std::string& id) {
    std::vector<const Json*> lines;
    const auto& npc = field(field(d,"npcs"),id);
    for (const auto& category : field(npc,"categories"))
        for (const auto& line : field(category,"lines")) lines.push_back(&line);
    for (const auto& line : field(npc,"uncategorized")) lines.push_back(&line);
    return lines;
}

// Objetos que este vínculo liga a partir dos próprios eventos ou, com `received`, ao ser ligado por outro.
std::vector<std::string_view> targets(const Json& graph, const Json& types, const Json& refs, bool received) {
    std::vector<std::string_view> reached, found;
    const auto add = [](std::vector<std::string_view>& list, std::string_view value) {
        if (std::ranges::find(list,value) == list.end()) list.push_back(value);
    };
    for (const auto& node : graph.at("nodes")) {
        const auto& type = text(node,"type");
        if (text(field(types,type),"kind") == "event" && (type == "objeto.ligado") == received) add(reached,text(node,"id"));
    }
    // Tudo o que roda depois do evento conta, mesmo com esperas e condições no meio.
    for (Index i = 0; i < reached.size(); ++i) {
        const auto from = reached[i];
        for (const auto& edge : graph.at("edges")) if (nodeOf(text(edge[0])) == from) add(reached,nodeOf(text(edge[1])));
    }
    for (const auto& node : graph.at("nodes"))
        if (text(node,"type") == "objeto.ligar" && std::ranges::find(reached,text(node,"id")) != reached.end())
            add(found,text(field(refs,text(field(field(node,"values"),"objeto")))));
    return found;
}

// Caminhos que voltam ao objeto de partida. O primeiro passo pode vir de qualquer evento dele; os
// seguintes, só do evento que recebe a ligação. Cada conjunto de objetos aparece uma vez.
std::vector<std::vector<std::string_view>> loops(const std::map<std::string_view,std::array<std::vector<std::string_view>,2>>& links) {
    std::vector<std::vector<std::string_view>> result;
    std::set<std::vector<std::string_view>> known;
    for (const auto& [start,own] : links) {
        std::map<std::string_view,std::string_view> parent;
        std::vector<std::string_view> queue;
        const auto visit = [&](std::string_view from, const std::vector<std::string_view>& next) {
            for (const auto to : next) if (links.contains(to) && parent.emplace(to,from).second) queue.push_back(to);
        };
        for (const auto& next : own) visit(start,next);
        for (Index i = 0; i < queue.size() && !parent.contains(start); ++i) {
            const auto from = queue[i];
            visit(from,links.at(from)[1]);
        }
        if (!parent.contains(start)) continue;
        std::vector<std::string_view> path{start};
        for (auto at = parent.at(start); at != start; at = parent.at(at)) path.push_back(at);
        std::reverse(path.begin()+1,path.end());
        auto members = path;
        std::ranges::sort(members);
        if (known.insert(std::move(members)).second) result.push_back(std::move(path));
    }
    return result;
}

// Ícone de quem pode ter um blueprint, pelo tipo.
const char* kindIcon(std::string_view kind) {
    constexpr std::pair<std::string_view,const char*> icons[]{{"npc",ICON_USER},{"light",ICON_LIGHTBULB},{"sound",ICON_AUDIO_LINES},
        {"switch",ICON_TOGGLE_RIGHT},{"asset",ICON_BOX},{"object",ICON_TARGET},{"door",ICON_DOOR_OPEN}};
    const auto it = std::ranges::find(icons,kind,&std::pair<std::string_view,const char*>::first);
    return it == std::end(icons) ? ICON_WORKFLOW : it->second;
}

bool row(std::string_view label, bool selected, const std::string& note, const char* icon) {
    return ui::row(std::string(label).c_str(),selected,{.icon = icon,.note = note.c_str()});
}

constexpr const char* wholeScene = "Para a cena inteira";

// Prontos que servem ao dono `id`, seguidos dos que viram uma regra da casa dele. Os de outro tipo de dono ficam de fora.
std::vector<search::Entry> readyFor(const Json& d, const Json& ready, const std::string& id, std::string_view kind) {
    std::map<std::string_view,std::string> placed; // Pronto e a regra desta casa que já o usa.
    for (const auto& [owner,binding] : d.at("bindings").items()) {
        const auto& rule = field(field(d,"rules"),owner);
        if (!rule.is_object() || houseOf(owner) != houseOf(id)) continue;
        const auto& origin = field(field(d,"origins"),text(binding,"graph"));
        if (origin.is_object()) placed.try_emplace(text(origin,"blueprint"),entityName(rule,owner));
    }
    const bool ruled = kind == "regra";
    const std::string own = ruled ? "Para esta regra" : kind == "npc" ? "Para este NPC" :
                            kind == "switch" ? "Para este interruptor" : "Para este objeto";
    std::vector<search::Entry> entries;
    for (const auto& entry : ready) {
        const auto& owner = text(entry,"dono");
        if (owner != kind && owner != "regra") continue;
        const bool rule = owner == "regra";
        search::Entry item{.id=text(entry,"id"),.label=text(entry,"titulo"),.group=rule && !ruled ? wholeScene : own,
                           .topic=rule ? text(entry,"grupo") : "",.about=text(entry,"descricao")};
        std::string asked;
        for (const auto& reference : field(entry,"refs")) asked += (asked.empty() ? "" : ", ")+text(reference,"titulo");
        if (!asked.empty()) item.about += "\n\nDepois de pôr, escolha: "+asked+".";
        if (const auto found = placed.find(item.id); rule && found != placed.end()) {
            item.note = "já na casa";
            item.about += "\n\nA regra \""+found->second+"\" desta casa já usa este pronto.";
        } else if (rule && !ruled) item.about += "\n\nVira uma regra da casa e vale para a cena inteira.";
        entries.push_back(std::move(item));
    }
    std::ranges::stable_sort(entries,{},[&](const search::Entry& e) { return std::pair(e.group == wholeScene,search::fold(e.topic)); });
    return entries;
}
} // namespace

void GraphEditor::Board::clear() {
    nodes.clear();
    pins.clear();
    links.clear();
    order.clear();
}

std::size_t GraphEditor::Board::findNode(std::string_view id) const {
    if (id.empty()) return missing;
    const auto it = std::lower_bound(order.begin(),order.end(),id,
        [&](Index index, std::string_view key) { return nodes[index].id < key; });
    if (it == order.end() || nodes[*it].id != id ||
        (it+1 != order.end() && nodes[*(it+1)].id == id)) return missing;
    return *it;
}

std::size_t GraphEditor::Board::findPin(std::string_view endpoint, bool output) const {
    const auto index = findNode(nodeOf(endpoint));
    if (index == missing) return missing;
    const auto name = endpoint.substr(endpoint.rfind('.')+1);
    const auto& node = nodes[index];
    const auto first = node.firstPin+(output ? node.inputs : 0), last = first+(output ? node.outputs : node.inputs);
    for (auto i = first; i < last; ++i) if (pins[i].name == name) return i;
    return missing;
}

void GraphEditor::Board::describe(const Json& graph, const Json& types) {
    clear();
    const auto& variables = graph.at("variables");
    for (const auto& node : graph.at("nodes")) {
        const auto& entry = field(types,text(node,"type"));
        const auto &variable = text(node,"variavel"), &symbol = text(node,"operacao");
        const auto* operation = operationOf(symbol);
        const auto& id = text(node,"id");
        const auto first = pins.size();
        const auto add = [&](const char* side, bool output) {
            const auto& specs = field(entry,side);
            const auto begin = pins.size();
            for (auto it = specs.begin(); it != specs.end(); ++it) {
                std::string_view type = text(*it,"type");
                if (type == "variavel") type = text(field(variables,variable),"tipo");
                pins.push_back({it.key(),type,nodes.size(),headerHeight+rowHeight*(static_cast<float>(pins.size()-begin)+.5f),
                    output,flag(*it,"required"),0,false});
            }
            return pins.size()-begin;
        };
        const auto inputs = add("inputs",false), outputs = add("outputs",true);
        nodes.push_back({id,entry.is_object() ? text(entry,"title") : text(node,"type"),
            !variable.empty() ? std::string_view(variable) : operation ? operation->brief :
                std::string_view(symbol.empty() ? id : symbol),
            text(entry,"kind"),0,0,headerHeight+rowHeight*static_cast<float>(std::max(inputs,outputs))+6,
            first,inputs,outputs,nullptr,nullptr,{},false,false});
    }
    order.resize(nodes.size());
    std::iota(order.begin(),order.end(),Index{0});
    std::ranges::sort(order,{},[&](Index i) { return nodes[i].id; });
    for (Index i = 1; i < order.size(); ++i) {
        auto &a = nodes[order[i-1]], &b = nodes[order[i]];
        if (a.id != b.id) continue;
        a.error = b.error = "Outro nó usa o mesmo ID, e as ligações ficam ambíguas.";
        a.fix = b.fix = "Remova um dos dois e refaça as ligações dele.";
    }
    connect(graph.at("edges"));
    check(graph,types);
    cycles();
    arrange(graph.at("nodes"));
}

void GraphEditor::Board::connect(const Json& edges) {
    for (const auto& edge : edges) {
        Link link{findPin(text(edge[0]),true),findPin(text(edge[1]),false),nullptr,"Remova a ligação no inspetor do nó."};
        if (link.from == missing || link.to == missing) link.error = "A ligação usa um nó ou pino que não existe.";
        else {
            const auto& type = pins[link.to].type;
            ++pins[link.from].links;
            if (!joins(pins[link.from].type,type)) {
                link.error = "Os pinos ligados têm tipos diferentes.";
                link.fix = "Remova a ligação no inspetor do nó e ligue dois pinos da mesma cor.";
            } else if (++pins[link.to].links > 1 && type != "exec") {
                link.error = "Esta entrada já recebe outro valor.";
                link.fix = "Remova uma das duas ligações no inspetor do nó.";
            } else if (std::ranges::any_of(links,[&](const Link& old) { return old.from == link.from && old.to == link.to; }))
                link.error = "Ligação duplicada.";
        }
        links.push_back(link);
    }
}

void GraphEditor::Board::check(const Json& graph, const Json& types) {
    const auto& items = graph.at("nodes");
    for (Index i = 0; i < nodes.size(); ++i) {
        auto& view = nodes[i];
        const auto& node = items[i];
        const auto& type = text(node,"type");
        const auto& entry = field(types,type);
        if (view.error) continue;
        const auto refuse = [&](const char* error, const char* fix) { view.error = error, view.fix = fix; };
        if (!entry.is_object()) refuse("Este tipo de nó não existe mais.","Troque o tipo no inspetor do nó, ou remova o nó.");
        else if (usesVariable(entry) && !graph.at("variables").contains(text(node,"variavel")))
            refuse("Falta a variável.","Escolha-a no inspetor do nó; se não houver nenhuma, crie em Variáveis.");
        else if (const auto& choices = field(entry,"operations");
                 !choices.empty() && std::ranges::find(choices,field(node,"operacao")) == choices.end())
            refuse("Falta a operação.","Escolha-a no inspetor do nó.");
        for (Index p = view.firstPin; p < view.firstPin+view.inputs && !view.error; ++p) {
            const auto& pin = pins[p];
            const auto& value = field(field(node,"values"),pin.name);
            const auto& spec = field(field(entry,"inputs"),pin.name);
            const auto& options = field(spec,"options");
            const auto limits = pin.type == "number" ? limitsOf(type,pin.name,spec) : std::nullopt;
            const auto known = [&](auto&& names) {
                return std::ranges::any_of(names,[&](const char* name) { return text(value) == name; });
            };
            constexpr const char *unlisted = "Valor fora da lista na entrada", *pick = "Escolha um valor da lista dessa entrada.";
            if (value.is_null()) {
                if (pin.required && !pin.links)
                    refuse("Falta preencher a entrada",reference(pin.type) ? "Escolha um parâmetro nela, ou ligue um alvo." :
                                                                            "Escreva um valor nela, ou ligue a saída de outro nó.");
            } else if (reference(pin.type)) {
                if (!holds(pin.type,text(field(graph.at("parameters"),text(value)))))
                    refuse("Parâmetro do tipo errado na entrada","Escolha outro nela, ou crie em Parâmetros um do tipo pedido.");
            } else if (!literal(value,pin.type)) refuse("Valor do tipo errado na entrada","Preencha de novo essa entrada.");
            else if (limits && (value.get<double>() < limits->low || value.get<double>() > limits->high))
                refuse("Valor fora da faixa na entrada","Mude o número no inspetor do nó, que mostra a faixa aceita.");
            else if (!options.empty() && std::ranges::find(options,value) == options.end() &&
                     !(flag(spec,"actions") && actions && actions->contains(text(value)))) refuse(unlisted,pick);
            else if (pin.name == "segundos" && (view.kind == "event" ? value.get<double>() <= 0 : value.get<double>() < 0))
                refuse("Tempo inválido na entrada",view.kind == "event" ? "Use um tempo maior que zero." : "Use zero ou mais segundos.");
            else if (type == "npc.movimento" && pin.name == "estado" && text(value).empty())
                refuse("Falta preencher a entrada","Escolha Normal ou um estado do movimento do NPC.");
            else if ((type == "npc.animar" && pin.name == "pose" && !known(poseNames)) ||
                     (type == "npc.expressao" && pin.name == "humor" && !known(moodNames)) ||
                     (type == "npc.gesto" && pin.name == "gesto" && !known(gestureNames)) ||
                     (!markNames(type,pin.name).empty() && !known(markNames(type,pin.name)))) refuse(unlisted,pick);
            if (view.error) view.detail = pin.name;
        }
    }
}

// Descarta aos poucos quem não recebe ou não entrega valor; o que sobra está preso num ciclo.
void GraphEditor::Board::cycles() {
    std::vector<char> live(nodes.size(),true);
    // Eventos, ações e fluxos guardam o que entregam ao executar: só nós de valor dependem uns dos outros.
    const auto carries = [&](const Link& link) {
        return !link.error && pins[link.from].type != "exec" && nodes[pins[link.from].node].kind == "value";
    };
    if (std::ranges::none_of(links,carries)) return;
    for (bool changed = true; changed;) {
        changed = false;
        for (Index i = 0; i < nodes.size(); ++i) {
            if (!live[i]) continue;
            bool in = false, out = false;
            for (const auto& link : links) {
                if (!carries(link)) continue;
                const auto from = pins[link.from].node, to = pins[link.to].node;
                in |= to == i && live[from];
                out |= from == i && live[to];
            }
            if (in && out) continue;
            live[i] = false;
            changed = true;
        }
    }
    for (Index i = 0; i < nodes.size(); ++i)
        if (live[i] && !nodes[i].error) {
            nodes[i].error = "O valor depende dele mesmo.";
            nodes[i].fix = "Remova uma das ligações deste ciclo.";
        }
}

// Nós sem posição ficam em colunas pela ordem de execução, abaixo dos que já foram posicionados.
void GraphEditor::Board::arrange(const Json& items) {
    const auto placed = [&](Index i) { return field(items[i],"x").is_number() && field(items[i],"y").is_number(); };
    bool loose = false;
    for (Index i = 0; i < nodes.size(); ++i) {
        if (placed(i)) {
            nodes[i].x = field(items[i],"x").get<float>();
            nodes[i].y = field(items[i],"y").get<float>();
        } else loose = true;
    }
    if (!loose) return;
    std::vector<graphlayout::Card> cards;
    cards.reserve(nodes.size());
    for (Index i = 0; i < nodes.size(); ++i) cards.push_back({nodes[i].x,nodes[i].y,nodes[i].height,placed(i),nodes[i].kind == "value"});
    std::vector<graphlayout::Wire> wires;
    wires.reserve(links.size());
    for (const auto& link : links) if (!link.error) wires.push_back({pins[link.from].node,pins[link.to].node});
    graphlayout::columns(cards,wires,{inset,cardWidth,columnGap,rowHeight});
    for (Index i = 0; i < nodes.size(); ++i) {
        nodes[i].x = cards[i].x;
        nodes[i].y = cards[i].y;
    }
}

// Grava a posição automática antes de uma edição, para o quadro não se rearranjar sozinho.
void GraphEditor::Board::place(Json& items) const {
    for (Index i = 0; i < nodes.size(); ++i) {
        if (field(items[i],"x").is_number() && field(items[i],"y").is_number()) continue;
        items[i]["x"] = std::round(nodes[i].x);
        items[i]["y"] = std::round(nodes[i].y);
    }
}

GraphEditor::Refusal GraphEditor::refusal(const Json& d, const Json& types, const Json& entities, const std::string& id,
                                          const std::string& graph) {
    const auto& kind = text(field(entities,id),"kind");
    if (!bindable(kind)) return unbindable();
    const auto found = d.at("graphs").find(graph);
    if (found == d.at("graphs").end()) return {"não existe mais","Escolha outro ou desvincule."};
    return refusedFor(*found,types,kind);
}

GraphEditor::Refusal GraphEditor::refusal(const Json& ready, const Json& types, const Json& entities, const std::string& id) {
    const auto &kind = text(field(entities,id),"kind"), &owner = text(ready,"dono");
    if (!bindable(kind)) return unbindable();
    if (owner == kind) return refusedFor(ready.at("graph"),types,kind);
    return {std::string("é para ")+kindLabel(owner),
            owner == "regra" ? "Use-o numa regra da cena." : std::string("Selecione antes a peça do tipo ")+kindLabel(owner)+'.'};
}

void GraphEditor::bind(Json& d, const std::string& id, const std::string& graph) {
    d.at("bindings")[id] = {{"graph",graph},{"refs",Json::object()}};
}

std::vector<std::string> movementStates(const Json& d, const Json& movements, const std::string& npc) {
    std::vector<std::string> out;
    if (!movements.is_object()) return out;
    const auto& motion = field(d,"motion");
    const std::string model = text(field(field(d,"npcs"),npc),"model");
    std::string movId = text(field(motion,npc),"movement");
    if (movId.empty() && !model.empty()) movId = text(field(motion,model),"movement");
    if (movId.empty() || !movements.contains(movId)) return out;
    const auto& states = field(movements.at(movId),"states");
    if (!states.is_array()) return out;
    for (const auto& state : states) {
        const std::string& name = text(state,"name");
        if (!name.empty()) out.push_back(name);
    }
    return out;
}

std::vector<Problem> GraphEditor::problems(const Json& d, const Json& types, const Json& entities,
                                           std::string_view house, const Json& movements) const {
    std::vector<Problem> found;
    const auto report = [&](std::string target, std::string message, std::string fix, std::string section = {}) {
        found.push_back({Problem::Level::Error,std::move(target),std::move(message),std::move(fix),std::move(section)});
    };
    const auto& graphs = d.at("graphs");
    Board scan;
    scan.actions = &field(d,"actions");
    std::set<std::string_view> broken; // Grafos com erro próprio: as ligações entre objetos ficam para depois.
    std::map<std::string_view,std::pair<std::string_view,const Json*>> common; // Variáveis da partida, com o primeiro grafo que as usa.
    for (auto it = graphs.begin(); it != graphs.end(); ++it) {
        const auto target = "blueprint:"+it.key(), title = "Blueprint "+it.key();
        const auto& variables = it->at("variables");
        for (auto v = variables.begin(); v != variables.end(); ++v) {
            if (!shared(*v)) continue;
            const auto& [other,first] = common.try_emplace(v.key(),it.key(),&*v).first->second;
            if (field(*v,"tipo") != field(*first,"tipo") || field(*v,"valor") != field(*first,"valor"))
                report(target,title+": a variável "+v.key()+" vale para a partida toda, mas está diferente em "+std::string(other)+'.',
                       "Deixe iguais o tipo e o valor inicial, ou dê outro nome a uma delas.");
        }
        scan.describe(*it,types);
        const auto failed = [](const auto& part) { return part.error != nullptr; };
        if (std::ranges::any_of(scan.nodes,failed) || std::ranges::any_of(scan.links,failed)) broken.insert(it.key());
        for (const auto& node : scan.nodes) {
            if (!node.error) continue;
            auto message = title+", nó "+std::string(node.title)+" ("+std::string(node.id)+"): "+node.error;
            if (!node.detail.empty()) message.append(" ").append(node.detail).append(".");
            report(target+'/'+std::string(node.id),std::move(message),node.fix);
        }
        for (Index i = 0; i < scan.links.size(); ++i) {
            if (!scan.links[i].error) continue;
            const auto &from = text(graphs.at(it.key()).at("edges")[i][0]), &to = text(graphs.at(it.key()).at("edges")[i][1]);
            const auto node = scan.findNode(nodeOf(to)) != missing ? nodeOf(to) :
                              scan.findNode(nodeOf(from)) != missing ? nodeOf(from) : std::string_view{};
            report(node.empty() ? target : target+'/'+std::string(node),
                   title+", "+from+" para "+to+": "+scan.links[i].error,scan.links[i].fix);
        }
    }
    if (house.empty()) return found;

    const auto& bindings = d.at("bindings");
    std::map<std::string_view,std::array<std::vector<std::string_view>,2>> links;
    for (auto it = bindings.begin(); it != bindings.end(); ++it) {
        const auto& id = it.key();
        if (houseOf(id) != house) continue;
        const auto& name = text(*it,"graph");
        const auto& entity = field(entities,id);
        const auto graph = graphs.find(name);
        if (graph == graphs.end()) {
            report(id,"O blueprint "+name+" não existe mais.","Escolha outro ou desvincule.","Blueprint");
            continue;
        }
        if (!entity.is_object()) {
            report("blueprint:"+name,id+" saiu da cena, mas continua ligado a "+name+'.',
                   "Abra o blueprint e use Desvincular em Quem usa.");
            continue;
        }
        const auto title = std::string(entityName(entity,id))+", blueprint "+name+": ";
        const auto refused = refusal(d,types,entities,id,name);
        if (!refused.empty()) report(id,title+"ele "+refused.why+'.',refused.fix,"Blueprint");
        const auto &refs = field(*it,"refs"), &variables = graph->at("variables"), &parameters = graph->at("parameters");
        for (auto p = parameters.begin(); p != parameters.end(); ++p) {
            const auto &type = text(*p), &target = text(field(refs,p.key()));
            const bool linking = connects(*graph,p.key());
            if (target.empty()) report(id,title+lacking(type)+" para "+p.key()+'.',"Escolha na seção Blueprint desta peça.","Blueprint");
            else if (!accepts(d,entities,type,linking,id,target))
                report(id,title+unusable(type,linking)+'.',"Escolha outra referência para "+p.key()+" na seção Blueprint.","Blueprint");
        }
        if (refused.empty() && !broken.contains(name)) for (const bool received : {false,true}) {
            auto& next = links[id][received];
            next = targets(*graph,types,refs,received);
            std::erase_if(next,[&](std::string_view to) { return !connectable(d,entities,id,std::string(to)); });
        }
        for (auto r = refs.begin(); r != refs.end(); ++r)
            if (!parameters.contains(r.key())) report(id,title+"sobrou a referência "+r.key()+", que ele não usa mais.",
                                                      "Use Remover referência na seção Blueprint.","Blueprint");
        const auto& values = field(*it,"values");
        for (auto v = values.begin(); v != values.end(); ++v) {
            const auto& variable = field(variables,v.key());
            if (!flag(variable,"ajustavel") || !literal(*v,text(variable,"tipo")))
                report(id,title+"sobrou o ajuste "+v.key()+", que ele não usa mais.",
                       "Use Remover ajuste na seção Blueprint.","Blueprint");
        }
        // Sem assuntos, a conversa para o blueprint durante a partida. A entrada ligada só se conhece quando o dono é o NPC.
        for (const auto& node : graph->at("nodes")) {
            if (text(node,"type") != "conversa.abrir") continue;
            const auto& parameter = text(field(field(node,"values"),"npc"));
            const auto& npc = !parameter.empty() ? text(field(refs,parameter)) : text(entity,"kind") == "npc" ? id : parameter;
            const auto lines = speeches(d,npc);
            if (!field(d,"npcs").contains(npc) || std::ranges::any_of(lines,[](const Json* line) { return !text(*line,"title").empty(); }))
                continue;
            report(npc,std::string(entityName(field(entities,npc),npc))+", blueprint "+name+(lines.empty() ?
                   ": não há falas, e a conversa não teria assuntos." : ": nenhuma fala tem título, e a conversa não teria assuntos."),
                   lines.empty() ? "Em Falas, crie uma categoria e, nela, uma fala com título para cada assunto." :
                                   "Em Falas, dê um título a cada fala que o jogador pode pedir.","Falas");
            break;
        }
        for (const auto& node : graph->at("nodes")) {
            if (text(node,"type") != "npc.falar") continue;
            const auto& speech = field(field(node,"values"),"fala");
            const auto& npc = text(field(refs,text(field(field(node,"values"),"npc"))));
            if (!speech.is_string() || !field(d,"npcs").contains(npc)) continue;
            const auto lines = speeches(d,npc);
            const auto count = [&](const char* key) {
                return std::ranges::count_if(lines,[&](const Json* line) { return text(*line,key) == text(speech); });
            };
            auto matching = count("id");
            if (!matching) matching = count("title");
            if (matching == 1) continue;
            const auto& person = field(entities,npc);
            report("blueprint:"+name+'/'+text(node,"id"),
                   "Blueprint "+name+", nó "+text(node,"id")+": "+(text(speech).empty() ? "falta escolher a fala." :
                   std::string(entityName(person,npc))+(matching ? " tem mais de uma fala " : " não tem a fala ")+text(speech)+'.'),
                   matching ? "Dê títulos diferentes às falas do NPC e escolha de novo no nó." :
                              "Escolha a fala no inspetor do nó, ou crie no NPC uma com esse título.");
        }
        for (const auto& node : graph->at("nodes")) {
            if (text(node,"type") != "npc.movimento") continue;
            const auto& stateVal = field(field(node,"values"),"estado");
            const auto& npc = text(field(refs,text(field(field(node,"values"),"npc"))));
            if (!stateVal.is_string() || !field(d,"npcs").contains(npc)) continue;
            const std::string& stateName = text(stateVal);
            if (stateName == "Normal") continue;
            const auto states = movementStates(d,movements,npc);
            if (std::ranges::find(states,stateName) != states.end()) continue;
            const auto& person = field(entities,npc);
            report("blueprint:"+name+'/'+text(node,"id"),
                   stateName.empty() ? ("Blueprint "+name+", nó "+text(node,"id")+": falta escolher o estado.") :
                   ("Blueprint "+name+", nó "+text(node,"id")+": "+std::string(entityName(person,npc))+" não tem o movimento "+stateName+'.'),
                   "Escolha outro estado no nó, ou crie este no painel Movimento do NPC.");
        }
    }
    for (const auto& path : loops(links)) {
        std::string sequence;
        const auto name = [&](std::string_view id) {
            const std::string key(id);
            return std::string(entityName(field(entities,key),key));
        };
        for (const auto id : path) sequence += name(id)+" > ";
        report(std::string(path.front()),"Ligação circular: "+sequence+name(path.front())+'.',
               "Troque o objeto ligado em um deles, na seção Blueprint.","Blueprint");
    }
    return found;
}

void GraphEditor::open(const std::string& graph, std::string_view node) {
    if (graphId != graph) {
        graphId = graph;
        nodeId.clear();
        pendingOutput.clear();
        before = nullptr;
        connectionMessage = nullptr;
        framing = true;
    }
    if (node.empty()) return;
    nodeId = node;
    framing = false;
    centering = true;
}

void GraphEditor::rest(bool escaped) {
    placed = false; // A imagem da cena não tem canto no outro quadro.
    pendingOutput.clear();
    escapeUsed = escaped;
}

bool GraphEditor::cancelConnection() {
    if (std::exchange(escapeUsed,false)) return true;
    if (!before.is_null()) return cancelMove = true;
    if (pendingOutput.empty()) return false;
    pendingOutput.clear();
    connectionMessage = nullptr;
    return true;
}

Area GraphEditor::preview(const Workspace& workspace) const {
    const auto& center = workspace.center;
    if (!placed || center.size.x < ui::px(700)) return {};
    // Múltiplos de 16 e 9: a proporção é exata e o tamanho muda pouco com a janela.
    const float unit = std::floor(center.size.x*.28f/16), title = std::floor(ui::px(30));
    const ImVec2 size{unit*16,unit*9};
    if (center.size.y < title+size.y+ui::px(160)) return {};
    return {{std::floor(center.at.x+center.size.x-size.x-ui::px(14)),std::floor(center.at.y+title)},size};
}

void GraphEditor::spawnAt(const Area& area, const Area& hole, bool cursor) {
    const auto mouse = ImGui::GetIO().MousePos;
    if (cursor && area.contains(mouse) && !hole.contains(mouse)) {
        const auto at = point(area,mouse);
        spawnX = at.x;
        spawnY = at.y;
    } else {
        const float width = hole.size.x > 0 ? hole.at.x-area.at.x : area.size.x;
        spawnX = panX+width*.5f/scale()-cardWidth*.5f;
        spawnY = panY+area.size.y*.5f/scale()-headerHeight;
    }
    picking = true;
}

void GraphEditor::addNode(Json& graph, const Json& types, const std::string& type) {
    auto& items = graph.at("nodes");
    board.place(items);
    nodeId = nextNodeId(items);
    Json node{{"id",nodeId},{"type",type},{"x",std::round(spawnX)},{"y",std::round(spawnY)}};
    fitNode(node,field(types,type));
    items.push_back(std::move(node));
}

void GraphEditor::removeNode(Json& graph) {
    auto& items = graph.at("nodes");
    auto& edges = graph.at("edges");
    board.place(items);
    edges.erase(std::remove_if(edges.begin(),edges.end(),[&](const Json& edge) { return touches(edge,nodeId); }),edges.end());
    eraseAt(items,board.findNode(nodeId));
    if (nodeOf(pendingOutput) == nodeId) pendingOutput.clear();
    nodeId.clear();
    connectionMessage = nullptr;
}

GraphEditor::Reply GraphEditor::draw(Json& d, const Json& types, const Workspace& workspace, const Json& entities,
                                     const Json& ready, std::string_view house, const std::string& chosen,
                                     const Json& movements) {
    Reply reply;
    constexpr auto panel = ui::fixed & ~ImGuiWindowFlags_NoScrollbar;
    constexpr const char *left = "##blueprint_lista", *top = "##blueprint_ferramentas", *middle = "##blueprint_quadro",
                         *right = "##blueprint_no";
    // A lista pode abrir por cima do quadro; clicar nele não a cobre.
    constexpr auto base = ui::fixed | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoBringToFrontOnFocus;
    ImGui::PushID(this);
    if (house.empty()) {
        object.clear();
        placed = false;
        for (const auto& [id,area] : {std::pair{left,&workspace.outline},{right,&workspace.inspector}})
            if (region(id,*area,ui::fixed)) ImGui::End();
        if (strip(top,workspace.tools)) {
            if (modes(false)) reply.kind = Reply::Animation;
            ImGui::End();
        }
        if (region(middle,workspace.center,base)) {
            if (invite(workspace.center,"Um blueprint é ligado aos objetos de uma casa. Nenhuma está aberta.","Escolher uma casa"))
                reply.kind = Reply::Open;
            ImGui::End();
        }
        ImGui::PopID();
        return reply;
    }
    auto& graphs = d.at("graphs");
    const auto follow = [&] {
        // Desfazer pode ter levado embora o grafo ou o vínculo.
        if (!graphs.contains(graphId)) open({});
        object = !graphId.empty() && entities.contains(chosen) && text(field(d.at("bindings"),chosen),"graph") == graphId ? chosen : "";
        placed = !object.empty() && text(field(entities,object),"kind") != "regra";
    };
    follow();
    if (region(left,workspace.outline,panel)) {
        list(d,types,entities,ready,house,chosen,reply);
        ImGui::End();
    }
    dialogs(d,workspace.center);
    follow();

    const auto found = graphs.find(graphId);
    Json* graph = found == graphs.end() ? nullptr : &*found;
    board.clear();
    board.actions = &field(d,"actions");
    if (graph) {
        board.describe(*graph,types);
        if (board.findNode(nodeId) == missing) nodeId.clear();
        if (board.findPin(pendingOutput,true) == missing) pendingOutput.clear();
    }
    const auto& bindings = d.at("bindings");
    bool used = false;
    for (auto it = bindings.begin(); graph && !used && it != bindings.end(); ++it)
        used = houseOf(it.key()) == house && text(*it,"graph") == graphId;
    tools(workspace,graph,types,used,reply);

    const auto& area = workspace.center;
    const auto hole = preview(workspace);
    owner = object.empty() ? std::string{} : std::string(entityName(field(entities,object),object));
    const auto& io = ImGui::GetIO();
    if (graph && !io.KeyCtrl && !io.KeyShift && !io.KeyAlt && !io.WantTextInput && !ImGui::IsAnyItemActive() &&
        !ImGui::IsPopupOpen("",ImGuiPopupFlags_AnyPopup)) {
        if (ImGui::IsKeyPressed(ImGuiKey_Space,false)) spawnAt(area,hole,true);
        else if (ImGui::IsKeyPressed(ImGuiKey_Delete,false) && !nodeId.empty()) {
            removeNode(*graph);
            board.describe(*graph,types);
            reply.record = true;
        }
    }
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,{0,0});
    // O quadro tem deslocamento próprio; o ImGui não deve rolar a janela ao focar um cartão.
    if (graph && area.size.x > 0 && area.size.y > 0) ImGui::SetNextWindowContentSize({1,1});
    const bool shown = region(middle,area,base | ImGuiWindowFlags_NoBackground);
    ImGui::PopStyleVar();
    if (shown) {
        if (graph) canvas(area,hole,*graph,types,reply);
        else {
            ImGui::GetWindowDrawList()->AddRectFilled(area.at,{area.at.x+area.size.x,area.at.y+area.size.y},
                                                      ImGui::GetColorU32(skin::center));
            if (invite(area,graphs.empty() ? "Nenhum blueprint ainda. Ele diz o que acontece quando um objeto é acionado." :
                                             "Escolha um blueprint na lista ou crie outro.","Novo blueprint")) dialog = Dialog::Create;
        }
        if (hole.size.x > 0) header(area,hole,entities,reply);
        ImGui::End();
        if (graph && area.size.x > ui::px(260))
            if (const float wanted = ui::zoomer("##blueprint_zoom",area,zoom)) zoomTo(area,wanted,area.middle());
    }
    if (region(right,workspace.inspector,panel)) {
        if (graph) inspector(d,*graph,types,movements,reply);
        ImGui::End();
    }
    board.clear();
    ImGui::PopID();
    return reply;
}

void GraphEditor::dialogs(Json& d, const Area& center) {
    constexpr const char *create = "##novo_blueprint", *rename = "##renomear_blueprint", *remove = "##apagar_blueprint";
    auto& graphs = d.at("graphs");
    if (const auto asked = std::exchange(dialog,Dialog::None); asked != Dialog::None) {
        draftName = asked == Dialog::Rename ? graphId : "";
        ImGui::OpenPopup(asked == Dialog::Create ? create : asked == Dialog::Rename ? rename : remove);
    }
    const auto place = [&] { ImGui::SetNextWindowPos(center.middle(),ImGuiCond_Appearing,{.5f,.5f}); };
    place();
    if (namePopup(create,"Nome do novo blueprint",draftName,graphs)) {
        graphs[draftName] = emptyGraph();
        open(draftName);
    }
    if (graphId.empty()) return;
    place();
    if (namePopup(rename,"Novo nome",draftName,graphs,&graphId)) {
        eachBinding(d,graphId,[&](Json& binding) {
            binding["graph"] = draftName;
            return false;
        });
        graphs[draftName] = std::move(graphs.at(graphId));
        if (const auto origins = d.find("origins"); origins != d.end() && origins->contains(graphId)) {
            (*origins)[draftName] = std::move(origins->at(graphId));
            origins->erase(graphId);
        }
        graphs.erase(graphId);
        graphId = draftName;
    }
    place();
    if (!ImGui::BeginPopup(remove)) return;
    ImGui::Text("Apagar %s?",graphId.c_str());
    if (const auto count = users(d,graphId))
        ImGui::TextUnformatted(plural(count,"","vínculo some, com as referências e os ajustes.",
                                      "vínculos somem, com as referências e os ajustes.").c_str());
    if (ImGui::Button("Apagar")) {
        eachBinding(d,graphId,[](Json&) { return true; });
        if (const auto origins = d.find("origins"); origins != d.end()) {
            origins->erase(graphId);
            if (origins->empty()) d.erase("origins");
        }
        graphs.erase(graphId);
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancelar")) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

GraphEditor::Reply GraphEditor::rules(const Json& d, std::string_view house, const std::string& chosen) {
    Reply reply;
    const auto& rules = field(d,"rules");
    bool any = false;
    for (auto it = rules.begin(); it != rules.end(); ++it) {
        if (houseOf(it.key()) != house) continue;
        any = true;
        const auto& graph = text(field(d.at("bindings"),it.key()),"graph");
        pushKey(it.key());
        const auto name = entityName(*it,it.key());
        const bool automatic = flag(*it,"auto");
        if (ui::row(std::string(name).c_str(),it.key() == chosen,{.icon = ICON_WORKFLOW,
                .note = graph.empty() ? "sem blueprint" : automatic ? "ligada" : "",.tint = automatic ? ui::accent : skin::dim}))
            reply = {.kind=Reply::Select,.object=it.key()};
        ImGui::SetItemTooltip("%s\nBlueprint: %s",automatic ? "Vale em toda partida." : "Só vale na ocorrência que a citar.",
                              graph.empty() ? "nenhum" : graph.c_str());
        ImGui::PopID();
    }
    if (!any) ImGui::TextWrapped("Uma regra da cena usa um blueprint sem pertencer a um objeto.");
    ImGui::Dummy({0,ui::px(1)});
    if (ImGui::Button(ICON_PLUS "  Nova regra",{-FLT_MIN,0}))
        reply = {.kind=Reply::Arrange,.action={{"op","create_rule"},{"house",std::string(house)}}};
    return reply;
}

GraphEditor::Reply GraphEditor::rule(const Json& d, const std::string& id) {
    Reply reply;
    const auto& item = field(field(d,"rules"),id);
    const auto& current = text(item,"name");
    const auto change = [&](const char* key, Json value) {
        reply = {.kind=Reply::Arrange,.action={{"op","rule"},{"id",id},{key,std::move(value)}}};
    };
    pushKey(id);
    auto name = current;
    ui::label("Nome");
    inputText("##nome_da_regra","Nome",name);
    const bool left = ImGui::IsItemDeactivatedAfterEdit(), blank = name.find_first_not_of(" \t") == name.npos;
    if (blank) issue("A regra precisa de um nome.");
    else if (left && name != current) change("name",std::move(name));
    bool automatic = flag(item,"auto");
    if (ui::checkbox("Sempre ligada",&automatic)) change("auto",automatic);
    ImGui::SetItemTooltip("Desligada, a regra só vale na ocorrência que a citar.");
    if (!automatic) ImGui::TextWrapped("Só vale na ocorrência que a citar.");
    if (ImGui::Button("Apagar regra")) reply = {.kind=Reply::Arrange,.action={{"op","remove"},{"id",id}}};
    ImGui::SetItemTooltip("Tira a regra, o vínculo e as propriedades dela. O blueprint fica no projeto.");
    ImGui::PopID();
    return reply;
}

void GraphEditor::list(Json& d, const Json& types, const Json& entities, const Json& ready, std::string_view house,
                       const std::string& chosen, Reply& reply) {
    const auto& graphs = d.at("graphs");
    auto& bindings = d.at("bindings");
    const float edge = ImGui::GetStyle().WindowPadding.x, side = ImGui::GetFrameHeight();
    ui::title("Blueprints");
    ImGui::SameLine(ImGui::GetWindowWidth()-edge-side);
    if (ui::choice(ICON_PLUS "##novo",false,{side,0})) dialog = Dialog::Create;
    ImGui::SetItemTooltip("Novo blueprint");
    ImGui::SetNextItemWidth(-FLT_MIN);
    inputText("##filtro",ICON_SEARCH "  Buscar blueprint",filter);
    // As linhas vão de borda a borda; a margem fica dentro delas.
    ImGui::SetNextWindowSizeConstraints({0,0},{FLT_MAX,std::max(ui::px(200),ImGui::GetWindowHeight()*.42f)});
    ImGui::SetCursorPosX(0);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,{edge,ui::px(2)});
    const bool listing = ImGui::BeginChild("##blueprints",{ImGui::GetWindowWidth()-(ImGui::GetScrollMaxY() > 0 ? ImGui::GetStyle().ScrollbarSize : 0),0},
                                           ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::PopStyleVar();
    if (listing) {
        const auto words = search::fold(filter);
        const std::string* next = nullptr;
        bool any = false;
        for (auto it = graphs.begin(); it != graphs.end(); ++it) {
            if (!search::matches(it.key(),words)) continue;
            any = true;
            pushKey(it.key());
            if (row(it.key(),it.key() == graphId,usage(d,it.key()),ICON_WORKFLOW) && it.key() != graphId) next = &it.key();
            ImGui::PopID();
        }
        if (!any) ImGui::TextDisabled("%s",graphs.empty() ? "Nenhum blueprint ainda." : "Nenhum nome corresponde.");
        if (next) {
            open(*next);
            // Abre já com um objeto em que as referências e os ajustes possam ser vistos.
            for (auto it = bindings.begin(); it != bindings.end(); ++it) {
                if (houseOf(it.key()) != house || text(*it,"graph") != graphId || !entities.contains(it.key())) continue;
                reply.kind = Reply::Select;
                reply.object = it.key();
                break;
            }
        }
    }
    ImGui::EndChild();
    if (!graphId.empty()) {
        const float half = std::floor((ImGui::GetContentRegionAvail().x-ImGui::GetStyle().ItemSpacing.x)*.5f);
        if (ImGui::Button(ICON_PENCIL "  Renomear",{half,0})) dialog = Dialog::Rename;
        ImGui::SameLine();
        if (ImGui::Button(ICON_TRASH_2 "  Apagar",{half,0})) dialog = Dialog::Remove;
    }
    if (ui::section("Regras da cena")) {
        const auto take = [&](Reply asked) {
            if (asked.kind != Reply::None || asked.record) reply = std::move(asked);
        };
        auto asked = rules(d,house,chosen);
        if (asked.kind == Reply::Select)
            if (const auto& name = text(field(bindings,asked.object),"graph"); graphs.contains(name)) open(name);
        take(std::move(asked));
        if (text(field(entities,chosen),"kind") == "regra") {
            ImGui::Spacing();
            take(rule(d,chosen));
            if (object != chosen) take(section(d,types,entities,ready,chosen)); // Senão, o vínculo está mais abaixo.
        }
    }
    if (graphId.empty()) return;

    if (ui::section("Quem usa")) {
        Index here = 0;
        std::string gone;
        for (auto it = bindings.begin(); it != bindings.end(); ++it) {
            const auto& id = it.key();
            if (houseOf(id) != house || text(*it,"graph") != graphId) continue;
            ++here;
            pushKey(id);
            const auto& entity = field(entities,id);
            if (!entity.is_object()) {
                issue("O dono deste vínculo saiu da cena:");
                ImGui::TextWrapped("%s",id.c_str());
                if (ImGui::SmallButton("Desvincular")) gone = id;
            } else if (row(entityName(entity,id),id == object,kindLabel(text(entity,"kind")),kindIcon(text(entity,"kind")))) {
                reply.kind = Reply::Select;
                reply.object = id;
            } else wrappedTooltip(id.c_str());
            ImGui::PopID();
        }
        if (!gone.empty()) {
            bindings.erase(gone);
            reply.record = true;
        }
        const auto all = users(d,graphId)+(gone.empty() ? 0 : 1);
        if (!all) ImGui::TextWrapped("Nada usa este blueprint.");
        else if (all > here) ImGui::TextWrapped("%s",plural(all-here,"","vínculo em outra casa ou prefab.",
                                                          "vínculos em outras casas ou prefabs.").c_str());
        const auto& graph = graphs.at(graphId);
        const bool open = std::ranges::any_of(std::array{"asset","switch","npc","regra"},[&](const char* kind) {
            return refusedFor(graph,types,kind).empty();
        });
        ImGui::BeginDisabled(!open);
        if (ImGui::Button("Vincular a mais um",{-FLT_MIN,0})) {
            std::vector<search::Entry> entries;
            for (auto it = entities.begin(); it != entities.end(); ++it) {
                const auto& kind = text(*it,"kind");
                const auto& current = text(field(bindings,it.key()),"graph");
                if (!bindable(kind) || current == graphId || !refusedFor(graph,types,kind).empty()) continue;
                entries.push_back({.id=it.key(),.label=std::string(entityName(*it,it.key())),
                    .detail=current.empty() ? it.key() : "troca "+current+" e limpa as escolhas dele",.note=kindLabel(kind),
                    .extra=it.key()+' '+text(*it,"resource")});
            }
            box.open(std::move(entries));
            ImGui::OpenPopup("##vincular_objeto");
        }
        ImGui::EndDisabled();
        if (!open) ImGui::TextWrapped("Adicione eventos de um só tipo de dono: eles dizem quem pode usar este blueprint.");
        if (listPopup("##vincular_objeto",520)) {
            if (const auto* entry = box.draw("Objeto, interruptor, NPC ou regra desta casa")) {
                reply.kind = Reply::Bind;
                reply.object = entry->id;
                reply.graph = graphId;
            }
            ImGui::EndPopup();
        }
    }
    if (ui::section(object.empty() || placed ? "Neste objeto" : "Nesta regra")) {
        if (object.empty()) ImGui::TextWrapped("Escolha em Quem usa o dono que terá as referências e os ajustes mostrados aqui.");
        else {
            ImGui::TextWrapped("%s",std::string(entityName(field(entities,object),object)).c_str());
            pushKey(object);
            binding(d,types,entities,object,false,reply);
            ImGui::PopID();
        }
    }
    parameters(d,types);
    variables(d);
}

void GraphEditor::parameters(Json& d, const Json& types) {
    auto& graph = d.at("graphs").at(graphId);
    auto& parameters = graph.at("parameters");
    ImGui::PushID("parametros");
    if (heading("Parâmetros","Novo parâmetro")) {
        draftName.clear();
        ImGui::OpenPopup("##novo_parametro");
    }
    if (namePopup("##novo_parametro","ID do parâmetro",draftName,parameters)) parameters[draftName] = referenceTypes[0];
    if (parameters.empty())
        ImGui::TextWrapped("Um parâmetro é a luz, o objeto, o NPC, o lugar ou outro alvo que cada dono escolhe ao usar este blueprint.");
    for (auto it = parameters.begin(); it != parameters.end(); ++it) {
        const auto key = it.key();
        pushKey(key);
        ImGui::Spacing();
        ImGui::TextWrapped("%s",key.c_str());
        if (const auto* type = typeChoice(referenceTypes,text(*it))) {
            *it = type;
            updateBindings(d,"refs",graphId,key,nullptr); // A escolha antiga era de outro tipo.
        }
        bool rename = false;
        const bool changed = renameOrRemove(key,parameters,draftName,rename);
        ImGui::PopID();
        if (!changed) continue;
        updateBindings(d,"refs",graphId,key,rename ? &draftName : nullptr);
        for (auto& node : graph.at("nodes")) {
            const auto& inputs = field(field(types,text(node,"type")),"inputs");
            for (auto pin = inputs.begin(); pin != inputs.end(); ++pin) {
                if (!reference(text(*pin,"type")) || text(field(field(node,"values"),pin.key())) != key) continue;
                if (rename) node["values"][pin.key()] = draftName;
                else node["values"].erase(pin.key());
            }
        }
        if (rename) parameters[draftName] = std::move(*it);
        parameters.erase(key);
        break;
    }
    ImGui::PopID();
}

void GraphEditor::variables(Json& d) {
    auto& graph = d.at("graphs").at(graphId);
    auto& variables = graph.at("variables");
    ImGui::PushID("variaveis");
    if (heading("Variáveis","Nova variável")) {
        draftName.clear();
        ImGui::OpenPopup("##nova_variavel");
    }
    if (namePopup("##nova_variavel","ID da variável",draftName,variables))
        variables[draftName] = Json{{"tipo",variableTypes[0]},{"valor",initial(variableTypes[0])},{"ajustavel",false}};
    if (variables.empty())
        ImGui::TextWrapped("Uma variável guarda um valor que os nós leem e gravam. Cada dono tem a sua, a menos que ela valha para a partida toda.");
    for (auto it = variables.begin(); it != variables.end(); ++it) {
        const auto key = it.key();
        auto& variable = *it;
        // As variáveis da partida com este nome, nos outros grafos.
        const auto twins = [&](auto&& visit) {
            for (auto& other : d.at("graphs")) {
                const auto twin = other.at("variables").find(key);
                if (&other != &graph && twin != other.at("variables").end() && shared(*twin)) visit(*twin);
            }
        };
        const auto match = [](Json& to, const Json& from) {
            to["tipo"] = from.at("tipo");
            to["valor"] = from.at("valor");
        };
        pushKey(key);
        ImGui::Spacing();
        ImGui::TextWrapped("%s",key.c_str());
        bool edited = false;
        if (const auto* type = typeChoice(variableTypes,text(variable,"tipo"))) {
            variable["tipo"] = type;
            variable["valor"] = initial(type);
            updateBindings(d,"values",graphId,key,nullptr);
            edited = true;
        }
        ImGui::TextUnformatted("Valor inicial");
        edited |= valueInput(variable["valor"],text(variable,"tipo"));
        bool whole = shared(variable), adjustable = flag(variable,"ajustavel");
        ImGui::BeginDisabled(whole);
        if (ui::checkbox("Ajustar em cada objeto",&adjustable)) {
            variable["ajustavel"] = adjustable;
            if (!adjustable) updateBindings(d,"values",graphId,key,nullptr);
        }
        ImGui::EndDisabled();
        if (whole) explain("O valor é um só para a partida toda.");
        if (ui::checkbox("Vale para a partida toda",&whole)) {
            if (whole) {
                variable["escopo"] = "partida";
                variable["ajustavel"] = false;
                updateBindings(d,"values",graphId,key,nullptr);
                twins([&](const Json& twin) { match(variable,twin); });
            } else variable.erase("escopo");
        } else if (edited && whole) twins([&](Json& twin) { match(twin,variable); });
        wrappedTooltip("O mesmo nome vale o mesmo em todos os blueprints que o marcam assim. Mudar o tipo ou o valor inicial aqui muda em todos.");
        bool rename = false;
        const bool changed = renameOrRemove(key,variables,draftName,rename);
        ImGui::PopID();
        if (!changed) continue;
        updateBindings(d,"values",graphId,key,rename ? &draftName : nullptr);
        for (auto& node : graph.at("nodes")) {
            if (text(node,"variavel") != key) continue;
            if (rename) node["variavel"] = draftName;
            else node.erase("variavel");
        }
        if (rename) variables[draftName] = std::move(variable);
        variables.erase(key);
        break;
    }
    ImGui::PopID();
}

void GraphEditor::tools(const Workspace& workspace, Json* graph, const Json& types, bool used, Reply& reply) {
    const auto& area = workspace.tools;
    if (!strip("##blueprint_ferramentas",area)) return;
    enum { Add, Order, Frame, Show };
    const float inset = ImGui::GetCursorPosX(), gap = ImGui::GetStyle().ItemSpacing.x;
    constexpr const char* closed = "Abra um blueprint primeiro.";
    const char* vacant = board.nodes.empty() ? "O quadro está vazio." : "";
    const Tool items[] = {
        {ICON_PLUS "  Adicionar nó",graph ? "" : closed,"Espaço"},{ICON_LAYOUT_GRID "  Organizar",vacant,""},
        {ICON_SCAN "  Enquadrar",vacant,""},
        {ICON_BOX "  Mostrar na Cena",placed ? "" : object.empty() ? "Escolha um objeto em Quem usa." :
                                                                     "Uma regra não tem lugar na cena.",""}};
    const char* test = area.size.x < ui::px(780) ? ICON_PLAY "  Testar" : ICON_PLAY "  Testar este blueprint";
    const float right = area.size.x-inset-ui::buttonWidth(test)-ui::px(6);
    if (modes(false)) reply.kind = Reply::Animation;
    ImGui::SameLine(0,2*gap);
    if (graph) {
        const std::string name = std::string(ICON_WORKFLOW "  ")+graphId;
        const float space = std::min(ui::buttonWidth(name.c_str()),(right-ImGui::GetCursorPosX())*.32f);
        ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign,{0,.5f});
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize,0);
        ImGui::PushStyleColor(ImGuiCol_Text,skin::chosen);
        for (const auto part : {ImGuiCol_Button,ImGuiCol_ButtonHovered}) ImGui::PushStyleColor(part,skin::selection);
        if (ImGui::Button((name+"###aberto").c_str(),{space,0})) framing = true;
        ImGui::PopStyleColor(3);
        ImGui::PopStyleVar(2);
        ImGui::SetItemTooltip("%s\nEnquadra o blueprint inteiro",graphId.c_str());
        ImGui::SameLine(0,2*gap);
    }
    const int picked = toolRow(items,right);
    ImGui::SameLine(std::max(right,ImGui::GetCursorPosX()));
    ImGui::BeginDisabled(!used);
    if (ui::primary(test)) reply.kind = Reply::Test;
    ImGui::EndDisabled();
    explain(!graph ? closed : used ? "Confere a cena e começa o jogo, sem gravar." : "Nada nesta casa usa este blueprint.");
    ImGui::End();

    if (picked == Add) spawnAt(workspace.center,preview(workspace),false);
    if (picked == Frame) framing = true;
    if (picked == Show) reply.kind = Reply::Show;
    if (picked == Order) {
        auto& nodes = graph->at("nodes");
        for (auto& node : nodes) {
            node.erase("x");
            node.erase("y");
        }
        board.describe(*graph,types);
        board.place(nodes);
        framing = reply.record = true;
    }
}

void GraphEditor::canvas(const Area& area, const Area& hole, Json& graph, const Json& types, Reply& reply) {
    auto& items = graph.at("nodes");
    auto& edges = graph.at("edges");
    const auto& io = ImGui::GetIO();
    const bool escape = ImGui::IsKeyPressed(ImGuiKey_Escape,false);
    if (!before.is_null()) {
        if (cancelMove || escape) {
            items = std::exchange(before,nullptr);
            ImGui::ClearActiveID();
            board.describe(graph,types);
        } else if (!ImGui::IsMouseDown(0)) before = nullptr;
    }
    cancelMove = false;
    if (holdingPin && escape) pendingOutput.clear();
    holdingPin = false;
    if (ImGui::IsMouseClicked(0)) connectionMessage = nullptr;
    if (hole.size.x > 0) ImGui::SetWindowHitTestHole(ImGui::GetCurrentWindow(),hole.at,hole.size);

    const float freeWidth = hole.size.x > 0 ? hole.at.x-area.at.x : area.size.x;
    const auto center = [&](float x, float y) { centerOn({freeWidth,area.size.y},x,y); };
    if (framing) {
        float x0 = 0, y0 = 0, x1 = cardWidth, y1 = headerHeight;
        for (Index i = 0; i < board.nodes.size(); ++i) {
            const auto& n = board.nodes[i];
            x0 = i ? std::min(x0,n.x) : n.x;
            y0 = i ? std::min(y0,n.y) : n.y;
            x1 = i ? std::max(x1,n.x+cardWidth) : n.x+cardWidth;
            y1 = i ? std::max(y1,n.y+n.height) : n.y+n.height;
        }
        fit({freeWidth,area.size.y},{x0,y0},{x1,y1});
    } else if (const auto index = centering ? board.findNode(nodeId) : missing; index != missing) {
        const auto& n = board.nodes[index];
        center(n.x+cardWidth*.5f,n.y+n.height*.5f);
    }
    framing = centering = false;

    navigate(area);
    const float unit = scale();
    const float right = area.at.x+area.size.x, bottom = area.at.y+area.size.y;
    auto& nav = *ImGui::GetCurrentContext();
    auto* window = ImGui::GetCurrentWindow();
    const bool keyboard = (io.ConfigFlags & ImGuiConfigFlags_NavEnableKeyboard) != 0;
    const bool navFocused = steering();
    // Ajusta antes de enviar os retângulos de foco, só quando a navegação chega a outro cartão.
    if (navFocused && nav.NavJustMovedToId != 0) {
        for (Index i = 0; i < board.nodes.size(); ++i) {
            const auto& node = board.nodes[i];
            if (!arrived(node.id) || board.findNode(node.id) != i) continue;
            const auto a = screen(area,node.x,node.y);
            const ImVec2 b{a.x+cardWidth*unit,a.y+node.height*unit};
            const bool underPreview = hole.size.x > 0 && b.x > hole.at.x && a.x < hole.at.x+hole.size.x &&
                b.y > hole.at.y && a.y < hole.at.y+hole.size.y;
            if (underPreview || a.x < area.at.x || a.y < area.at.y || b.x > right || b.y > bottom)
                center(node.x+cardWidth*.5f,node.y+node.height*.5f);
            break;
        }
    }
    const Index output = board.findPin(pendingOutput,true);
    Index removeEdge = missing, connectTo = missing, moving = missing, focused = missing;
    // Soltar um arraste sem ligar desiste da ligação; o clique simples a mantém.
    const bool dropped = ImGui::IsMouseReleased(0) && io.MouseDragMaxDistanceSqr[0] > 36;
    bool refused = false;
    for (Index i = 0; i < board.nodes.size(); ++i) {
        auto& node = board.nodes[i];
        const ImVec2 a = screen(area,node.x,node.y), size{cardWidth*unit,node.height*unit};
        // Com ID repetido o nó não pode ser apontado por uma ligação nem pelo inspetor.
        const bool addressable = board.findNode(node.id) == i;
        const bool selected = addressable && nodeId == node.id;
        // O arraste continua fora da tela; a navegação inclui cartões fora da tela, mas não seus pinos.
        const bool visible = selected || ImGui::IsRectVisible({a.x-6*unit,a.y},{a.x+size.x+6*unit,a.y+size.y});
        if (!visible && !(keyboard && addressable && nav.NavWindow == window)) continue;
        if (addressable) pushKey(node.id);
        else ImGui::PushID(static_cast<int>(i));
        ImGui::SetCursorScreenPos(a);
        ImGui::SetNextItemAllowOverlap();
        ImGui::InvisibleButton("##no",size,addressable ? ImGuiButtonFlags_EnableNav : ImGuiButtonFlags_None);
        node.hovered = ImGui::IsItemHovered();
        if (addressable && navFocused && ImGui::IsItemFocused()) {
            focused = i;
            if ((!ImGui::IsAnyItemActive() || (ImGui::IsItemActive() && nav.ActiveIdSource != ImGuiInputSource_Mouse)) &&
                (ImGui::IsKeyPressed(ImGuiKey_Enter,false) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter,false)))
                nodeId = node.id;
        }
        if (addressable && nav.ActiveIdSource == ImGuiInputSource_Mouse) {
            if (ImGui::IsItemActivated()) {
                nodeId = node.id;
                grabX = (io.MousePos.x-a.x)/unit;
                grabY = (io.MousePos.y-a.y)/unit;
            }
            if (ImGui::IsItemActive() && ImGui::IsMouseDragging(0,3)) moving = i;
        }
        if (ImGui::BeginItemTooltip()) {
            ImGui::Text("%.*s",static_cast<int>(node.title.size()),node.title.data());
            ImGui::TextDisabled("ID: %.*s",static_cast<int>(node.id.size()),node.id.data());
            if (node.error) {
                ImGui::PushTextWrapPos(ui::px(340));
                troubled(node.error,node.detail,node.fix);
                ImGui::PopTextWrapPos();
            }
            ImGui::EndTooltip();
        }
        for (Index p = node.firstPin; visible && addressable && p < node.firstPin+node.inputs+node.outputs; ++p) {
            auto& pin = board.pins[p];
            const auto index = p-node.firstPin-(pin.output ? node.inputs : 0);
            const float span = (index < (pin.output ? node.inputs : node.outputs) ? cardWidth*.5f : cardWidth)*unit;
            const bool compatible = !pin.output && output != missing && joins(board.pins[output].type,pin.type) &&
                (pin.type == "exec" || board.pins[output].node != i);
            ImGui::PushID(pin.output);
            pushKey(pin.name);
            ImGui::SetCursorScreenPos({pin.output ? a.x+size.x-span : a.x-6*unit,a.y+(pin.y-rowHeight*.5f)*unit});
            const bool pressed = ImGui::InvisibleButton("##pino",{span+6*unit,rowHeight*unit});
            const bool under = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
            if (ImGui::IsItemActivated()) {
                nodeId = node.id;
                if (pin.output) {
                    auto endpoint = endpointOf(node.id,pin.name);
                    if (pendingOutput == endpoint) pendingOutput.clear();
                    else pendingOutput = std::move(endpoint);
                }
            }
            holdingPin |= pin.output && ImGui::IsItemActive();
            if (!pin.output && output != missing && (pressed || (under && ImGui::IsMouseReleased(0)))) {
                if (compatible) connectTo = p;
                else refused = true;
            }
            pin.hot = output == p || (compatible && under);
            if (ImGui::BeginItemTooltip()) {
                ImGui::Text("%.*s: %s",static_cast<int>(pin.name.size()),pin.name.data(),kindLabel(pin.type));
                ImGui::TextDisabled("%s",pin.output ? "Arraste até uma entrada, ou clique aqui e depois nela."
                    : reference(pin.type) ? "Escolha o parâmetro no painel do nó ou ligue um alvo. Botão direito: desligar."
                                          : "Botão direito: desligar.");
                ImGui::EndTooltip();
            }
            if (ImGui::BeginPopupContextItem("##ligacoes")) {
                ImGui::TextUnformatted("Desligar de");
                ImGui::Separator();
                for (Index j = 0; j < board.links.size(); ++j) {
                    const auto& link = board.links[j];
                    if ((pin.output ? link.from : link.to) != p) continue;
                    ImGui::PushID(static_cast<int>(j));
                    if (choice(text(edges[j][pin.output ? 1 : 0]),false,link.error ? "Ligação inválida" : "")) removeEdge = j;
                    ImGui::PopID();
                }
                if (!pin.links) ImGui::TextDisabled("Nenhuma ligação neste pino.");
                ImGui::EndPopup();
            }
            ImGui::PopID();
            ImGui::PopID();
        }
        ImGui::PopID();
    }
    if (ImGui::IsWindowHovered() && !ImGui::IsAnyItemHovered()) {
        if (ImGui::IsMouseClicked(0) && pendingOutput.empty()) nodeId.clear();
        if (ImGui::IsMouseReleased(1)) spawnAt(area,hole,true);
    }

    if (removeEdge != missing) {
        board.place(items);
        eraseAt(edges,removeEdge);
        connectionMessage = nullptr;
    } else if (connectTo != missing) {
        const auto& pin = board.pins[connectTo];
        if (std::ranges::any_of(board.links,[&](const Board::Link& link) { return link.from == output && link.to == connectTo; })) {
            connectionMessage = "Essa ligação já existe. Use o botão direito no pino para desligar.";
            connectTo = missing;
            if (dropped) pendingOutput.clear();
        } else {
            board.place(items);
            auto destination = endpointOf(board.nodes[pin.node].id,pin.name);
            // Uma entrada de valor recebe uma só ligação; a nova substitui a anterior.
            if (pin.type != "exec") edges.erase(std::remove_if(edges.begin(),edges.end(),[&](const Json& edge) {
                return text(edge[1]) == destination;
            }),edges.end());
            edges.push_back(Json::array({pendingOutput,std::move(destination)}));
            pendingOutput.clear();
        }
    } else if (refused) {
        connectionMessage = board.pins[output].type == "alvo" ? "Um alvo só entra em Alvo, Luz, Objeto, NPC ou Lugar." :
                                                                "Estes pinos têm tipos diferentes. Escolha uma entrada da mesma cor.";
        if (dropped) pendingOutput.clear();
    } else if (moving != missing) {
        if (before.is_null()) before = items;
        board.place(items);
        items[moving]["x"] = std::round(panX+(io.MousePos.x-area.at.x)/unit-grabX);
        items[moving]["y"] = std::round(panY+(io.MousePos.y-area.at.y)/unit-grabY);
    } else if (dropped) pendingOutput.clear();

    constexpr const char* popup = "##novo_no";
    if (std::exchange(picking,false)) {
        std::vector<search::Entry> entries;
        for (auto first = types.begin(); first != types.end(); ++first) {
            const auto& group = text(*first,"group");
            if (std::any_of(types.begin(),first,[&](const Json& entry) { return text(entry,"group") == group; })) continue;
            for (auto it = first; it != types.end(); ++it)
                if (text(*it,"group") == group) entries.push_back({.id=it.key(),.label=text(*it,"title"),.note=group,
                                                                  .extra=it.key()+' '+text(*it,"description")});
        }
        box.open(std::move(entries));
        ImGui::OpenPopup(popup);
    }
    // O popup inteiro cabe na janela, mesmo aberto perto da borda.
    const auto spawn = screen(area,spawnX,spawnY);
    ImGui::SetNextWindowPos({std::max(0.f,std::min(spawn.x,io.DisplaySize.x-ui::px(370))),
                             std::max(0.f,std::min(spawn.y,io.DisplaySize.y-ui::px(360)))});
    bool added = false;
    if (listPopup(popup,360)) {
        if (const auto* entry = box.draw("Buscar nó")) {
            addNode(graph,types,entry->id);
            added = reply.record = true;
        }
        ImGui::EndPopup();
    }
    if (added || removeEdge != missing || connectTo != missing || moving != missing) board.describe(graph,types);
    if (focused != missing) board.nodes[focused].focused = true;

    // O canto da imagem fica sem pintura: ela está atrás da janela.
    if (hole.size.x > 0) {
        const float x = hole.at.x-1, y = hole.at.y+hole.size.y+1;
        paint({area.at,{x-area.at.x,area.size.y}},items);
        paint({{x,y},{right-x,bottom-y}},items);
        auto* list = ImGui::GetWindowDrawList();
        list->AddRectFilled({hole.at.x+hole.size.x,hole.at.y},{right,y},ImGui::GetColorU32(ImGuiCol_WindowBg));
        list->AddRect({x,hole.at.y-1},{hole.at.x+hole.size.x+1,y},ImGui::GetColorU32(ImGuiCol_Border));
    } else paint(area,items);
    if (board.nodes.empty()) {
        if (invite({area.at,{freeWidth,area.size.y}},"Este blueprint está vazio. Comece pelo evento que o dispara.","Adicionar nó"))
            spawnAt(area,hole,false);
        return;
    }
    auto* list = ImGui::GetWindowDrawList();
    const float corner = ui::px(10);
    if (!object.empty() && hole.size.x <= 0)
        ui::chip(*list,{area.at.x+corner,area.at.y+corner},ICON_LINK,owner.c_str());
    const bool said = connectionMessage || !pendingOutput.empty();
    const auto hint = connectionMessage ? std::string(connectionMessage) :
        !pendingOutput.empty() ? pendingOutput+(output != missing && board.pins[output].type == "alvo" ?
            ": escolha uma entrada de Alvo, Luz, Objeto, NPC ou Lugar. Esc cancela." : ": escolha a entrada. Esc cancela.") :
        plural(board.nodes.size(),"nenhum nó","nó","nós")+" · "+plural(board.links.size(),"nenhuma ligação","ligação","ligações");
    if (!said) {
        ui::chip(*list,{area.at.x+corner,bottom-corner-ImGui::GetFrameHeight()},ICON_WORKFLOW,hint.c_str(),skin::soft);
        return;
    }
    const float wrap = std::max(1.f,area.size.x-ui::px(24));
    const auto size = ImGui::CalcTextSize(hint.c_str(),nullptr,false,wrap);
    const ImVec2 at{area.at.x+ui::px(12),bottom-size.y-ui::px(10)};
    list->AddRectFilled({at.x-ui::px(4),at.y-ui::px(3)},{at.x+size.x+ui::px(4),at.y+size.y+ui::px(3)},ImGui::GetColorU32(skin::center));
    list->AddText(nullptr,0,at,ImGui::GetColorU32(connectionMessage ? ui::warning : skin::text),
                  hint.c_str(),nullptr,wrap);
}

// Desenha a parte do quadro que cai em `area`; a posição não depende dela, só do deslocamento.
void GraphEditor::paint(const Area& area, const Json& items) const {
    const auto& io = ImGui::GetIO();
    const auto origin = ImGui::GetWindowPos();
    const Area whole{origin,ImGui::GetWindowSize()};
    const float unit = scale(), line = textSize*unit;
    const ImVec2 far{area.at.x+area.size.x,area.at.y+area.size.y};
    ImGui::PushClipRect(area.at,far,true);
    auto* list = ImGui::GetWindowDrawList();
    ground(*list,whole,area);

    const auto accent = ImGui::GetColorU32(ui::accent), muted = ImGui::GetColorU32(ImGuiCol_TextDisabled);
    const auto errorColor = ImGui::GetColorU32(ui::warning), ink = ImGui::GetColorU32(ImGuiCol_Text);
    const auto color = [&](std::string_view type) {
        const auto* kind = kindOf(type);
        return kind ? ImGui::GetColorU32(kind->color) : muted;
    };
    const auto port = [&](Index index) -> ImVec2 {
        const auto& pin = board.pins[index];
        const auto& node = board.nodes[pin.node];
        return screen(whole,node.x+(pin.output ? cardWidth : 0),node.y+pin.y);
    };
    for (const auto& link : board.links)
        if (link.from != missing && link.to != missing)
            wire(*list,port(link.from),port(link.to),link.error ? errorColor : color(board.pins[link.from].type));

    for (Index i = 0; i < board.nodes.size(); ++i) {
        const auto& node = board.nodes[i];
        const ImVec2 a = screen(whole,node.x,node.y), b{a.x+cardWidth*unit,a.y+node.height*unit};
        if (!ImGui::IsRectVisible({a.x-6*unit,a.y},{b.x+6*unit,b.y})) continue;
        const auto& [kind,icon,category,tone] = nodeLook(node.kind);
        shell(*list,a,b,{tone,node.error ? errorColor : ImGui::GetColorU32(ImGuiCol_Border),node.hovered,nodeId == node.id,
                         node.focused});
        const auto label = [&](ImVec2 position, float right, ImU32 tint, std::string_view value) {
            const ImVec4 clip{position.x,a.y,right,b.y};
            list->AddText(nullptr,line,position,tint,value.data(),value.data()+value.size(),0,&clip);
        };
        float titleRight = b.x-8*unit;
        if (node.error) { // O erro também tem forma, não só cor.
            titleRight -= 12*unit;
            label({titleRight+4*unit,a.y+5*unit},b.x,errorColor,"!");
        }
        label({a.x+9*unit,a.y+6*unit},titleRight,ImGui::GetColorU32(tone),icon);
        const ImVec4 clip{a.x,a.y,titleRight,b.y};
        list->AddText(ui::type.bold,line,{a.x+28*unit,a.y+6*unit},ink,node.title.data(),node.title.data()+node.title.size(),0,&clip);
        const float side = ImGui::GetFont()->CalcTextSizeA(line*.84f,FLT_MAX,0,category).x;
        list->AddText(nullptr,line*.84f,{b.x-8*unit-side,a.y+7*unit+line},muted,category);
        label({a.x+28*unit,a.y+5*unit+line},b.x-14*unit-side,node.error ? errorColor : muted,node.subtitle);

        for (Index p = node.firstPin; p < node.firstPin+node.inputs+node.outputs; ++p) {
            const auto& pin = board.pins[p];
            const auto index = p-node.firstPin-(pin.output ? node.inputs : 0);
            const float span = (index < (pin.output ? node.inputs : node.outputs) ? cardWidth*.5f : cardWidth)*unit;
            const auto at = port(p);
            const bool exec = pin.type == "exec";
            const auto tint = pin.hot ? accent : color(pin.type);
            if (exec) {
                const ImVec2 tip{at.x+6*unit,at.y}, up{at.x-5*unit,at.y-6*unit}, down{at.x-5*unit,at.y+6*unit};
                if (pin.links) list->AddTriangleFilled(up,tip,down,tint);
                else list->AddTriangle(up,tip,down,tint,1.5f);
            } else if (pin.type == "alvo") { // Losango: a única referência que também sai de um nó.
                const float r = 6*unit;
                const ImVec2 top{at.x,at.y-r}, side{at.x+r,at.y}, low{at.x,at.y+r}, back{at.x-r,at.y};
                if (pin.links || (!pin.output && field(items[i],"values").contains(pin.name))) list->AddQuadFilled(top,side,low,back,tint);
                else list->AddQuad(top,side,low,back,tint,1.5f);
            } else if (reference(pin.type)) list->AddRectFilled({at.x-4*unit,at.y-4*unit},{at.x+4*unit,at.y+4*unit},tint);
            else if (pin.links) list->AddCircleFilled(at,5*unit,tint);
            else list->AddCircle(at,5*unit,tint,0,1.5f);
            // "entrada" e "saida" são os nomes comuns da execução; o triângulo já diz isso.
            if (exec && (pin.name == "entrada" || pin.name == "saida")) continue;
            const float y = at.y-line*.5f;
            const float size = ImGui::GetFont()->CalcTextSizeA(line,FLT_MAX,0,pin.name.data(),pin.name.data()+pin.name.size()).x;
            if (pin.output) {
                label({std::max(b.x-span,b.x-12*unit-size),y},b.x-8*unit,muted,pin.name);
                continue;
            }
            const float right = a.x+span-4*unit;
            label({a.x+12*unit,y},right,muted,pin.name);
            if (exec || pin.links) continue;
            const auto& value = field(field(items[i],"values"),pin.name);
            char number[32];
            std::string_view shown = text(value);
            if (value.is_number()) {
                std::snprintf(number,sizeof(number),"%.6g",value.get<double>());
                shown = number;
            } else if (value.is_boolean()) shown = value.get<bool>() ? "sim" : "não";
            label({a.x+20*unit+size,y},right,ink,shown);
        }
    }
    if (const auto output = board.findPin(pendingOutput,true); output != missing && whole.contains(io.MousePos))
        wire(*list,port(output),io.MousePos,accent);
    ImGui::PopClipRect();
}

void GraphEditor::header(const Area& area, const Area& hole, const Json& entities, Reply& reply) {
    const ImVec2 at{hole.at.x-1,area.at.y}, size{area.at.x+area.size.x-at.x,hole.at.y-1-area.at.y};
    ImGui::SetCursorScreenPos(at);
    ImGui::PushStyleColor(ImGuiCol_ChildBg,ImGui::GetStyleColorVec4(ImGuiCol_WindowBg));
    if (ImGui::BeginChild("##cena",size,0,ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
        constexpr const char* action = "Mostrar na Cena";
        const float button = hole.at.x+hole.size.x-ImGui::CalcTextSize(action).x-2*ImGui::GetStyle().FramePadding.x;
        const float y = at.y+(size.y-ImGui::GetTextLineHeight())*.5f;
        ui::clipped({at.x+ui::px(2),y},button-ui::px(8),ImGui::GetColorU32(ImGuiCol_Text),
                "Cena · "+std::string(entityName(field(entities,object),object)));
        ImGui::SetCursorScreenPos({button,y});
        if (ImGui::SmallButton(action)) reply.kind = Reply::Show;
    }
    ImGui::EndChild();
    ImGui::PopStyleColor();
}

// Ligações que não funcionam e as removem: todas, ou só as que tocam `node`.
bool GraphEditor::brokenLinks(Json& graph, std::string_view node) {
    auto& edges = graph.at("edges");
    for (Index i = 0; i < board.links.size(); ++i) {
        if (!board.links[i].error || (!node.empty() && !touches(edges[i],node))) continue;
        ImGui::PushID(static_cast<int>(i));
        ImGui::Spacing();
        ImGui::TextWrapped("%s para %s",text(edges[i][0]).c_str(),text(edges[i][1]).c_str());
        troubled(board.links[i].error,{},board.links[i].fix);
        const bool remove = ImGui::SmallButton("Remover ligação");
        ImGui::PopID();
        if (!remove) continue;
        eraseAt(edges,i);
        return true;
    }
    return false;
}

void GraphEditor::inspector(Json& d, Json& graph, const Json& types, const Json& movements, Reply& reply) {
    auto& items = graph.at("nodes");
    const Index index = board.findNode(nodeId);
    if (index == missing) {
        ui::group("Blueprint");
        ImGui::TextWrapped("%s",graphId.c_str());
        ImGui::TextDisabled("%s, %s",plural(items.size(),"Nenhum nó","nó","nós").c_str(),
                            plural(graph.at("edges").size(),"nenhuma ligação","ligação","ligações").c_str());
        ImGui::Spacing();
        ImGui::TextWrapped("Selecione um nó no quadro para ver o que ele faz e editar as entradas.");
        brokenLinks(graph,{});
        return;
    }
    auto& node = items[index];
    const auto& view = board.nodes[index];
    const auto& entry = field(types,text(node,"type"));
    pushKey(nodeId);
    ui::group("Nó selecionado");
    ImGui::TextWrapped("%.*s",static_cast<int>(view.title.size()),view.title.data());
    if (entry.is_object()) {
        ImGui::TextDisabled("%s · %s",text(entry,"group").c_str(),view.kind == "event" ? "evento" : view.kind == "action" ? "ação" :
                            view.kind == "flow" ? "fluxo" : "valor");
        if (const auto& target = text(entry,"target"); view.kind == "event")
            ImGui::TextWrapped("Use em: %s",target.empty() ? "Regra da cena, Objeto, Interruptor ou NPC" : kindLabel(target));
    }
    if (view.error) troubled(view.error,view.detail,view.fix);
    ImGui::Spacing();
    ui::label("Tipo");
    const std::string* replacement = nullptr;
    if (ui::beginCombo("##tipo",view.title.data(),ImGuiComboFlags_HeightLarge)) {
        replacement = nodeChoice(types,text(node,"type"));
        ImGui::EndCombo();
    }
    if (replacement) {
        node["type"] = *replacement;
        fitNode(node,field(types,*replacement));
        ImGui::PopID();
        return;
    }
    ui::label("ID");
    if (ImGui::Button("##id",{-FLT_MIN,0})) {
        draftName = nodeId;
        ImGui::OpenPopup("##id_no");
    }
    ImGui::SetItemTooltip("%s\nClique para renomear.",nodeId.c_str());
    const auto low = ImGui::GetItemRectMin(), high = ImGui::GetItemRectMax(), padding = ImGui::GetStyle().FramePadding;
    const ImVec4 clip{low.x,low.y,high.x-padding.x,high.y};
    ImGui::GetWindowDrawList()->AddText(nullptr,0,{low.x+padding.x,low.y+padding.y},ImGui::GetColorU32(ImGuiCol_Text),
                                        nodeId.c_str(),nullptr,0,&clip);
    Json used = Json::object();
    if (ImGui::IsPopupOpen("##id_no")) for (const auto& item : items) used[text(item,"id")] = true;
    if (namePopup("##id_no","Novo ID do nó",draftName,used,&nodeId)) {
        for (auto& edge : graph.at("edges")) for (auto& end : edge)
            if (nodeOf(text(end)) == nodeId) end = endpointOf(draftName,text(end).substr(nodeId.size()+1));
        pendingOutput.clear();
        node["id"] = draftName;
        nodeId = draftName;
        ImGui::PopID();
        return;
    }
    if (usesVariable(entry)) {
        const auto variable = text(node,"variavel");
        ui::label("Variável");
        if (ui::beginCombo("##variavel",variable.empty() ? "Escolher variável" : variable.c_str())) {
            const auto& variables = graph.at("variables");
            if (variables.empty()) ImGui::TextDisabled("Crie uma em Variáveis, na lista à esquerda.");
            for (auto it = variables.begin(); it != variables.end(); ++it) {
                pushKey(it.key());
                if (choice(it.key(),it.key() == variable,kindLabel(text(*it,"tipo")))) node["variavel"] = it.key();
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
    }
    if (const auto& choices = field(entry,"operations"); !choices.empty()) {
        const auto shown = [](const std::string& symbol) {
            const auto* operation = operationOf(symbol);
            return operation ? operation->label : symbol.c_str();
        };
        const std::string current = text(node,"operacao");
        ui::label("Operação");
        if (ui::beginCombo("##operacao",current.empty() ? "Escolher operação" : shown(current))) {
            for (const auto& symbol : choices)
                if (ImGui::Selectable(shown(text(symbol)),text(symbol) == current)) node["operacao"] = symbol;
            ImGui::EndCombo();
        }
    }
    auto& values = node["values"];
    if (view.inputs && ui::section("Entradas")) for (Index p = view.firstPin; p < view.firstPin+view.inputs; ++p) {
        const auto& pin = board.pins[p];
        const std::string name(pin.name);
        const auto& spec = field(field(entry,"inputs"),name);
        pushKey(name);
        ui::label(name.c_str());
        if (pin.type == "exec" || pin.links)
            ImGui::TextUnformatted(plural(static_cast<Index>(pin.links),"Nenhuma ligação","ligação","ligações").c_str());
        else if (reference(pin.type)) {
            auto& parameters = graph.at("parameters");
            const auto& parameter = text(field(values,name));
            std::string selected;
            if (ui::beginCombo("##entrada",parameter.empty() ? "Escolher parâmetro" : parameter.c_str())) {
                for (auto it = parameters.begin(); it != parameters.end(); ++it) {
                    if (!holds(pin.type,text(*it))) continue;
                    pushKey(it.key());
                    if (choice(it.key(),it.key() == parameter,pin.type == "alvo" ? kindLabel(text(*it)) : "")) selected = it.key();
                    ImGui::PopID();
                }
                if (ImGui::Selectable("Criar parâmetro")) {
                    selected = name;
                    for (int i = 2; parameters.contains(selected); ++i) selected = name+"_"+std::to_string(i);
                    parameters[selected] = std::string(pin.type);
                }
                ImGui::EndCombo();
            }
            if (!selected.empty()) values[name] = selected;
        } else if (text(spec,"type") == "variavel") ImGui::TextWrapped("Ligue um valor a esta entrada.");
        else if (text(node,"type") == "npc.animar" && name == "pose") {
            if (const auto pick = nameCombo("##pose",text(field(values,name)),poseNames,"Escolher pose")) values[name] = *pick;
        } else if (text(node,"type") == "npc.expressao" && name == "humor") {
            if (const auto pick = nameCombo("##humor",text(field(values,name)),moodNames,"Escolher expressão")) values[name] = *pick;
        } else if (text(node,"type") == "npc.gesto" && name == "gesto") {
            if (const auto pick = nameCombo("##gesto",text(field(values,name)),gestureNames,"Escolher gesto")) values[name] = *pick;
        } else if (const auto names = markNames(text(node,"type"),name); !names.empty()) {
            const char* hint = name == "tipo" ? "Escolher tipo" : name == "parte" ? "Escolher parte" : "Escolher lado";
            const char* blank = text(node,"type") == "npc.limpar_marcas" ? "Todas" : nullptr;
            if (const auto pick = nameCombo(("##"+name).c_str(),text(field(values,name)),names,hint,blank)) {
                if (!pick->empty()) values[name] = *pick;
                else if (values.contains(name)) values.erase(name);
            }
        } else if (text(node,"type") == "npc.movimento" && name == "estado") {
            const std::string current = text(field(values,name));
            if (ui::beginCombo("##estado",current.empty() ? "Escolher estado" : current.c_str())) {
                if (choice("Normal",current == "Normal")) values[name] = "Normal";
                const auto parameter = text(field(values,"npc"));
                std::vector<std::string> npcs;
                for (const auto& binding : d.at("bindings")) {
                    if (text(binding,"graph") != graphId) continue;
                    const auto& npc = text(field(field(binding,"refs"),parameter));
                    if (!npc.empty() && std::ranges::find(npcs,npc) == npcs.end()) npcs.push_back(npc);
                }
                std::vector<std::string> options;
                auto addUnique = [&](const std::string& stateName) {
                    if (!stateName.empty() && std::ranges::find(options,stateName) == options.end())
                        options.push_back(stateName);
                };
                if (!npcs.empty()) {
                    for (const auto& npc : npcs)
                        for (const auto& stateName : movementStates(d,movements,npc)) addUnique(stateName);
                } else if (movements.is_object()) {
                    for (const auto& [mid, spec] : movements.items()) {
                        (void)mid;
                        const auto& states = field(spec,"states");
                        if (!states.is_array()) continue;
                        for (const auto& state : states) addUnique(text(state,"name"));
                    }
                }
                int row = 0;
                for (const auto& stateName : options) {
                    ImGui::PushID(row++);
                    if (choice(stateName,stateName == current)) values[name] = stateName;
                    ImGui::PopID();
                }
                ImGui::EndCombo();
            }
        } else if (text(node,"type") == "npc.falar" && name == "fala") {
            const std::string current = text(field(values,name));
            if (ui::beginCombo("##fala",current.empty() ? "Escolher fala" : current.c_str())) {
                // As falas são de cada NPC que algum vínculo põe no parâmetro deste nó.
                const auto parameter = text(field(values,"npc"));
                std::vector<std::string> npcs;
                for (const auto& binding : d.at("bindings")) {
                    if (text(binding,"graph") != graphId) continue;
                    const auto& npc = text(field(field(binding,"refs"),parameter));
                    if (!npc.empty() && std::ranges::find(npcs,npc) == npcs.end()) npcs.push_back(npc);
                }
                int row = 0;
                for (const auto& npc : npcs) for (const auto* line : speeches(d,npc)) {
                    const auto &id = text(*line,"id"), &title = text(*line,"title");
                    const auto& query = id.empty() ? title : id;
                    if (query.empty()) continue;
                    ImGui::PushID(row++);
                    if (choice((title.empty() ? query : title)+" - "+text(*line,"text"),query == current)) values[name] = query;
                    ImGui::PopID();
                }
                if (!row) ImGui::TextDisabled("Nenhuma fala do NPC deste parâmetro.");
                ImGui::EndCombo();
            }
        } else if (const auto& options = field(spec,"options"); !options.empty()) {
            const std::string current = text(field(values,name));
            const auto* chosen = pick(box,current.empty() ? "Escolher" : current,"Buscar opção",[&] {
                std::vector<search::Entry> entries;
                if (!pin.required && !current.empty()) entries.push_back({.label="Sem valor"});
                for (const auto& option : options) {
                    const auto* action = findAction(text(option));
                    entries.push_back({.id=text(option),.label=text(option),.detail=action && action->label ? action->label : ""});
                }
                if (flag(spec,"actions")) for (const auto& [id,action] : field(d,"actions").items()) {
                    const auto same = std::ranges::find(entries,id,&search::Entry::id);
                    auto& entry = same == entries.end() ? entries.emplace_back() : *same;
                    entry = {.id=id,.label=id,.detail=text(action,"tecla")+" "+text(action,"rotulo")};
                }
                return entries;
            });
            if (chosen && chosen->id.empty()) values.erase(name);
            else if (chosen) values[name] = chosen->id;
        } else if (pin.type == "number" && !pin.required) {
            const auto limits = limitsOf(text(node,"type"),name,spec);
            Json value = field(values,name);
            if (value.is_null()) {
                if (ImGui::Button("Definir",{-FLT_MIN,0})) values[name] = limits ? std::clamp(1.,limits->low,limits->high) : 1.;
                ImGui::SetItemTooltip("Opcional. Sem valor, o nó usa o padrão dele.");
            } else {
                const float side = ui::buttonWidth("Tirar")+ImGui::GetStyle().ItemSpacing.x;
                if (valueInput(value,pin.type,limits,-side)) values[name] = std::move(value);
                ImGui::SameLine();
                if (ImGui::Button("Tirar")) values.erase(name);
                ImGui::SetItemTooltip("Volta ao padrão do nó.");
            }
        } else if (Json value = field(values,name); valueInput(value,pin.type,limitsOf(text(node,"type"),name,spec))) {
            if (!pin.required && pin.type == "text" && text(value).empty()) values.erase(name);
            else values[name] = std::move(value);
        }
        ImGui::PopID();
    }
    if (view.outputs && ui::section("Saídas")) for (Index p = view.firstPin+view.inputs; p < view.firstPin+view.inputs+view.outputs; ++p) {
        const auto& pin = board.pins[p];
        ui::label(std::string(pin.name).c_str());
        ImGui::TextUnformatted(plural(static_cast<Index>(pin.links),"Livre","ligação","ligações").c_str());
    }
    if (entry.is_object() && ui::section("O que faz")) ImGui::TextWrapped("%s",text(entry,"description").c_str());
    if (brokenLinks(graph,nodeId)) {
        ImGui::PopID();
        return;
    }
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    const float half = (ImGui::GetContentRegionAvail().x-ImGui::GetStyle().ItemSpacing.x)*.5f;
    const bool duplicate = ImGui::Button("Duplicar",{half,0});
    ImGui::SameLine();
    const bool remove = ImGui::Button("Remover nó",{-FLT_MIN,0});
    ImGui::PopID();
    if (duplicate) {
        board.place(items);
        Json copy = items[index];
        nodeId = nextNodeId(items);
        copy["id"] = nodeId;
        copy["x"] = copy["x"].get<float>()+rowHeight;
        copy["y"] = copy["y"].get<float>()+rowHeight;
        items.push_back(std::move(copy));
        reply.record = true;
    } else if (remove) {
        removeNode(graph);
        reply.record = true;
    }
}

void GraphEditor::chooseGraph(const Json& d, const Json& types, const Json& entities, const std::string& id, const char* label,
                              Reply& reply) {
    const auto& graphs = d.at("graphs");
    const auto& current = text(field(d.at("bindings"),id),"graph");
    if (ImGui::Button(label)) {
        std::vector<search::Entry> entries;
        for (auto it = graphs.begin(); it != graphs.end(); ++it)
            entries.push_back({.id=it.key(),.label=it.key(),.note=usage(d,it.key()),
                               .why=it.key() == current ? "já está em uso aqui" : refusal(d,types,entities,id,it.key()).why});
        std::ranges::stable_partition(entries,[](const search::Entry& e) { return e.why.empty(); });
        box.open(std::move(entries));
        ImGui::OpenPopup("##escolher_blueprint");
    }
    if (!listPopup("##escolher_blueprint",460)) return;
    if (!current.empty()) ImGui::TextUnformatted("Trocar limpa as referências e os ajustes daqui.");
    if (const auto* entry = box.draw("Buscar blueprint")) {
        reply.kind = Reply::Bind;
        reply.object = id;
        reply.graph = entry->id;
    }
    ImGui::EndPopup();
}

GraphEditor::Reply GraphEditor::section(Json& d, const Json& types, const Json& entities, const Json& ready, const std::string& id) {
    Reply reply;
    const auto& entity = field(entities,id);
    const auto& kind = text(entity,"kind");
    auto& graphs = d.at("graphs");
    const bool bound = d.at("bindings").contains(id), ruled = kind == "regra";
    if (!bindable(kind) && !bound) return reply;
    ImGui::PushID(this);
    pushKey(id);
    if (bound) binding(d,types,entities,id,true,reply);
    else {
        ImGui::TextWrapped("%s",ruled ? "Diz o que a regra faz durante a partida." : "Diz o que acontece quando este objeto é acionado.");
        if (ImGui::Button("Novo blueprint")) {
            draftName = freeName(graphs,std::string(entityName(entity,id)));
            ImGui::OpenPopup("##criar");
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(graphs.empty());
        chooseGraph(d,types,entities,id,"Usar existente",reply);
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Usar pronto")) {
            box.open(readyFor(d,ready,id,kind));
            ImGui::OpenPopup("##escolher_pronto");
        }
        if (listPopup("##escolher_pronto",760)) {
            if (const auto* entry = box.draw("Buscar blueprint pronto"))
                reply = {Reply::Ready,!ruled && entry->group == wholeScene ? std::string{} : id,entry->id,false};
            ImGui::EndPopup();
        }
        if (graphs.empty()) explain("Nenhum blueprint ainda.");
        if (namePopup("##criar","Nome do blueprint",draftName,graphs)) {
            auto graph = emptyGraph();
            // Sem um evento do tipo do objeto o vínculo seria inválido; vale o que não pede mais nada.
            const auto event = std::ranges::find_if(types,[&](const Json& entry) {
                return text(entry,"kind") == "event" && text(entry,"target") == (ruled ? "" : kind) &&
                       std::ranges::none_of(field(entry,"inputs"),[](const Json& pin) { return flag(pin,"required"); });
            });
            if (event != types.end()) {
                Json node{{"id",nextNodeId(graph["nodes"])},{"type",event.key()},{"x",inset},{"y",inset}};
                fitNode(node,*event);
                graph["nodes"].push_back(std::move(node));
            }
            graphs[draftName] = std::move(graph);
            bind(d,id,draftName);
            reply = {Reply::Open,id,draftName,true};
        }
    }
    ImGui::PopID();
    ImGui::PopID();
    return reply;
}

void GraphEditor::binding(Json& d, const Json& types, const Json& entities, const std::string& id, bool openable, Reply& reply) {
    const auto& graphs = d.at("graphs");
    auto& bound = d.at("bindings").at(id);
    const auto name = text(bound,"graph");
    if (openable) {
        ImGui::TextWrapped("%s",name.c_str());
        ImGui::BeginDisabled(!graphs.contains(name));
        if (ImGui::Button("Abrir")) reply = {Reply::Open,id,name,false};
        ImGui::EndDisabled();
        ImGui::SameLine();
    }
    chooseGraph(d,types,entities,id,"Trocar",reply);
    ImGui::SameLine();
    if (ImGui::Button("Desvincular")) {
        d.at("bindings").erase(id);
        reply.record = true;
        return;
    }
    const auto found = graphs.find(name);
    if (found == graphs.end()) {
        issue("Este blueprint não existe mais. Troque ou desvincule.");
        return;
    }
    if (const auto refused = refusal(d,types,entities,id,name); !refused.empty()) {
        issue(("Este blueprint não serve mais aqui: "+refused.why+'.').c_str());
        ImGui::TextWrapped("%s",refused.fix.c_str());
    }
    const auto& origin = field(field(d,"origins"),name);
    if (origin.is_object()) {
        if (checked != *found) {
            checked = *found;
            pristine = graphFingerprint(checked) == text(origin,"impressao");
        }
        ImGui::TextDisabled("Pronto \"%s\" · %s",text(origin,"titulo").c_str(),pristine ? "Original" : "Modificado");
    }
    const auto &parameters = found->at("parameters"), &variables = found->at("variables");
    auto& refs = bound.at("refs");
    for (auto it = parameters.begin(); it != parameters.end(); ++it) {
        pushKey(it.key());
        ImGui::Spacing();
        const auto& told = field(field(origin,"refs"),it.key());
        const auto& title = text(told,"titulo");
        ImGui::TextWrapped("%s",(title.empty() ? it.key() : title).c_str());
        if (!text(told,"descricao").empty()) ImGui::SetItemTooltip("%s",text(told,"descricao").c_str());
        const auto& type = text(*it);
        const auto targetId = text(field(refs,it.key()));
        const bool linking = connects(*found,it.key()), valid = accepts(d,entities,type,linking,id,targetId);
        const std::string label = valid ? std::string(entityName(field(entities,targetId),targetId)) :
                                  !targetId.empty() ? "Referência inválida" :
                                  type == "asset" ? "Escolher objeto" : type == "light" ? "Escolher luz" :
                                  type == "npc" ? "Escolher NPC" : type == "alvo" ? "Escolher alvo" : "Escolher lugar";
        const auto* chosen = pick(box,label,"Buscar nesta casa",[&] {
            std::vector<search::Entry> entries;
            for (auto e = entities.begin(); e != entities.end(); ++e)
                if (accepts(d,entities,type,linking,id,e.key()))
                    entries.push_back({.id=e.key(),.label=std::string(entityName(*e,e.key())),.detail=e.key(),
                                       .note=kindLabel(text(*e,"kind")),.extra=text(*e,"resource")});
            for (const auto& creature : field(d,"creatures").items()) {
                const std::string target = std::string(creaturePrefix) + creature.key();
                if (accepts(d,entities,type,linking,id,target))
                    entries.push_back({.id=target,.label=creature.key(),.detail=target,.note="Criatura"});
            }
            if (entries.empty()) entries.push_back({.label="Nada nesta casa serve",
                .why=linking ? "nenhum outro objeto tem o evento Objeto ligado" : "não há nenhum do tipo pedido"});
            if (!targetId.empty()) entries.insert(entries.begin(),{.label="Sem referência"});
            return entries;
        });
        if (valid) wrappedTooltip(targetId.c_str());
        else issue(targetId.empty() ? lacking(type) : unusable(type,linking));
        if (chosen && chosen->id.empty()) refs.erase(it.key());
        else if (chosen) refs[it.key()] = chosen->id;
        if (!valid && !targetId.empty()) ImGui::TextWrapped("%s",targetId.c_str());
        ImGui::PopID();
    }
    for (auto it = refs.begin(); it != refs.end(); ++it) {
        if (parameters.contains(it.key())) continue;
        pushKey(it.key());
        issue("Referência que sobrou:");
        ImGui::TextWrapped("%s / %s",it.key().c_str(),text(*it).c_str());
        const bool remove = ImGui::SmallButton("Remover referência");
        ImGui::PopID();
        if (!remove) continue;
        refs.erase(it);
        break;
    }
    for (auto it = variables.begin(); it != variables.end(); ++it) {
        if (!flag(*it,"ajustavel")) continue;
        pushKey(it.key());
        ImGui::Spacing();
        const auto& told = field(field(origin,"ajustes"),it.key());
        const auto& title = text(told,"titulo");
        const auto& unit = text(told,"unidade");
        const std::string label = (title.empty() ? it.key() : title) + (unit.empty() ? "" : " ("+unit+")");
        ImGui::TextWrapped("%s",label.c_str());
        if (!text(told,"descricao").empty()) ImGui::SetItemTooltip("%s",text(told,"descricao").c_str());
        const auto& adjusted = field(field(bound,"values"),it.key());
        const bool own = !adjusted.is_null();
        Json value = own ? adjusted : field(*it,"valor");
        if (valueInput(value,text(*it,"tipo"))) {
            if (value.is_number() && told.contains("min") && told.contains("max"))
                value = std::clamp(value.get<double>(),told.at("min").get<double>(),told.at("max").get<double>());
            bound["values"][it.key()] = std::move(value);
        }
        else if (own && ImGui::SmallButton("Voltar ao valor do blueprint")) bound["values"].erase(it.key());
        ImGui::PopID();
    }
    const auto values = bound.find("values");
    if (values == bound.end()) return;
    for (auto it = values->begin(); it != values->end(); ++it) {
        const auto& variable = field(variables,it.key());
        if (flag(variable,"ajustavel") && literal(*it,text(variable,"tipo"))) continue;
        pushKey(it.key());
        issue("Ajuste que sobrou:");
        ImGui::TextWrapped("%s",it.key().c_str());
        const bool remove = ImGui::SmallButton("Remover ajuste");
        ImGui::PopID();
        if (!remove) continue;
        values->erase(it);
        break;
    }
    if (values->empty()) bound.erase("values");
}
} // namespace venn
