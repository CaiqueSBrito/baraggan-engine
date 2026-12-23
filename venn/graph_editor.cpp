#include "graph_editor.hpp"

#include <imgui.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <iterator>
#include <numeric>
#include <span>
#include <string>
#include <utility>

namespace venn {
namespace {
using Json = nlohmann::json;
using Index = std::size_t;
constexpr Index missing = static_cast<Index>(-1);
constexpr ImVec4 amber{.95f,.74f,.47f,1};
constexpr ImVec4 warning{1,.59f,.46f,1};
constexpr float cardWidth = 222, inset = 12, columnGap = 58, panelWidth = 364;

// A fonte da interface não tem ≠, ≤ e ≥; no quadro aparece a forma curta.
struct Operation { const char *symbol, *brief, *label; };
constexpr Operation operations[] = {
    {"=","a = b","Igual a"},{"≠","a != b","Diferente de"},{"<","a < b","Menor que"},
    {"≤","a <= b","Menor ou igual a"},{">","a > b","Maior que"},{"≥","a >= b","Maior ou igual a"}};
struct Kind { const char *name, *label; ImVec4 color; };
constexpr Kind kinds[] = {
    {"exec","Execução",{.93f,.9f,.82f,1}},{"number","Número",{.52f,.82f,.56f,1}},{"bool","Sim ou não",{.9f,.42f,.4f,1}},
    {"text","Texto",{.86f,.56f,.8f,1}},{"light","Luz",{.98f,.84f,.4f,1}},{"asset","Objeto",{.46f,.72f,.95f,1}},
    {"npc","NPC",{.72f,.62f,.95f,1}},{"lugar","Lugar",{.56f,.82f,.74f,1}}};
constexpr const char* variableTypes[] = {"number","bool","text"};
constexpr const char* referenceTypes[] = {"light","asset","npc","lugar"};
constexpr const char* poseNames[] = {
#define VENN_POSE(label, id) label,
#include "poses.inc"
#undef VENN_POSE
};

const Kind* kindOf(std::string_view name) {
    const auto it = std::ranges::find_if(kinds,[&](const Kind& kind) { return name == kind.name; });
    return it == std::end(kinds) ? nullptr : &*it;
}

const char* kindLabel(std::string_view name) {
    const auto* kind = kindOf(name);
    return kind ? kind->label : "Escolher tipo";
}

const Operation* operationOf(std::string_view symbol) {
    const auto it = std::ranges::find_if(operations,[&](const Operation& item) { return symbol == item.symbol; });
    return it == std::end(operations) ? nullptr : &*it;
}

bool reference(std::string_view type) {
    return type == "light" || type == "asset" || type == "npc" || type == "lugar";
}

template<class Key>
const Json& field(const Json& object, const Key& key) {
    static const Json absent;
    if (object.is_object()) {
        const auto it = object.find(key);
        if (it != object.end()) return *it;
    }
    return absent;
}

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
    ImGui::PushStyleColor(ImGuiCol_Text,warning);
    ImGui::TextWrapped("%s",message);
    ImGui::PopStyleColor();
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

// InputText redimensionável sem vincular imgui_stdlib ou limitar os IDs da CLI.
bool textInput(const char* label, std::string& value, ImGuiInputTextFlags flags = 0) {
    return ImGui::InputText(label,value.data(),value.capacity()+1,flags | ImGuiInputTextFlags_CallbackResize,
        [](ImGuiInputTextCallbackData* data) {
            auto& buffer = *static_cast<std::string*>(data->UserData);
            buffer.resize(static_cast<Index>(data->BufTextLen));
            data->Buf = buffer.data();
            return 0;
        },&value);
}

bool namePopup(const char* popup, const char* prompt, std::string& draft, const Json& used,
               const std::string* original = nullptr) {
    if (!ImGui::BeginPopup(popup)) return false;
    ImGui::TextUnformatted(prompt);
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(240);
    const bool enter = textInput("##nome",draft,ImGuiInputTextFlags_EnterReturnsTrue);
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

bool usesVariable(const Json& entry) {
    for (const char* side : {"inputs","outputs"})
        for (const auto& pin : field(entry,side)) if (text(pin,"type") == "variavel") return true;
    return false;
}

// Campo do valor fixo de um pino ou variável; devolve verdadeiro quando o usuário o altera.
bool valueInput(Json& value, std::string_view type) {
    ImGui::SetNextItemWidth(-1);
    if (type == "number") {
        double number = value.is_number() ? value.get<double>() : 0;
        if (!ImGui::InputDouble("##valor",&number,0,0,"%.6g") || !std::isfinite(number)) return false;
        value = number;
        return true;
    }
    if (type == "bool") {
        bool changed = false;
        if (ImGui::BeginCombo("##valor",!value.is_boolean() ? "Sem valor" : value.get<bool>() ? "Sim" : "Não")) {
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
    if (!textInput("##valor",edited)) return false;
    value = std::move(edited);
    return true;
}

const char* typeChoice(std::span<const char* const> options, std::string_view current) {
    const char* selected = nullptr;
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo("##tipo",kindLabel(current))) {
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
    for (auto it = inputs.begin(); it != inputs.end(); ++it) {
        const auto& type = text(*it,"type");
        if (values.contains(it.key())) continue;
        if (type == "number") values[it.key()] = 1.;
        else if (type == "text") values[it.key()] = "";
    }
    if (!usesVariable(entry)) node.erase("variavel");
    if (text(node,"type") != "valor.comparar") node.erase("operacao");
    else if (!operationOf(text(node,"operacao"))) node["operacao"] = operations[0].symbol;
}

void eraseAt(Json& array, Index index) {
    array.erase(array.begin()+static_cast<Json::difference_type>(index));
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

float headerHeight() { return 2*ImGui::GetTextLineHeight()+12; }
float rowHeight() { return ImGui::GetTextLineHeight()+8; }

std::string_view houseOf(std::string_view id) {
    const auto slash = id.find('/');
    return slash == id.npos ? std::string_view{} : id.substr(0,slash);
}

bool localLight(const Json& entity, std::string_view id, std::string_view house) {
    return !house.empty() && houseOf(id) == house && text(entity,"kind") == "light";
}

bool localNpc(const Json& entity, std::string_view id, std::string_view house) {
    return !house.empty() && houseOf(id) == house && text(entity,"kind") == "npc";
}

bool localPlace(const Json& entity, std::string_view id, std::string_view house) {
    const auto& kind = text(entity,"kind");
    return !house.empty() && houseOf(id) == house &&
           (kind == "asset" || kind == "object" || kind == "npc" || kind == "switch");
}

// Só faz sentido ligar um objeto cujo blueprint tenha o evento que recebe a ligação.
bool connectable(const Json& d, const Json& entity, const std::string& id, std::string_view house) {
    if (house.empty() || houseOf(id) != house || text(entity,"kind") != "asset") return false;
    const auto& nodes = field(field(d.at("graphs"),text(field(d.at("bindings"),id),"graph")),"nodes");
    return nodes.is_array() && std::ranges::any_of(nodes,[](const Json& node) {
        return text(node,"type") == "objeto.ligado";
    });
}

std::string_view entityName(const Json& entity, const std::string& id) {
    const auto& name = text(entity,"name");
    if (!name.empty()) return name;
    return std::string_view(id).substr(id.rfind('/')+1);
}
} // namespace

std::size_t GraphEditor::findNode(std::string_view id) const {
    if (id.empty()) return missing;
    const auto it = std::lower_bound(nodeOrder.begin(),nodeOrder.end(),id,
        [&](Index index, std::string_view key) { return nodes[index].id < key; });
    if (it == nodeOrder.end() || nodes[*it].id != id ||
        (it+1 != nodeOrder.end() && nodes[*(it+1)].id == id)) return missing;
    return *it;
}

std::size_t GraphEditor::findPin(std::string_view endpoint, bool output) const {
    const auto index = findNode(nodeOf(endpoint));
    if (index == missing) return missing;
    const auto name = endpoint.substr(endpoint.rfind('.')+1);
    const auto& node = nodes[index];
    const auto first = node.firstPin+(output ? node.inputs : 0), last = first+(output ? node.outputs : node.inputs);
    for (auto i = first; i < last; ++i) if (pins[i].name == name) return i;
    return missing;
}

void GraphEditor::describe(const Json& graph, const Json& catalog) {
    nodes.clear();
    pins.clear();
    links.clear();
    const auto& items = graph.at("nodes");
    const auto& parameters = graph.at("parameters");
    const auto& variables = graph.at("variables");
    const float header = headerHeight(), row = rowHeight();
    for (const auto& node : items) {
        const auto& entry = field(catalog,text(node,"type"));
        const auto& variable = text(node,"variavel");
        const auto* operation = operationOf(text(node,"operacao"));
        const auto& id = text(node,"id");
        const auto first = pins.size();
        const auto add = [&](const char* side, bool output) {
            const auto& specs = field(entry,side);
            const auto begin = pins.size();
            for (auto it = specs.begin(); it != specs.end(); ++it) {
                std::string_view type = text(*it,"type");
                if (type == "variavel") type = text(field(variables,variable),"tipo");
                pins.push_back({it.key(),type,nodes.size(),header+row*(static_cast<float>(pins.size()-begin)+.5f),
                    output,flag(*it,"required"),0});
            }
            return pins.size()-begin;
        };
        const auto inputs = add("inputs",false), outputs = add("outputs",true);
        nodes.push_back({id,entry.is_object() ? text(entry,"title") : text(node,"type"),
            !variable.empty() ? std::string_view(variable) : operation ? operation->brief : std::string_view(id),
            text(entry,"kind"),0,0,header+row*static_cast<float>(std::max(inputs,outputs))+6,first,inputs,outputs,nullptr,{}});
    }
    nodeOrder.resize(nodes.size());
    std::iota(nodeOrder.begin(),nodeOrder.end(),Index{0});
    std::sort(nodeOrder.begin(),nodeOrder.end(),[&](Index a, Index b) { return nodes[a].id < nodes[b].id; });
    for (Index i = 1; i < nodeOrder.size(); ++i) {
        auto& a = nodes[nodeOrder[i-1]];
        auto& b = nodes[nodeOrder[i]];
        if (!a.id.empty() && a.id == b.id) a.error = b.error = "ID de nó duplicado; as ligações são ambíguas.";
    }

    for (const auto& edge : graph.at("edges")) {
        LinkView link{missing,missing,nullptr};
        if (!edge.is_array() || edge.size() != 2) link.error = "A ligação precisa de dois pinos.";
        else {
            link.from = findPin(text(edge[0]),true);
            link.to = findPin(text(edge[1]),false);
            if (link.from == missing || link.to == missing) link.error = "A ligação usa um nó ou pino que não existe.";
            else {
                const auto& type = pins[link.to].type;
                ++pins[link.from].links;
                if (pins[link.from].type != type) link.error = "Os pinos ligados têm tipos diferentes.";
                else if (++pins[link.to].links > 1 && type != "exec") link.error = "Esta entrada já recebe outro valor.";
                else if (std::ranges::any_of(links,[&](const LinkView& old) { return old.from == link.from && old.to == link.to; }))
                    link.error = "Ligação duplicada.";
            }
        }
        links.push_back(link);
    }

    for (Index i = 0; i < nodes.size(); ++i) {
        auto& view = nodes[i];
        const auto& node = items[i];
        const auto& entry = field(catalog,text(node,"type"));
        if (view.error) continue;
        if (view.id.empty()) view.error = "Nó sem ID.";
        else if (!entry.is_object()) view.error = "Tipo de nó fora do catálogo; troque o tipo.";
        else if (usesVariable(entry) && !variables.contains(text(node,"variavel"))) view.error = "Escolha a variável do nó.";
        else if (text(node,"type") == "valor.comparar" && !operationOf(text(node,"operacao"))) view.error = "Escolha a comparação.";
        for (Index p = view.firstPin; p < view.firstPin+view.inputs && !view.error; ++p) {
            const auto& pin = pins[p];
            const auto& value = field(field(node,"values"),pin.name);
            if (value.is_null()) {
                if (pin.required && !pin.links) view.error = "Falta preencher ou ligar:";
            } else if (reference(pin.type)) {
                if (text(field(parameters,text(value))) != pin.type) view.error = "Escolha um parâmetro do tipo certo:";
            } else if (!literal(value,pin.type)) view.error = "Valor de tipo errado:";
            else if (pin.name == "segundos" && (view.kind == "event" ? value.get<double>() <= 0 : value.get<double>() < 0))
                view.error = "Tempo inválido:";
            if (view.error) view.detail = pin.name;
        }
    }
    arrange(items);
}

// Nós sem posição ficam em colunas pela ordem de execução, abaixo dos que já foram posicionados.
void GraphEditor::arrange(const Json& items) {
    float top = inset;
    std::vector<Index> depth;
    for (Index i = 0; i < nodes.size(); ++i) {
        const auto &x = field(items[i],"x"), &y = field(items[i],"y");
        if (x.is_number() && y.is_number()) {
            nodes[i].x = x.get<float>();
            nodes[i].y = y.get<float>();
            top = std::max(top,nodes[i].y+nodes[i].height+24);
        } else depth.resize(nodes.size());
    }
    if (depth.empty()) return;
    bool moved = true;
    for (Index pass = 1; moved && pass < nodes.size(); ++pass) {
        moved = false;
        for (const auto& link : links) {
            if (link.error) continue;
            const auto from = depth[pins[link.from].node]+1;
            auto& to = depth[pins[link.to].node];
            // Um laço de execução não tem coluna final; o limite impede que ele cresça.
            if (to >= from || from >= nodes.size()) continue;
            to = from;
            moved = true;
        }
    }
    std::vector<float> column(nodes.size(),top);
    for (Index i = 0; i < nodes.size(); ++i) {
        if (field(items[i],"x").is_number() && field(items[i],"y").is_number()) continue;
        auto& y = column[depth[i]];
        nodes[i].x = inset+static_cast<float>(depth[i])*(cardWidth+columnGap);
        nodes[i].y = y;
        y += nodes[i].height+24;
    }
}

// Grava a posição automática antes de uma edição, para o quadro não se rearranjar sozinho.
void GraphEditor::place(Json& items) const {
    for (Index i = 0; i < nodes.size(); ++i) {
        if (field(items[i],"x").is_number() && field(items[i],"y").is_number()) continue;
        items[i]["x"] = std::round(nodes[i].x);
        items[i]["y"] = std::round(nodes[i].y);
    }
}

void GraphEditor::addNode(Json& graph, const Json& catalog, const std::string& type, float x, float y) {
    auto& items = graph.at("nodes");
    place(items);
    nodeId = nextNodeId(items);
    Json node{{"id",nodeId},{"type",type},{"x",std::round(std::max(0.f,x))},{"y",std::round(std::max(0.f,y))}};
    fitNode(node,field(catalog,type));
    items.push_back(std::move(node));
}

bool GraphEditor::canvas(Json& graph, const Json& catalog) {
    auto& items = graph.at("nodes");
    auto& edges = graph.at("edges");
    const auto& io = ImGui::GetIO();
    const float line = ImGui::GetTextLineHeight(), row = rowHeight();
    auto origin = ImGui::GetCursorScreenPos();
    const auto corner = origin;
    float left = 0, top = 0;
    for (const auto& node : nodes) {
        left = std::min(left,node.x-inset);
        top = std::min(top,node.y-inset);
    }
    origin = {origin.x-left,origin.y-top};
    const Index output = findPin(pendingOutput,true);
    auto* list = ImGui::GetWindowDrawList();
    const auto accent = ImGui::GetColorU32(amber);
    const auto muted = ImGui::GetColorU32(ImGuiCol_TextDisabled);
    const auto errorColor = ImGui::GetColorU32(warning);
    const auto color = [&](std::string_view type) {
        const auto* kind = kindOf(type);
        return kind ? ImGui::GetColorU32(kind->color) : muted;
    };
    const auto port = [&](Index index) -> ImVec2 {
        const auto& pin = pins[index];
        const auto& node = nodes[pin.node];
        return {origin.x+node.x+(pin.output ? cardWidth : 0),origin.y+node.y+pin.y};
    };
    const auto wire = [&](ImVec2 a, ImVec2 b, ImU32 tint) {
        const float bend = std::max(34.f,std::abs(b.x-a.x)*.45f);
        list->AddBezierCubic(a,{a.x+bend,a.y},{b.x-bend,b.y},b,tint,2);
    };
    for (const auto& link : links) {
        if (link.from == missing || link.to == missing) continue;
        const auto a = port(link.from), b = port(link.to);
        const float bend = std::max(34.f,std::abs(b.x-a.x)*.45f);
        if (ImGui::IsRectVisible({std::min(a.x,b.x-bend),std::min(a.y,b.y)-5},{std::max(a.x+bend,b.x),std::max(a.y,b.y)+5}))
            wire(a,b,link.error ? errorColor : color(pins[link.from].type));
    }

    Index removeEdge = missing, connectTo = missing, moving = missing;
    // Soltar um arraste sem ligar desiste da ligação; o clique simples a mantém.
    const bool dropped = ImGui::IsMouseReleased(0) && io.MouseDragMaxDistanceSqr[0] > 36;
    bool refused = false;
    float width = 0, height = line+20;
    for (Index i = 0; i < nodes.size(); ++i) {
        const auto& node = nodes[i];
        const ImVec2 a{origin.x+node.x,origin.y+node.y}, b{a.x+cardWidth,a.y+node.height};
        width = std::max(width,b.x-corner.x);
        height = std::max(height,b.y-corner.y);
        const bool addressable = findNode(node.id) == i;
        const bool selected = addressable && nodeId == node.id;
        // O nó escolhido continua ativo ao ser arrastado para fora da área visível.
        if (!selected && !ImGui::IsRectVisible({a.x-6,a.y},{b.x+6,b.y})) continue;
        if (addressable) pushKey(node.id);
        else ImGui::PushID(static_cast<int>(i));
        ImGui::SetCursorScreenPos(a);
        ImGui::SetNextItemAllowOverlap();
        ImGui::InvisibleButton("##no",{cardWidth,node.height},ImGuiButtonFlags_EnableNav);
        const bool hovered = ImGui::IsItemHovered(), focused = ImGui::IsItemFocused();
        if (addressable && ImGui::IsItemActivated()) {
            nodeId = node.id;
            grabX = io.MousePos.x-a.x;
            grabY = io.MousePos.y-a.y;
        }
        if (addressable && ImGui::IsItemActive() && ImGui::IsMouseDragging(0,3)) moving = i;
        if (ImGui::BeginItemTooltip()) {
            ImGui::Text("ID: %.*s",static_cast<int>(node.id.size()),node.id.data());
            if (node.error) {
                issue(node.error);
                if (!node.detail.empty()) ImGui::Text("%.*s",static_cast<int>(node.detail.size()),node.detail.data());
            }
            ImGui::EndTooltip();
        }
        list->AddRectFilled(a,b,ImGui::GetColorU32(hovered ? ImGuiCol_FrameBgHovered : ImGuiCol_FrameBg),4);
        list->AddRect(a,b,selected || focused ? accent : node.error ? errorColor : ImGui::GetColorU32(ImGuiCol_Border),4,0,
            selected ? 2.f : 1.f);
        const auto label = [&](ImVec2 position, float right, ImU32 tint, std::string_view value) {
            const ImVec4 clip{position.x,a.y,right,b.y};
            list->AddText(nullptr,0,position,tint,value.data(),value.data()+value.size(),0,&clip);
        };
        label({a.x+9,a.y+5},b.x-8,ImGui::GetColorU32(ImGuiCol_Text),node.title.empty() ? "Tipo ausente" : node.title);
        label({a.x+9,a.y+5+line},b.x-8,node.error ? errorColor : muted,node.subtitle.empty() ? "Sem ID" : node.subtitle);

        for (Index p = node.firstPin; addressable && p < node.firstPin+node.inputs+node.outputs; ++p) {
            const auto& pin = pins[p];
            const auto index = p-node.firstPin-(pin.output ? node.inputs : 0);
            const bool shared = index < (pin.output ? node.inputs : node.outputs);
            const float area = shared ? cardWidth*.5f : cardWidth;
            const auto at = port(p);
            const bool exec = pin.type == "exec", linkable = !reference(pin.type);
            const bool compatible = !pin.output && output != missing && pins[output].type == pin.type &&
                (exec || pins[output].node != i);
            ImGui::PushID(pin.output);
            pushKey(pin.name);
            ImGui::SetCursorScreenPos({pin.output ? b.x-area : a.x-6,at.y-row*.5f});
            const bool pressed = ImGui::InvisibleButton("##pino",{area+6,row},ImGuiButtonFlags_EnableNav);
            const bool over = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
            if (ImGui::IsItemActivated()) {
                nodeId = node.id;
                if (pin.output) {
                    auto endpoint = endpointOf(node.id,pin.name);
                    if (pendingOutput == endpoint) pendingOutput.clear();
                    else pendingOutput = std::move(endpoint);
                    connectionMessage = nullptr;
                }
            }
            if (!pin.output && output != missing && (pressed || (over && ImGui::IsMouseReleased(0)))) {
                if (compatible) connectTo = p;
                else refused = true;
            }
            const auto tint = output == p || (compatible && over) ? accent : color(pin.type);
            if (exec) {
                const ImVec2 tip{at.x+6,at.y}, up{at.x-5,at.y-6}, down{at.x-5,at.y+6};
                if (pin.links) list->AddTriangleFilled(up,tip,down,tint);
                else list->AddTriangle(up,tip,down,tint,1.5f);
            } else if (!linkable) list->AddRectFilled({at.x-4,at.y-4},{at.x+4,at.y+4},tint);
            else if (pin.links) list->AddCircleFilled(at,5,tint);
            else list->AddCircle(at,5,tint,0,1.5f);
            // "entrada" e "saida" são os nomes comuns da execução; o triângulo já diz isso.
            if (!exec || (pin.name != "entrada" && pin.name != "saida")) {
                const float y = at.y-line*.5f;
                const float size = ImGui::CalcTextSize(pin.name.data(),pin.name.data()+pin.name.size()).x;
                if (pin.output) label({std::max(b.x-area,b.x-12-size),y},b.x-8,muted,pin.name);
                else {
                    const float right = a.x+area-4;
                    label({a.x+12,y},right,muted,pin.name);
                    const auto& value = field(field(items[i],"values"),pin.name);
                    char number[32];
                    std::string_view shown = text(value);
                    if (value.is_number()) {
                        std::snprintf(number,sizeof(number),"%.6g",value.get<double>());
                        shown = number;
                    } else if (value.is_boolean()) shown = value.get<bool>() ? "sim" : "não";
                    if (!exec && !pin.links) label({a.x+20+size,y},right,ImGui::GetColorU32(ImGuiCol_Text),shown);
                }
            }
            if (ImGui::BeginItemTooltip()) {
                ImGui::Text("%.*s: %s",static_cast<int>(pin.name.size()),pin.name.data(),kindLabel(pin.type));
                ImGui::TextDisabled("%s",!linkable ? "Escolha o parâmetro no painel do nó."
                    : pin.output ? "Arraste até uma entrada, ou clique aqui e depois nela."
                                 : "Botão direito: desligar.");
                ImGui::EndTooltip();
            }
            if (linkable && ImGui::BeginPopupContextItem("##ligacoes")) {
                ImGui::TextUnformatted("Desligar de");
                ImGui::Separator();
                for (Index j = 0; j < links.size(); ++j) {
                    if ((pin.output ? links[j].from : links[j].to) != p) continue;
                    ImGui::PushID(static_cast<int>(j));
                    if (choice(text(edges[j][pin.output ? 1 : 0]),false,links[j].error ? "Ligação inválida" : "")) removeEdge = j;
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
    if (output != missing && ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem))
        wire(port(output),io.MousePos,accent);
    ImGui::SetCursorScreenPos(corner);
    ImGui::Dummy({width+inset,height+inset});
    if (nodes.empty()) {
        ImGui::SetCursorScreenPos({corner.x+inset,corner.y+line});
        ImGui::TextDisabled("Clique com o botão direito para adicionar um nó.");
    }
    const std::string* added = nullptr;
    ImVec2 position;
    ImGui::SetNextWindowSizeConstraints({230,0},{360,420});
    if (ImGui::BeginPopupContextWindow("##novo_no",ImGuiPopupFlags_MouseButtonRight | ImGuiPopupFlags_NoOpenOverItems)) {
        position = ImGui::GetMousePosOnOpeningCurrentPopup();
        added = nodeChoice(catalog);
        ImGui::EndPopup();
    }

    if (added) addNode(graph,catalog,*added,position.x-origin.x,position.y-origin.y);
    else if (removeEdge != missing) {
        place(items);
        eraseAt(edges,removeEdge);
        connectionMessage = nullptr;
    } else if (connectTo != missing) {
        const auto& pin = pins[connectTo];
        if (std::ranges::any_of(links,[&](const LinkView& link) { return link.from == output && link.to == connectTo; })) {
            connectionMessage = "Essa ligação já existe. Use o botão direito no pino para desligar.";
            if (dropped) pendingOutput.clear();
            return false;
        }
        place(items);
        auto destination = endpointOf(nodes[pin.node].id,pin.name);
        // Uma entrada de valor recebe uma só ligação; a nova substitui a anterior.
        if (pin.type != "exec") edges.erase(std::remove_if(edges.begin(),edges.end(),[&](const Json& edge) {
            return edge.is_array() && edge.size() == 2 && text(edge[1]) == destination;
        }),edges.end());
        edges.push_back(Json::array({pendingOutput,std::move(destination)}));
        pendingOutput.clear();
        connectionMessage = nullptr;
    } else if (refused) {
        connectionMessage = "Estes pinos têm tipos diferentes. Escolha uma entrada da mesma cor.";
        if (dropped) pendingOutput.clear();
        return false;
    } else if (moving != missing) {
        place(items);
        items[moving]["x"] = std::round(std::max(0.f,io.MousePos.x-origin.x-grabX));
        items[moving]["y"] = std::round(std::max(0.f,io.MousePos.y-origin.y-grabY));
    } else {
        if (dropped) pendingOutput.clear();
        return false;
    }
    return true;
}

void GraphEditor::nodePanel(Json& graph, const Json& catalog, Json& d) {
    auto& items = graph.at("nodes");
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo("##adicionar","Adicionar nó",ImGuiComboFlags_HeightLarge)) {
        const auto* added = nodeChoice(catalog);
        ImGui::EndCombo();
        if (added) {
            float y = inset;
            for (const auto& node : nodes) y = std::max(y,node.y+node.height+24);
            addNode(graph,catalog,*added,inset,y);
            return;
        }
    }
    const Index index = findNode(nodeId);
    if (index == missing) {
        ImGui::TextWrapped("Selecione um nó no quadro para editar seu tipo e suas entradas.");
        return;
    }
    auto& node = items[index];
    const auto& view = nodes[index];
    pushKey(nodeId);
    ImGui::Separator();
    ImGui::TextWrapped("ID: %s",nodeId.c_str());
    ImGui::TextUnformatted("Tipo de nó");
    ImGui::SetNextItemWidth(-1);
    const std::string* replacement = nullptr;
    if (ImGui::BeginCombo("##tipo",view.title.empty() ? "Tipo ausente" : view.title.data(),ImGuiComboFlags_HeightLarge)) {
        replacement = nodeChoice(catalog,text(node,"type"));
        ImGui::EndCombo();
    }
    if (replacement) {
        node["type"] = *replacement;
        fitNode(node,field(catalog,*replacement));
        ImGui::PopID();
        return;
    }
    const auto& entry = field(catalog,text(node,"type"));
    if (const auto& target = text(entry,"target"); view.kind == "event" && !target.empty())
        ImGui::TextWrapped("Use em: %s",target == "switch" ? "interruptor" : target == "npc" ? "NPC" : "objeto");
    if (usesVariable(entry)) {
        const auto& variable = text(node,"variavel");
        const std::string* selected = nullptr;
        ImGui::TextUnformatted("Variável");
        ImGui::SetNextItemWidth(-1);
        if (ImGui::BeginCombo("##variavel",variable.empty() ? "Escolher variável" : variable.c_str())) {
            const auto& variables = graph.at("variables");
            if (variables.empty()) ImGui::TextDisabled("Crie uma na aba Variáveis.");
            for (auto it = variables.begin(); it != variables.end(); ++it) {
                pushKey(it.key());
                if (choice(it.key(),it.key() == variable,kindLabel(text(*it,"tipo")))) selected = &it.key();
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        if (selected) node["variavel"] = *selected;
    }
    if (text(node,"type") == "valor.comparar") {
        const auto* current = operationOf(text(node,"operacao"));
        ImGui::TextUnformatted("Comparação");
        ImGui::SetNextItemWidth(-1);
        if (ImGui::BeginCombo("##operacao",current ? current->label : "Escolher comparação")) {
            for (const auto& operation : operations)
                if (ImGui::Selectable(operation.label,&operation == current)) node["operacao"] = operation.symbol;
            ImGui::EndCombo();
        }
    }
    for (Index p = view.firstPin; p < view.firstPin+view.inputs; ++p) {
        const auto& pin = pins[p];
        if (pin.type == "exec") continue;
        pushKey(pin.name);
        ImGui::Spacing();
        ImGui::Text("%.*s (%s)",static_cast<int>(pin.name.size()),pin.name.data(),kindLabel(pin.type));
        auto& values = node["values"];
        if (!values.is_object()) values = Json::object();
        const std::string name(pin.name);
        if (reference(pin.type)) {
            auto& parameters = graph.at("parameters");
            const auto& parameter = text(field(values,name));
            std::string selected;
            ImGui::SetNextItemWidth(-1);
            if (ImGui::BeginCombo("##entrada",parameter.empty() ? "Escolher parâmetro" : parameter.c_str())) {
                for (auto it = parameters.begin(); it != parameters.end(); ++it) {
                    if (text(*it) != pin.type) continue;
                    pushKey(it.key());
                    if (choice(it.key(),it.key() == parameter)) selected = it.key();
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
        } else if (pin.links) ImGui::TextDisabled("O valor vem da ligação.");
        else if (text(field(field(entry,"inputs"),name),"type") == "variavel") ImGui::TextWrapped("Ligue um valor a esta entrada.");
        else if (text(node,"type") == "npc.animar" && name == "pose") {
            const std::string current = text(field(values,name));
            const char* selected = nullptr;
            ImGui::SetNextItemWidth(-1);
            if (ImGui::BeginCombo("##pose",current.empty() ? "Escolher pose" : current.c_str())) {
                for (const char* pose : poseNames) {
                    pushKey(pose);
                    if (choice(pose,current == pose)) selected = pose;
                    ImGui::PopID();
                }
                ImGui::EndCombo();
            }
            if (selected) values[name] = selected;
        } else if (text(node,"type") == "npc.falar" && name == "fala") {
            const std::string current = text(field(values,name));
            const auto& parameter = text(field(values,"npc"));
            std::vector<const Json*> lines;
            std::vector<std::string> npcIds;
            const auto collect = [&](const std::string& npcId) {
                if (std::ranges::find(npcIds,npcId) != npcIds.end()) return;
                npcIds.push_back(npcId);
                const auto& npc = field(field(d,"npcs"),npcId);
                const auto add = [&](const Json& line) {
                    if (line.is_object() && (!text(line,"id").empty() || !text(line,"title").empty()))
                        lines.push_back(&line);
                };
                for (const auto& category : field(npc,"categories"))
                    for (const auto& line : field(category,"lines")) add(line);
                for (const auto& line : field(npc,"uncategorized")) add(line);
            };
            const auto& bindings = field(d,"bindings");
            if (!parameter.empty()) for (const auto& binding : bindings) {
                if (text(binding,"graph") != graphId) continue;
                const auto& npcId = text(field(field(binding,"refs"),parameter));
                if (!npcId.empty()) collect(npcId);
            }
            std::string chosen;
            ImGui::SetNextItemWidth(-1);
            if (ImGui::BeginCombo("##fala",current.empty() ? "Escolher fala" : current.c_str())) {
                if (lines.empty()) ImGui::TextDisabled("Nenhuma fala do NPC deste parâmetro.");
                for (std::size_t i = 0; i < lines.size(); ++i) {
                    const auto& id = text(*lines[i],"id");
                    const auto& title = text(*lines[i],"title");
                    const std::string query = !id.empty() ? id : title;
                    const std::string label = (!title.empty() ? title : query) + " - " + text(*lines[i],"text");
                    pushKey(query + "#" + std::to_string(i));
                    if (choice(label,query == current)) chosen = query;
                    ImGui::PopID();
                }
                ImGui::EndCombo();
            }
            if (!chosen.empty()) values[name] = std::move(chosen);
        } else if (Json value = field(values,name); valueInput(value,pin.type)) values[name] = std::move(value);
        ImGui::PopID();
    }
    if (view.error) {
        ImGui::Spacing();
        issue(view.error);
        if (!view.detail.empty()) ImGui::Text("%.*s",static_cast<int>(view.detail.size()),view.detail.data());
    }
    ImGui::Spacing();
    if (ImGui::Button("Remover nó",{-1,0})) ImGui::OpenPopup("##remover_no");
    if (ImGui::BeginPopup("##remover_no")) {
        ImGui::TextUnformatted("Remover o nó e suas ligações?");
        if (ImGui::Button("Remover")) {
            auto& edges = graph.at("edges");
            place(items);
            edges.erase(std::remove_if(edges.begin(),edges.end(),[&](const Json& edge) { return touches(edge,nodeId); }),edges.end());
            eraseAt(items,index);
            if (nodeOf(pendingOutput) == nodeId) pendingOutput.clear();
            nodeId.clear();
            connectionMessage = nullptr;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    ImGui::PopID();
}

void GraphEditor::parametersPanel(Json& graph, Json& d) {
    auto& parameters = graph.at("parameters");
    if (ImGui::Button("Novo parâmetro",{-1,0})) {
        draftName.clear();
        ImGui::OpenPopup("##novo_parametro");
    }
    if (namePopup("##novo_parametro","ID do parâmetro",draftName,parameters)) parameters[draftName] = referenceTypes[0];
    if (parameters.empty()) ImGui::TextWrapped("Um parâmetro é a luz, o objeto, o NPC ou o lugar que cada item da cena escolhe ao usar este blueprint.");
    for (auto it = parameters.begin(); it != parameters.end(); ++it) {
        const auto& key = it.key();
        pushKey(key);
        ImGui::Separator();
        ImGui::TextWrapped("%s",key.c_str());
        if (const auto* type = typeChoice(referenceTypes,text(*it))) *it = type;
        bool rename = false;
        const bool changed = renameOrRemove(key,parameters,draftName,rename);
        ImGui::PopID();
        if (!changed) continue;
        updateBindings(d,"refs",graphId,key,rename ? &draftName : nullptr);
        for (Index i = 0; i < nodes.size(); ++i) {
            auto& node = graph.at("nodes")[i];
            for (Index p = nodes[i].firstPin; p < nodes[i].firstPin+nodes[i].inputs; ++p) {
                const std::string pin(pins[p].name);
                if (!reference(pins[p].type) || text(field(field(node,"values"),pin)) != key) continue;
                if (rename) node["values"][pin] = draftName;
                else node["values"].erase(pin);
            }
        }
        if (rename) parameters[draftName] = std::move(*it);
        parameters.erase(it);
        break;
    }
}

void GraphEditor::variablesPanel(Json& graph, Json& d) {
    auto& variables = graph.at("variables");
    if (ImGui::Button("Nova variável",{-1,0})) {
        draftName.clear();
        ImGui::OpenPopup("##nova_variavel");
    }
    if (namePopup("##nova_variavel","ID da variável",draftName,variables))
        variables[draftName] = Json{{"tipo",variableTypes[0]},{"valor",initial(variableTypes[0])},{"ajustavel",false}};
    if (variables.empty()) ImGui::TextWrapped("Uma variável guarda um valor que os nós leem e gravam. Cada objeto tem a sua.");
    for (auto it = variables.begin(); it != variables.end(); ++it) {
        const auto& key = it.key();
        auto& variable = *it;
        pushKey(key);
        ImGui::Separator();
        ImGui::TextWrapped("%s",key.c_str());
        if (const auto* type = typeChoice(variableTypes,text(variable,"tipo"))) {
            variable["tipo"] = type;
            variable["valor"] = initial(type);
            updateBindings(d,"values",graphId,key,nullptr);
        }
        ImGui::TextUnformatted("Valor inicial");
        valueInput(variable["valor"],text(variable,"tipo"));
        bool adjustable = flag(variable,"ajustavel");
        if (ImGui::Checkbox("Ajustar em cada objeto",&adjustable)) {
            variable["ajustavel"] = adjustable;
            if (!adjustable) updateBindings(d,"values",graphId,key,nullptr);
        }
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
        variables.erase(it);
        break;
    }
}

void GraphEditor::diagnosticsPanel(Json& graph) {
    bool any = false;
    for (const auto& node : nodes) {
        if (!node.error) continue;
        any = true;
        ImGui::TextWrapped("%.*s",static_cast<int>(node.id.size()),node.id.data());
        issue(node.error);
        if (!node.detail.empty()) ImGui::Text("%.*s",static_cast<int>(node.detail.size()),node.detail.data());
        ImGui::Separator();
    }
    auto& edges = graph.at("edges");
    for (Index i = 0; i < links.size() && i < edges.size(); ++i) {
        if (!links[i].error) continue;
        any = true;
        ImGui::PushID(static_cast<int>(i));
        const auto& edge = edges[i];
        if (edge.is_array() && edge.size() == 2) ImGui::TextWrapped("%s / %s",text(edge[0]).c_str(),text(edge[1]).c_str());
        issue(links[i].error);
        const bool remove = ImGui::SmallButton("Remover ligação");
        ImGui::Separator();
        ImGui::PopID();
        if (remove) {
            eraseAt(edges,i);
            break;
        }
    }
    if (!any) ImGui::TextWrapped("Nenhum problema nos nós e ligações. Use Validar para conferir os vínculos da cena.");
}

void GraphEditor::draw(Json& d, const Json& catalog) {
    ImGui::PushID(this);
    auto& graphs = d.at("graphs");
    auto selectGraph = [&](const std::string& id) {
        graphId = id;
        nodeId.clear();
        pendingOutput.clear();
        connectionMessage = nullptr;
    };
    if (ImGui::Button("Novo blueprint")) {
        draftName.clear();
        ImGui::OpenPopup("##novo_blueprint");
    }
    if (namePopup("##novo_blueprint","ID do blueprint",draftName,graphs) && graphs.is_object()) {
        graphs[draftName] = Json{{"formato",2},{"nodes",Json::array()},{"edges",Json::array()},
            {"parameters",Json::object()},{"variables",Json::object()}};
        selectGraph(draftName);
    }
    ImGui::SameLine();
    const char* preview = graphId.empty() ? "Abrir blueprint" : graphId.c_str();
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo("##blueprints",preview,ImGuiComboFlags_HeightLarge)) {
        if (!graphs.is_object() || graphs.empty()) ImGui::TextDisabled("Nenhum blueprint criado.");
        else for (auto it = graphs.begin(); it != graphs.end(); ++it) {
            pushKey(it.key());
            if (choice(it.key(),it.key() == graphId) && it.key() != graphId) selectGraph(it.key());
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    if (!graphId.empty()) wrappedTooltip(graphId.c_str());
    if (!graphs.is_object() || !catalog.is_object()) {
        issue("Biblioteca ou catálogo indisponível.");
    } else if (graphId.empty()) {
        ImGui::TextWrapped("Crie um blueprint ou abra um existente para ligar eventos a ações.");
    } else if (auto graph = graphs.find(graphId); graph != graphs.end()) {
        if (!field(*graph,"nodes").is_array() || !field(*graph,"edges").is_array() || !field(*graph,"parameters").is_object() ||
            !field(*graph,"variables").is_object()) {
            issue("Estrutura inválida: o blueprint precisa de nós, ligações, parâmetros e variáveis.");
        } else {
            pushKey(graphId);
            const float spacing = ImGui::GetStyle().ItemSpacing.x;
            const float width = std::max(260.f,ImGui::GetContentRegionAvail().x-panelWidth-spacing);
            describe(*graph,catalog);
            if (findPin(pendingOutput,true) == missing) pendingOutput.clear();
            if (ImGui::IsMouseClicked(0)) connectionMessage = nullptr;
            if (connectionMessage) issue(connectionMessage);
            else if (!pendingOutput.empty()) ImGui::TextWrapped("Saída %s: escolha a entrada. Esc cancela.",pendingOutput.c_str());
            else ImGui::TextWrapped("Arraste de uma saída até uma entrada da mesma cor. Botão direito: adicionar nó ou desligar pino.");
            bool changed = false;
            if (ImGui::BeginChild("##quadro",{width,0},ImGuiChildFlags_Borders,ImGuiWindowFlags_HorizontalScrollbar))
                changed = canvas(*graph,catalog);
            ImGui::EndChild();
            if (changed) describe(*graph,catalog);
            ImGui::SameLine();
            if (ImGui::BeginChild("##propriedades",{0,0},ImGuiChildFlags_Borders) && ImGui::BeginTabBar("##grafo")) {
                if (ImGui::BeginTabItem("Nó")) {
                    if (ImGui::BeginChild("##dados_no")) nodePanel(*graph,catalog,d);
                    ImGui::EndChild();
                    ImGui::EndTabItem();
                }
                if (ImGui::BeginTabItem("Parâmetros")) {
                    if (ImGui::BeginChild("##dados_parametros")) parametersPanel(*graph,d);
                    ImGui::EndChild();
                    ImGui::EndTabItem();
                }
                if (ImGui::BeginTabItem("Variáveis")) {
                    if (ImGui::BeginChild("##dados_variaveis")) variablesPanel(*graph,d);
                    ImGui::EndChild();
                    ImGui::EndTabItem();
                }
                const bool hasIssues = std::any_of(nodes.begin(),nodes.end(),[](const NodeView& node) { return node.error; }) ||
                    std::any_of(links.begin(),links.end(),[](const LinkView& link) { return link.error; });
                if (ImGui::BeginTabItem(hasIssues ? "Erros *###erros" : "Erros###erros")) {
                    if (ImGui::BeginChild("##dados_erros")) diagnosticsPanel(*graph);
                    ImGui::EndChild();
                    ImGui::EndTabItem();
                }
                ImGui::EndTabBar();
            }
            ImGui::EndChild();
            nodes.clear();
            pins.clear();
            ImGui::PopID();
        }
    } else {
        pendingOutput.clear();
        nodeId.clear();
        connectionMessage = nullptr;
        issue("Este blueprint não está mais na biblioteca. Abra outro ou restaure a alteração.");
    }
    ImGui::PopID();
}

void GraphEditor::inspector(Json& d, const Json& entities, const std::string& id) {
    const auto& kind = text(field(entities,id),"kind");
    if (kind != "switch" && kind != "asset" && kind != "npc") return;
    ImGui::PushID(this);
    pushKey(id);
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::TextColored(amber,"BLUEPRINT");
    auto& bindings = d.at("bindings");
    const auto& graphs = d.at("graphs");
    if (!bindings.is_object() || !graphs.is_object()) {
        issue("Biblioteca ou vínculos indisponíveis.");
        ImGui::PopID();
        ImGui::PopID();
        return;
    }
    const auto& boundId = text(field(bindings,id),"graph");
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo("##vincular",boundId.empty() ? "Sem blueprint" : boundId.c_str(),ImGuiComboFlags_HeightLarge)) {
        if (bindings.contains(id)) ImGui::TextWrapped("Trocar o blueprint limpa as referências e os ajustes.");
        const bool remove = ImGui::Selectable("Sem blueprint",!bindings.contains(id));
        const std::string* replacement = nullptr;
        if (graphs.empty()) ImGui::TextDisabled("Nenhum blueprint na Biblioteca.");
        for (auto it = graphs.begin(); it != graphs.end(); ++it) {
            pushKey(it.key());
            if (choice(it.key(),it.key() == boundId) && it.key() != boundId) replacement = &it.key();
            ImGui::PopID();
        }
        ImGui::EndCombo();
        if (remove) bindings.erase(id);
        else if (replacement) {
            auto& binding = bindings[id];
            if (!binding.is_object()) binding = Json::object();
            binding["graph"] = *replacement;
            binding["refs"] = Json::object();
            binding.erase("values");
        }
    }
    if (auto binding = bindings.find(id); binding != bindings.end()) {
        const auto& graphIdNow = text(*binding,"graph");
        const auto& graph = field(graphs,graphIdNow);
        if (graphIdNow.empty()) issue("Vínculo sem ID de blueprint.");
        else if (!graphs.contains(graphIdNow)) {
            issue("Blueprint vinculado não encontrado:");
            ImGui::TextWrapped("%s",graphIdNow.c_str());
        } else {
            ImGui::TextWrapped("%s",graphIdNow.c_str());
        }
        const auto& parameters = field(graph,"parameters");
        if (graphs.contains(graphIdNow) && !parameters.is_object()) issue("O blueprint não tem uma tabela de parâmetros válida.");
        if (parameters.is_object() && parameters.empty()) ImGui::TextDisabled("Nenhuma entrada declarada.");
        const auto house = houseOf(id);
        if (parameters.is_object()) for (auto it = parameters.begin(); it != parameters.end(); ++it) {
            pushKey(it.key());
            ImGui::Spacing();
            ImGui::TextWrapped("%s",it.key().c_str());
            const auto& targetType = text(*it);
            if (targetType != "asset" && targetType != "light" && targetType != "npc" && targetType != "lugar") {
                issue("Tipo não configurável neste inspetor; use luz, objeto, NPC ou lugar.");
                ImGui::PopID();
                continue;
            }
            const bool connection = targetType == "asset";
            const auto accepts = [&](const Json& entity, const std::string& key) {
                if (targetType == "asset") return key != id && connectable(d,entity,key,house);
                if (targetType == "light") return localLight(entity,key,house);
                if (targetType == "npc") return localNpc(entity,key,house);
                return localPlace(entity,key,house);
            };
            const auto& ref = field(field(*binding,"refs"),it.key());
            const auto& targetId = text(ref);
            const auto& target = field(entities,targetId);
            const bool valid = accepts(target,targetId);
            // O nome no seletor é seguido pelo ID completo, quebrado na largura da faixa.
            const auto* label = valid ? entityName(target,targetId).data() : !targetId.empty() ? "Referência inválida" :
                                connection ? "Escolher objeto" : targetType == "light" ? "Escolher luz" :
                                targetType == "npc" ? "Escolher NPC" : "Escolher lugar";
            bool clear = false;
            const std::string* selected = nullptr;
            ImGui::SetNextItemWidth(-1);
            if (ImGui::BeginCombo("##alvo",label,ImGuiComboFlags_HeightLarge)) {
                clear = ImGui::Selectable("Sem referência",ref.is_null());
                bool any = false;
                for (auto e = entities.begin(); e != entities.end(); ++e) {
                    if (!accepts(*e,e.key())) continue;
                    any = true;
                    pushKey(e.key());
                    if (choice(entityName(*e,e.key()),valid && e.key() == targetId,e.key())) selected = &e.key();
                    ImGui::PopID();
                }
                if (!any) ImGui::TextWrapped("%s",connection ? "Nenhum outro objeto desta casa tem um blueprint com o evento objeto.ligado."
                                                             : targetType == "light" ? "Nenhuma luz nesta casa."
                                                             : targetType == "npc" ? "Nenhum NPC nesta casa."
                                                             : "Nenhum lugar desta casa.");
                ImGui::EndCombo();
            }
            if (valid) wrappedTooltip(label);
            if (valid) ImGui::TextWrapped("%s",targetId.c_str());
            else if (!targetId.empty()) {
                issue(connection ? "O objeto não existe, é de outra casa ou não tem um blueprint que receba ligação:"
                                 : targetType == "light" ? "A luz não existe ou não pertence a esta casa:"
                                 : targetType == "npc" ? "O NPC não existe ou não pertence a esta casa:"
                                 : "O lugar não existe, é de outra casa ou não tem o tipo certo:");
                ImGui::TextWrapped("%s",targetId.c_str());
            } else if (!ref.is_null()) issue("Referência malformada.");
            else issue(connection ? "Falta escolher o objeto a ligar."
                                 : targetType == "light" ? "Falta escolher uma luz."
                                 : targetType == "npc" ? "Falta escolher um NPC."
                                 : "Falta escolher um lugar.");
            if (selected && (!valid || *selected != targetId)) {
                auto& refs = (*binding)["refs"];
                if (!refs.is_object()) refs = Json::object();
                refs[it.key()] = *selected;
            } else if (clear) {
                auto refs = binding->find("refs");
                if (refs != binding->end() && refs->is_object()) refs->erase(it.key());
            }
            ImGui::PopID();
        }
        if (auto refs = binding->find("refs"); refs != binding->end()) {
            if (!refs->is_object()) issue("Tabela de referências inválida; escolha um alvo para refazê-la.");
            else for (auto it = refs->begin(); it != refs->end(); ++it) {
                if (parameters.is_object() && parameters.contains(it.key())) continue;
                pushKey(it.key());
                issue("Referência obsoleta:");
                ImGui::TextWrapped("%s / %s",it.key().c_str(),text(*it).c_str());
                const bool remove = ImGui::SmallButton("Remover referência");
                ImGui::PopID();
                if (remove) {
                    refs->erase(it);
                    break;
                }
            }
        }
        const auto& variables = field(graph,"variables");
        for (auto it = variables.begin(); it != variables.end(); ++it) {
            if (!flag(*it,"ajustavel")) continue;
            pushKey(it.key());
            ImGui::Spacing();
            ImGui::TextWrapped("%s",it.key().c_str());
            const auto& type = text(*it,"tipo");
            const auto& adjusted = field(field(*binding,"values"),it.key());
            const bool own = !adjusted.is_null();
            Json value = own ? adjusted : field(*it,"valor");
            if (valueInput(value,type)) (*binding)["values"][it.key()] = std::move(value);
            else if (own && ImGui::SmallButton("Voltar ao valor do blueprint")) (*binding)["values"].erase(it.key());
            ImGui::PopID();
        }
        if (auto values = binding->find("values"); values != binding->end() && values->is_object()) {
            for (auto it = values->begin(); it != values->end(); ++it) {
                const auto& variable = field(variables,it.key());
                if (flag(variable,"ajustavel") && literal(*it,text(variable,"tipo"))) continue;
                pushKey(it.key());
                issue("Ajuste obsoleto:");
                ImGui::TextWrapped("%s",it.key().c_str());
                const bool remove = ImGui::SmallButton("Remover ajuste");
                ImGui::PopID();
                if (remove) {
                    values->erase(it);
                    break;
                }
            }
            if (values->empty()) binding->erase("values");
        }
    } else ImGui::TextWrapped("Escolha um blueprint da Biblioteca para configurar este objeto.");
    ImGui::PopID();
    ImGui::PopID();
}
} // namespace venn
