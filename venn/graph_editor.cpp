#include "graph_editor.hpp"

#include <imgui.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <functional>
#include <numeric>
#include <utility>

namespace venn {
namespace {
using Json = nlohmann::json;
using Index = std::size_t;
constexpr Index missing = static_cast<Index>(-1);
constexpr ImVec4 amber{.95f,.74f,.47f,1};
constexpr ImVec4 warning{1,.59f,.46f,1};
constexpr float cardWidth = 222, inset = 12, panelWidth = 294;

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
bool nameInput(std::string& value) {
    return ImGui::InputText("##nome",value.data(),value.capacity()+1,
        ImGuiInputTextFlags_CallbackResize | ImGuiInputTextFlags_EnterReturnsTrue,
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
    const bool enter = nameInput(draft);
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

bool hasPort(const Json& edge, std::string_view id) {
    return edge.is_array() && ((!edge.empty() && text(edge[0]) == id) ||
        (edge.size() > 1 && text(edge[1]) == id));
}

void eraseAt(Json& array, Index index) {
    array.erase(array.begin()+static_cast<Json::difference_type>(index));
}

bool actionTarget(const Json& catalog, const std::string& target) {
    return !target.empty() && std::any_of(catalog.begin(),catalog.end(),[&](const Json& entry) {
        return text(entry,"kind") == "action" && text(entry,"target") == target;
    });
}

// Cada entrada nomeada pertence ao grafo; só os vínculos desse grafo são ajustados.
void updateBindingKeys(Json& bindings, const std::string& graph, const std::string& oldKey,
                       const std::string* newKey) {
    if (!bindings.is_object()) return;
    for (auto& binding : bindings) {
        if (text(binding,"graph") != graph) continue;
        auto refs = binding.find("refs");
        if (refs == binding.end() || !refs->is_object()) continue;
        const auto old = refs->find(oldKey);
        if (old == refs->end()) {
            if (newKey) refs->erase(*newKey);
            continue;
        }
        if (newKey) (*refs)[*newKey] = std::move(*old);
        refs->erase(old);
    }
}

std::string_view houseOf(std::string_view id) {
    const auto slash = id.find('/');
    return slash == id.npos ? std::string_view{} : id.substr(0,slash);
}

bool localLight(const Json& entity, std::string_view id, std::string_view house) {
    return !house.empty() && houseOf(id) == house && text(entity,"kind") == "light";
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

void GraphEditor::describe(const Json& graph, const Json& catalog, float actionX, float rowHeight) {
    nodes.clear();
    links.clear();
    const auto& parameters = graph.at("parameters");
    float eventY = ImGui::GetTextLineHeight()+20, actionY = eventY;
    for (const auto& node : graph.at("nodes")) {
        const auto& type = text(node,"type");
        const auto& entry = field(catalog,type);
        const auto& kind = text(entry,"kind");
        const auto& target = text(entry,"target");
        const auto& parameter = text(node,"parameter");
        const char* error = nullptr;
        if (text(node,"id").empty()) error = "Nó sem ID.";
        else if (kind != "event" && kind != "action") error = "Tipo de nó fora do catálogo; troque o tipo.";
        else if (kind == "action") {
            if (parameter.empty()) error = "A ação não tem entrada atribuída.";
            else if (!parameters.contains(parameter)) error = "A entrada atribuída não existe mais.";
            else if (text(parameters.at(parameter)) != target) error = "Tipo da entrada incompatível com a ação.";
        }
        float& y = kind == "event" ? eventY : actionY;
        nodes.push_back({text(node,"id"),type,kind,target,kind == "event" ? inset : actionX,y,error});
        y += rowHeight;
    }
    nodeOrder.resize(nodes.size());
    std::iota(nodeOrder.begin(),nodeOrder.end(),Index{0});
    std::sort(nodeOrder.begin(),nodeOrder.end(),[&](Index a, Index b) { return nodes[a].id < nodes[b].id; });
    for (Index i = 1; i < nodeOrder.size(); ++i) {
        auto& a = nodes[nodeOrder[i-1]];
        auto& b = nodes[nodeOrder[i]];
        if (!a.id.empty() && a.id == b.id) a.error = b.error = "ID de nó duplicado; as ligações são ambíguas.";
    }

    linkOrder.clear();
    for (const auto& edge : graph.at("edges")) {
        LinkView link{missing,missing,nullptr};
        if (!edge.is_array() || edge.size() != 2 || !edge[0].is_string() || !edge[1].is_string()) {
            link.error = "Porta inválida: a ligação precisa de dois IDs de nó.";
        } else {
            link.from = findNode(text(edge[0]));
            link.to = findNode(text(edge[1]));
            if (link.from == missing || link.to == missing) link.error = "Porta inválida: nó ausente ou ambíguo.";
            else if (nodes[link.from].kind != "event" || nodes[link.to].kind != "action")
                link.error = "Porta inválida: só uma saída de evento pode ligar a uma entrada de ação.";
            else linkOrder.push_back(links.size());
        }
        links.push_back(link);
    }
    std::sort(linkOrder.begin(),linkOrder.end(),[&](Index a, Index b) {
        return std::pair{links[a].from,links[a].to} < std::pair{links[b].from,links[b].to};
    });
    for (Index i = 1; i < linkOrder.size(); ++i) {
        const auto& a = links[linkOrder[i-1]];
        auto& b = links[linkOrder[i]];
        if (a.from == b.from && a.to == b.to) b.error = "Ligação duplicada.";
    }
}

void GraphEditor::canvas(Json& graph, float actionX) {
    const float line = ImGui::GetTextLineHeight();
    const float button = ImGui::GetFrameHeight();
    const float header = 2*line+12;
    const float cardHeight = header+button+9;
    const auto origin = ImGui::GetCursorScreenPos();
    const float portY = header+button*.5f;
    const Index output = findNode(pendingOutput);
    auto* list = ImGui::GetWindowDrawList();
    const auto accent = ImGui::GetColorU32(amber);
    const auto muted = ImGui::GetColorU32(ImGuiCol_TextDisabled);
    const auto errorColor = ImGui::GetColorU32(warning);
    auto port = [&](Index index, bool outgoing) -> ImVec2 {
        return {origin.x+nodes[index].x+(outgoing ? cardWidth : 0),origin.y+nodes[index].y+portY};
    };
    auto wire = [&](ImVec2 a, ImVec2 b, ImU32 color, bool arrow) {
        const float bend = std::max(22.f,(b.x-a.x)*.45f);
        list->AddBezierCubic(a,{a.x+bend,a.y},{b.x-bend,b.y},b,color,2);
        if (arrow) list->AddTriangleFilled(b,{b.x-9,b.y-4},{b.x-9,b.y+4},color);
    };
    list->AddText({origin.x+inset,origin.y+5},muted,"Eventos");
    list->AddText({origin.x+actionX,origin.y+5},muted,"Ações");
    for (const auto& link : links) {
        if (link.from == missing || link.to == missing) continue;
        const auto a = port(link.from,nodes[link.from].kind == "event");
        const auto b = port(link.to,nodes[link.to].kind != "action");
        if (ImGui::IsRectVisible({std::min(a.x,b.x)-28,std::min(a.y,b.y)-5},
                                 {std::max(a.x,b.x)+28,std::max(a.y,b.y)+5}))
            wire(a,b,link.error ? errorColor : accent,true);
    }
    if (output != missing && ImGui::IsWindowHovered()) wire(port(output,true),ImGui::GetIO().MousePos,accent,false);

    Index removeEdge = missing, connectTo = missing;
    float height = line+20;
    for (Index i = 0; i < nodes.size(); ++i) {
        const auto& node = nodes[i];
        const ImVec2 a{origin.x+node.x,origin.y+node.y};
        const ImVec2 b{a.x+cardWidth,a.y+cardHeight};
        height = std::max(height,node.y+cardHeight+inset);
        if (!ImGui::IsRectVisible(a,b)) continue;
        const bool event = node.kind == "event", action = node.kind == "action";
        const bool addressable = findNode(node.id) == i;
        const bool selected = addressable && nodeId == node.id;
        if (addressable) pushKey(node.id);
        else ImGui::PushID(static_cast<int>(i));
        ImGui::SetCursorScreenPos(a);
        if (ImGui::InvisibleButton("##no",{cardWidth,header},ImGuiButtonFlags_EnableNav) && addressable) nodeId = node.id;
        const bool hovered = ImGui::IsItemHovered(), focused = ImGui::IsItemFocused();
        list->AddRectFilled(a,b,ImGui::GetColorU32(hovered ? ImGuiCol_FrameBgHovered : ImGuiCol_FrameBg),4);
        list->AddRect(a,b,selected || focused ? accent : node.error ? errorColor : ImGui::GetColorU32(ImGuiCol_Border),4);
        list->PushClipRect({a.x+8,a.y},{b.x-8,b.y},true);
        const auto title = node.type.empty() ? std::string_view("Tipo ausente") : node.type;
        const auto id = node.id.empty() ? std::string_view("Sem ID") : node.id;
        list->AddText({a.x+8,a.y+5},ImGui::GetColorU32(ImGuiCol_Text),title.data(),title.data()+title.size());
        list->AddText({a.x+8,a.y+5+line},node.error ? errorColor : muted,id.data(),id.data()+id.size());
        list->PopClipRect();
        if (ImGui::BeginItemTooltip()) {
            ImGui::Text("%.*s",static_cast<int>(title.size()),title.data());
            ImGui::Text("ID: %.*s",static_cast<int>(id.size()),id.data());
            if (node.error) issue(node.error);
            ImGui::EndTooltip();
        }
        if (addressable && (event || action)) {
            const auto p = port(i,event);
            const bool compatible = action && output != missing;
            list->AddCircleFilled(p,4,output == i || compatible ? accent : muted);
            constexpr float portWidth = 78;
            ImGui::SetCursorScreenPos({event ? b.x-portWidth-9 : a.x+9,a.y+header});
            if (output == i || compatible) ImGui::PushStyleColor(ImGuiCol_Text,amber);
            if (ImGui::Button(event ? "Saída##porta" : "Entrada##porta",{portWidth,0})) {
                nodeId = node.id;
                if (event) {
                    if (pendingOutput == node.id) pendingOutput.clear();
                    else pendingOutput = node.id;
                    connectionMessage = nullptr;
                } else if (output != missing) connectTo = i;
                else ImGui::OpenPopup("##ligacoes");
            }
            if (output == i || compatible) ImGui::PopStyleColor();
            wrappedTooltip(event ? "Clique para iniciar a ligação; botão direito para desligar."
                : compatible ? "Clique para ligar a saída selecionada a esta entrada."
                             : "Selecione uma saída para ligar. Clique aqui para ver ligações existentes.");
            if (ImGui::BeginPopupContextItem("##ligacoes")) {
                ImGui::TextUnformatted("Desligar esta porta de");
                ImGui::Separator();
                bool any = false;
                for (Index j = 0; j < links.size(); ++j) {
                    const auto& edge = graph.at("edges")[j];
                    if (!edge.is_array() || edge.size() != 2) continue;
                    const bool fromHere = text(edge[0]) == node.id;
                    if (!fromHere && text(edge[1]) != node.id) continue;
                    any = true;
                    const auto& other = text(edge[fromHere ? 1 : 0]);
                    ImGui::PushID(static_cast<int>(j));
                    if (choice(other.empty() ? std::string_view("Porta inválida") : std::string_view(other),false,
                               links[j].error ? "Ligação inválida" : "")) removeEdge = j;
                    ImGui::PopID();
                }
                if (!any) ImGui::TextDisabled("Nenhuma ligação nesta porta.");
                ImGui::EndPopup();
            }
        }
        ImGui::PopID();
    }
    ImGui::SetCursorScreenPos(origin);
    ImGui::Dummy({actionX+cardWidth+inset,height});
    if (nodes.empty()) {
        ImGui::SetCursorScreenPos({origin.x+inset,origin.y+line+18});
        ImGui::TextDisabled("Adicione um nó para começar.");
    }
    auto& edges = graph.at("edges");
    if (removeEdge != missing) {
        eraseAt(edges,removeEdge);
        connectionMessage = nullptr;
    } else if (connectTo != missing) {
        const auto pair = std::pair{output,connectTo};
        const auto it = std::lower_bound(linkOrder.begin(),linkOrder.end(),pair,[&](Index index, const auto& key) {
            return std::pair{links[index].from,links[index].to} < key;
        });
        if (it != linkOrder.end() && links[*it].from == output && links[*it].to == connectTo) {
            connectionMessage = "Essa ligação já existe. Use o botão direito na porta para desligá-la.";
        } else {
            edges.push_back(Json::array({nodes[output].id,nodes[connectTo].id}));
            pendingOutput.clear();
            connectionMessage = nullptr;
        }
    }
}

void GraphEditor::nodePanel(Json& graph, const Json& catalog) {
    auto& items = graph.at("nodes");
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo("##adicionar","Adicionar nó",ImGuiComboFlags_HeightLarge)) {
        for (auto it = catalog.begin(); it != catalog.end(); ++it) {
            const auto& kind = text(*it,"kind");
            if (kind != "event" && kind != "action") continue;
            pushKey(it.key());
            if (choice(it.key(),false,kind == "event" ? "Evento" : "Ação")) {
                nodeId = nextNodeId(items);
                items.push_back(Json{{"id",nodeId},{"type",it.key()}});
                ImGui::PopID();
                ImGui::EndCombo();
                return;
            }
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    const Index index = findNode(nodeId);
    if (index == missing) {
        ImGui::TextWrapped("Selecione um nó no quadro para editar seu tipo e suas entradas.");
        return;
    }
    auto& node = items[index];
    pushKey(nodeId);
    const auto& type = text(node,"type");
    ImGui::Separator();
    ImGui::TextWrapped("ID: %s",nodeId.c_str());
    ImGui::TextUnformatted("Tipo de nó");
    ImGui::SetNextItemWidth(-1);
    const std::string* replacement = nullptr;
    if (ImGui::BeginCombo("##tipo",type.empty() ? "Tipo ausente" : type.c_str(),ImGuiComboFlags_HeightLarge)) {
        for (auto it = catalog.begin(); it != catalog.end(); ++it) {
            const auto& kind = text(*it,"kind");
            if (kind != "event" && kind != "action") continue;
            pushKey(it.key());
            if (choice(it.key(),it.key() == type,kind == "event" ? "Evento" : "Ação") && it.key() != type)
                replacement = &it.key();
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    if (replacement) {
        if (text(field(catalog,*replacement),"kind") == "event") node.erase("parameter");
        node["type"] = *replacement;
    }
    const auto& entry = field(catalog,text(node,"type"));
    const auto& target = text(entry,"target");
    if (text(entry,"kind") == "action") {
        const auto& parameters = graph.at("parameters");
        const auto& parameter = text(node,"parameter");
        bool clear = false;
        const std::string* selected = nullptr;
        ImGui::TextWrapped("Entrada: %s",target.c_str());
        ImGui::SetNextItemWidth(-1);
        if (ImGui::BeginCombo("##entrada",parameter.empty() ? "Sem entrada" : parameter.c_str())) {
            if (ImGui::Selectable("Sem entrada",parameter.empty())) clear = true;
            else for (auto it = parameters.begin(); it != parameters.end(); ++it) {
                if (text(*it) != target) continue;
                pushKey(it.key());
                const bool select = choice(it.key(),it.key() == parameter);
                ImGui::PopID();
                if (select) {
                    selected = &it.key();
                    break;
                }
            }
            ImGui::EndCombo();
        }
        if (clear) node.erase("parameter");
        else if (selected && *selected != parameter) node["parameter"] = *selected;
        const auto& current = text(node,"parameter");
        if (current.empty()) issue("Escolha ou declare uma entrada em Parâmetros.");
        else if (!parameters.contains(current) || text(parameters.at(current)) != target)
            issue("Entrada ausente ou de tipo incompatível.");
    } else if (text(entry,"kind") == "event") {
        ImGui::TextWrapped("Origem esperada: %s",target.c_str());
    } else issue("Escolha um tipo válido do catálogo.");
    ImGui::Spacing();
    if (ImGui::Button("Remover nó",{-1,0})) {
        ImGui::OpenPopup("##remover_no");
    }
    if (ImGui::BeginPopup("##remover_no")) {
        ImGui::TextUnformatted("Remover o nó e suas ligações?");
        if (ImGui::Button("Remover")) {
            auto& edges = graph.at("edges");
            const auto end = std::remove_if(edges.begin(),edges.end(),[&](const Json& edge) { return hasPort(edge,nodeId); });
            edges.erase(end,edges.end());
            eraseAt(items,index);
            if (pendingOutput == nodeId) pendingOutput.clear();
            nodeId.clear();
            connectionMessage = nullptr;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    ImGui::PopID();
}

void GraphEditor::parametersPanel(Json& graph, Json& d, const Json& catalog) {
    auto& parameters = graph.at("parameters");
    const std::string* firstType = nullptr;
    for (const auto& entry : catalog) {
        if (text(entry,"kind") == "action" && !text(entry,"target").empty()) {
            firstType = &text(entry,"target");
            break;
        }
    }
    ImGui::BeginDisabled(!firstType);
    if (ImGui::Button("Nova entrada",{-1,0})) {
        draftName.clear();
        ImGui::OpenPopup("##nova_entrada");
    }
    ImGui::EndDisabled();
    if (firstType && namePopup("##nova_entrada","ID da entrada",draftName,parameters)) parameters[draftName] = *firstType;
    if (parameters.empty()) ImGui::TextWrapped("Declare entradas para configurar alvos por entidade.");
    for (auto it = parameters.begin(); it != parameters.end(); ++it) {
        const auto& key = it.key();
        pushKey(key);
        ImGui::Separator();
        ImGui::TextWrapped("%s",key.c_str());
        const auto& type = text(*it);
        if (!actionTarget(catalog,type)) issue("Tipo de entrada fora do catálogo.");
        ImGui::SetNextItemWidth(-1);
        if (ImGui::BeginCombo("##tipo",type.empty() ? "Escolher tipo" : type.c_str())) {
            for (auto entry = catalog.begin(); entry != catalog.end(); ++entry) {
                if (text(*entry,"kind") != "action") continue;
                const auto& target = text(*entry,"target");
                if (target.empty() || std::any_of(catalog.begin(),entry,[&](const Json& prev) {
                    return text(prev,"kind") == "action" && text(prev,"target") == target;
                })) continue;
                pushKey(target);
                const bool select = choice(target,target == type);
                ImGui::PopID();
                if (select) {
                    *it = target;
                    break;
                }
            }
            ImGui::EndCombo();
        }
        if (ImGui::SmallButton("Renomear")) {
            draftName = key;
            ImGui::OpenPopup("##renomear");
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Remover")) ImGui::OpenPopup("##remover");
        const bool rename = namePopup("##renomear","Novo ID da entrada",draftName,parameters,&key);
        bool remove = false;
        if (ImGui::BeginPopup("##remover")) {
            ImGui::TextUnformatted("Remover a entrada e suas referências?");
            if ((remove = ImGui::Button("Remover"))) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
        ImGui::PopID();
        if (remove || rename) {
            const auto* replacement = rename ? &draftName : nullptr;
            updateBindingKeys(d.at("bindings"),graphId,key,replacement);
            for (auto& prefab : d.at("prefabs"))
                updateBindingKeys(prefab.at("bindings"),graphId,key,replacement);
            for (auto& node : graph.at("nodes")) {
                if (text(node,"parameter") != key) continue;
                if (rename) node["parameter"] = draftName;
                else node.erase("parameter");
            }
            if (rename) parameters[draftName] = std::move(*it);
            parameters.erase(it);
            break;
        }
    }
}

void GraphEditor::diagnosticsPanel(Json& graph) {
    bool any = false;
    for (const auto& node : nodes) {
        if (!node.error) continue;
        any = true;
        ImGui::TextWrapped("%.*s",static_cast<int>(node.id.size()),node.id.data());
        issue(node.error);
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
    if (!any) ImGui::TextWrapped("Nenhum problema nas portas ou entradas dos nós. Use Validar para conferir os vínculos da cena.");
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
        graphs[draftName] = Json{{"nodes",Json::array()},{"edges",Json::array()},{"parameters",Json::object()}};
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
        if (!field(*graph,"nodes").is_array() || !field(*graph,"edges").is_array() || !field(*graph,"parameters").is_object()) {
            issue("Estrutura inválida: o blueprint precisa de nós, ligações e parâmetros.");
        } else {
            pushKey(graphId);
            const float spacing = ImGui::GetStyle().ItemSpacing.x;
            const float width = std::max(260.f,ImGui::GetContentRegionAvail().x-panelWidth-spacing);
            const float row = 2*ImGui::GetTextLineHeight()+ImGui::GetFrameHeight()+34;
            const auto& style = ImGui::GetStyle();
            const float inner = width-2*(style.WindowPadding.x+style.ChildBorderSize)-style.ScrollbarSize;
            const float actionX = std::max(inset+cardWidth+42,inner-inset-cardWidth);
            describe(*graph,catalog,actionX,row);
            const auto output = findNode(pendingOutput);
            if (output == missing || nodes[output].kind != "event") {
                pendingOutput.clear();
                connectionMessage = nullptr;
            }
            if (connectionMessage) issue(connectionMessage);
            else if (!pendingOutput.empty()) ImGui::TextWrapped("Saída de %s: selecione entradas. Esc cancela.",pendingOutput.c_str());
            else ImGui::TextWrapped("Clique na saída e depois na entrada. Botão direito na porta: desligar.");
            const auto edgeCount = graph->at("edges").size();
            if (ImGui::BeginChild("##quadro",{width,0},ImGuiChildFlags_Borders,ImGuiWindowFlags_HorizontalScrollbar)) canvas(*graph,actionX);
            ImGui::EndChild();
            if (edgeCount != graph->at("edges").size()) describe(*graph,catalog,actionX,row);
            ImGui::SameLine();
            if (ImGui::BeginChild("##propriedades",{0,0},ImGuiChildFlags_Borders) && ImGui::BeginTabBar("##grafo")) {
                if (ImGui::BeginTabItem("Nó")) {
                    if (ImGui::BeginChild("##dados_no")) nodePanel(*graph,catalog);
                    ImGui::EndChild();
                    ImGui::EndTabItem();
                }
                if (ImGui::BeginTabItem("Parâmetros")) {
                    if (ImGui::BeginChild("##dados_parametros")) parametersPanel(*graph,d,catalog);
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
    if (kind != "switch" && kind != "asset") return;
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
        if (bindings.contains(id)) ImGui::TextWrapped("Trocar o blueprint limpa as referências.");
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
            const bool connection = text(*it) == "asset";
            if (!connection && text(*it) != "light") {
                issue("Tipo não configurável neste inspetor; use uma luz ou um objeto.");
                ImGui::PopID();
                continue;
            }
            const auto accepts = [&](const Json& entity, const std::string& key) {
                return connection ? key != id && connectable(d,entity,key,house) : localLight(entity,key,house);
            };
            const auto& ref = field(field(*binding,"refs"),it.key());
            const auto& targetId = text(ref);
            const auto& target = field(entities,targetId);
            const bool valid = accepts(target,targetId);
            // O nome no seletor é seguido pelo ID completo, quebrado na largura da faixa.
            const auto* label = valid ? entityName(target,targetId).data() : !targetId.empty() ? "Referência inválida" :
                                connection ? "Escolher objeto" : "Escolher luz";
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
                                                             : "Nenhuma luz nesta casa.");
                ImGui::EndCombo();
            }
            if (valid) wrappedTooltip(label);
            if (valid) ImGui::TextWrapped("%s",targetId.c_str());
            else if (!targetId.empty()) {
                issue(connection ? "O objeto não existe, é de outra casa ou não tem um blueprint que receba ligação:"
                                 : "A luz não existe ou não pertence a esta casa:");
                ImGui::TextWrapped("%s",targetId.c_str());
            } else if (!ref.is_null()) issue("Referência malformada.");
            else issue(connection ? "Falta escolher o objeto a ligar." : "Falta escolher uma luz.");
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
    } else ImGui::TextWrapped("Escolha um blueprint da Biblioteca para configurar este objeto.");
    ImGui::PopID();
    ImGui::PopID();
}
} // namespace venn
