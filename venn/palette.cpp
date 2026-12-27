#include "editor.hpp"
#include "editor_ui.hpp"
#include "search.hpp"
#include <imgui_internal.h> // Encerrar o campo em edição antes de abrir a busca.
#include <algorithm>
#include <cmath>
#include <functional>
#include <string_view>
#include <utility>

namespace venn {
using namespace ui;

namespace search {
namespace {
// Letras de U+00C0 a U+00FF sem o acento; '\0' mantém o caractere.
constexpr std::string_view plain{"aaaaaa\0ceeeeiiii\0nooooo\0ouuuuy\0\0aaaaaa\0ceeeeiiii\0nooooo\0ouuuuy\0y",64};

bool letter(char c) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || static_cast<unsigned char>(c) >= 0x80;
}

template<class Visit>
bool each(std::string_view query, Visit&& visit) {
    for (size_t at = 0; (at = query.find_first_not_of(' ',at)) != query.npos;) {
        const auto end = std::min(query.find(' ',at),query.size());
        if (!visit(query.substr(at,end-at))) return false;
        at = end;
    }
    return true;
}

// 3: começo do texto; 2: começo de uma palavra; 1: qualquer parte; 0: ausente.
int place(std::string_view text, std::string_view word) {
    int best = 0;
    for (size_t at = 0; best < 2 && (at = text.find(word,at)) != text.npos; ++at)
        best = at == 0 ? 3 : letter(text[at-1]) ? 1 : 2;
    return best;
}
} // namespace

std::string fold(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        const auto c = static_cast<unsigned char>(text[i]);
        const auto next = i+1 < text.size() ? static_cast<unsigned char>(text[i+1]) : 0;
        if (c < 0x80) out += c >= 'A' && c <= 'Z' ? static_cast<char>(c+32) : text[i];
        else if (c == 0xC3 && next >= 0x80 && next < 0xC0 && plain[next-0x80]) {
            out += plain[next-0x80];
            ++i;
        } else if ((c == 0xCC && next >= 0x80 && next < 0xC0) || (c == 0xCD && next >= 0x80 && next < 0xB0)) ++i; // Acento solto.
        else out += text[i];
    }
    return out;
}

bool matches(std::string_view text, std::string_view query) {
    const auto plainText = fold(text);
    return each(query,[&](std::string_view word) { return plainText.find(word) != plainText.npos; });
}

void Box::open(std::vector<Entry> items) {
    entries = std::move(items);
    keys.clear();
    keys.reserve(entries.size());
    for (const auto& e : entries)
        keys.push_back({fold(e.label),fold(e.label+' '+e.detail+' '+e.note+' '+e.extra+' '+e.topic+' '+e.about)});
    grouped = std::ranges::any_of(entries,[](const Entry& e) { return !e.group.empty(); });
    explained = std::ranges::any_of(entries,[](const Entry& e) { return !e.about.empty(); });
    query[0] = 0;
    filter();
}

void Box::filter() {
    words = fold(query);
    found.clear();
    cursor = 0;
    reveal = true;
    const bool empty = words.find_first_not_of(' ') == words.npos;
    std::vector<std::pair<int,int>> ranked; // Nota e índice.
    for (size_t i = 0; i < entries.size(); ++i) {
        if (empty) {
            if (entries[i].listed) found.push_back(int(i));
            continue;
        }
        // Vale a palavra mais mal colocada; basta uma abrir o nome para ele contar como começo.
        int least = 3;
        bool first = false, named = true;
        if (!each(words,[&](std::string_view word) {
                const int name = place(keys[i].name,word), rank = std::max(name,std::min(2,place(keys[i].all,word)));
                first |= name == 3;
                named &= name > 0;
                least = std::min(least,rank == 3 ? 2 : rank);
                return rank > 0;
            })) continue;
        ranked.push_back({(least == 2 && first ? 3 : least)*2+named,int(i)});
    }
    std::ranges::stable_sort(ranked,std::ranges::greater{},&std::pair<int,int>::first);
    for (const auto& [rank,index] : ranked) found.push_back(index);
    if (grouped && !ranked.empty()) { // Os grupos ficam no lugar; o cursor vai ao melhor resultado.
        std::ranges::sort(found);
        cursor = int(std::ranges::find(found,ranked.front().second)-found.begin());
    }
    rows.clear();
    const Entry* last = nullptr;
    for (size_t i = 0; i < found.size(); ++i) {
        const auto& e = entries[found[i]];
        const bool group = !last || last->group != e.group;
        if (group && !e.group.empty()) rows.push_back({int(i),&e.group,false});
        if ((group || last->topic != e.topic) && !e.topic.empty()) rows.push_back({int(i),&e.topic,true});
        rows.push_back({int(i),nullptr,false});
        last = &e;
    }
}

const Entry* Box::draw(const char* hint) {
    if (ImGui::IsWindowAppearing() || std::exchange(focus,false)) ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(-FLT_MIN);
    const bool enter = ImGui::InputTextWithHint("##busca",hint,query,sizeof(query),ImGuiInputTextFlags_EnterReturnsTrue);
    if (ImGui::IsItemEdited()) filter();
    if (ImGui::IsKeyPressed(ImGuiKey_Escape,false)) {
        ImGui::CloseCurrentPopup();
        return nullptr;
    }
    constexpr int page = 10, panelRows = 16;
    const int count = int(found.size()), last = std::max(0,count-1);
    const auto pressed = [](ImGuiKey key) { return int(ImGui::IsKeyPressed(key)); };
    if (const int step = pressed(ImGuiKey_DownArrow)-pressed(ImGuiKey_UpArrow); step && count) {
        cursor = (cursor+step+count)%count;
        reveal = true;
    }
    if (const int step = pressed(ImGuiKey_PageDown)-pressed(ImGuiKey_PageUp); step) {
        cursor = std::clamp(cursor+step*page,0,last);
        reveal = true;
    }
    int chosen = enter && count ? cursor : -1;
    if (!count) ImGui::TextDisabled("%s",entries.empty() ? "Nada para escolher aqui." : "Nada encontrado.");
    else {
        const float row = std::round(ImGui::GetTextLineHeight()+px(8)), inset = px(6), indent = grouped ? px(20) : 0;
        const auto spacing = ImGui::GetStyle().ItemSpacing;
        // Com o painel, a altura não muda com a busca: o texto dele precisa caber.
        const float height = row*float(explained ? panelRows : std::min(int(rows.size()),page+2));
        const float width = explained ? std::round(ImGui::GetContentRegionAvail().x*.44f) : 0;
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,{spacing.x,0});
        if (ImGui::BeginChild("##lista",{width,height})) {
            if (reveal) {
                const auto at = std::ranges::find_if(rows,[&](const Row& r) { return r.found == cursor; }); // Leva os títulos junto.
                const auto own = std::find_if(at,rows.end(),[](const Row& r) { return !r.title; });
                const float top = row*float(at-rows.begin()), bottom = row*float(own-rows.begin()+1);
                const float low = ImGui::GetScrollY(), high = low+ImGui::GetWindowHeight();
                if (top < low || bottom > high) ImGui::SetScrollY(top < low ? top : bottom-high+low);
                reveal = false;
            }
            ImGuiListClipper clipper;
            clipper.Begin(int(rows.size()),row);
            while (clipper.Step()) for (int line = clipper.DisplayStart; line < clipper.DisplayEnd; ++line) {
                const int i = rows[line].found;
                if (const auto* title = rows[line].title) {
                    const ImVec2 at = ImGui::GetCursorScreenPos();
                    const float y = at.y+(row-ImGui::GetTextLineHeight())*.5f;
                    ImGui::GetWindowDrawList()->AddText({at.x+inset+(rows[line].minor ? indent*.5f : 0),y},
                        ImGui::GetColorU32(rows[line].minor ? ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled) : amber),title->c_str());
                    ImGui::Dummy({0,row});
                    continue;
                }
                const auto& e = entries[found[i]];
                const auto& detail = e.why.empty() ? e.detail : e.why;
                ImGui::PushID(i);
                if (ImGui::Selectable("##item",i == cursor,ImGuiSelectableFlags_NoAutoClosePopups,{0,row})) chosen = i;
                if (ImGui::IsItemHovered() && (ImGui::GetIO().MouseDelta.x != 0 || ImGui::GetIO().MouseDelta.y != 0)) cursor = i;
                const ImVec2 low = ImGui::GetItemRectMin(), high = ImGui::GetItemRectMax();
                const float y = low.y+(row-ImGui::GetTextLineHeight())*.5f;
                const float side = high.x-inset-ImGui::CalcTextSize(e.note.c_str()).x;
                const float limit = e.note.empty() ? high.x-inset : side-px(10);
                const auto dim = ImGui::GetColorU32(ImGuiCol_TextDisabled);
                auto* list = ImGui::GetWindowDrawList();
                const auto text = [&](float x, float right, ImU32 color, const std::string& value) {
                    const ImVec4 clip{x,low.y,right,high.y};
                    list->AddText(nullptr,0,{x,y},color,value.c_str(),value.c_str()+value.size(),0,&clip);
                    return x+ImGui::CalcTextSize(value.c_str(),value.c_str()+value.size()).x;
                };
                const float end = text(low.x+inset+indent,limit,e.why.empty() ? ImGui::GetColorU32(ImGuiCol_Text) : dim,e.label);
                const float full = detail.empty() ? end : text(end+px(12),limit,e.why.empty() ? dim : ImGui::GetColorU32(warning),detail);
                if (!e.note.empty()) text(side,high.x-inset,dim,e.note);
                if (full > limit && ImGui::BeginItemTooltip()) {
                    ImGui::PushTextWrapPos(px(420));
                    ImGui::TextUnformatted(e.label.c_str());
                    if (!detail.empty()) ImGui::TextUnformatted(detail.c_str());
                    ImGui::PopTextWrapPos();
                    ImGui::EndTooltip();
                }
                ImGui::PopID();
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        if (explained) {
            ImGui::SameLine(0,px(12));
            const auto& e = entries[found[cursor]];
            ImGui::PushID(found[cursor]); // Cada texto começa do alto.
            if (ImGui::BeginChild("##sobre",{0,height})) {
                ImGui::PushTextWrapPos();
                ImGui::TextColored(amber,"%s",e.label.c_str());
                ImGui::Spacing();
                ImGui::TextUnformatted(e.about.c_str());
                ImGui::PopTextWrapPos();
            }
            ImGui::EndChild();
            ImGui::PopID();
        }
    }
    focus = enter || chosen >= 0; // Enter e clique tiram o foco do campo.
    if (chosen < 0) return nullptr;
    const auto& e = entries[found[chosen]];
    if (!e.why.empty()) { // Continua aberta, com o motivo à vista.
        cursor = chosen;
        return nullptr;
    }
    ImGui::CloseCurrentPopup();
    return &e;
}
} // namespace search

void Editor::openPalette() {
    // O campo em edição entrega o texto no próximo quadro; a caixa abre depois dele.
    ImGui::ClearActiveID();
    finding = 2;
}

void Editor::palette(View& view) {
    constexpr const char* popup = "##busca_geral";
    const auto& io = ImGui::GetIO();
    if (io.KeyCtrl && !io.KeyShift && !io.KeyAlt && ImGui::IsKeyPressed(ImGuiKey_K,false) && !finding &&
        !ImGui::IsPopupOpen(popup) && !ImGui::GetTopMostPopupModal() && !ImGui::IsAnyMouseDown()) openPalette();
    // O tipo da entrada é a primeira letra do ID; o resto é o ID dela.
    enum Kind : char { Run = 'c', Place = 'o', Model = 'm', Prefab = 'p', Graph = 'b', Occurrence = 'v', Species = 'e' };
    const auto key = [](Kind kind, std::string_view id) { return std::string(1,kind).append(id); };
    const auto command = [](const Action& a) { return std::string(a.menu)+'\n'+a.text; };
    if (finding && --finding == 0) {
        recordStudio();
        std::vector<search::Entry> entries;
        for (const auto& a : actions(view)) {
            if (a.shortcut && std::string_view(a.shortcut) == "Ctrl+K") continue;
            entries.push_back({.id=key(Run,command(a)),.label=a.text,.detail=a.menu,.note=a.shortcut ? a.shortcut : "",
                               .why=a.enabled ? "" : a.why && *a.why ? a.why : "Indisponível agora."});
        }
        const auto add = [&](Kind kind, const std::string& id, std::string label, std::string detail, const char* note,
                             std::string extra) {
            entries.push_back({.id=key(kind,id),.label=std::move(label),.detail=std::move(detail),.note=note,
                               .extra=std::move(extra),.listed=false});
        };
        for (size_t i = 0; i < objects.size(); ++i) {
            const auto& o = objects[i];
            if (i < bakedCount && mesh.batches[o.range.batch].removed()) continue;
            add(Place,o.id,o.isSwitch ? o.path : o.loose() ? o.resource : o.name(),o.room,
                o.isSwitch ? "Interruptor" : o.isNpc ? "NPC" : o.isLight ? "Luz" : o.isSound ? "Som" : "Objeto",
                o.id+' '+o.resource);
        }
        for (const auto& [id,model] : catalog.items())
            add(Model,id,model.value("name",id),model.value("category",std::string{}),"Modelo",id);
        if (!area()) for (const auto& [id,prefab] : draft.at("prefabs").items()) add(Prefab,id,id,{},"Prefab",{});
        if (!area()) for (const auto& [id,graph] : draft.at("graphs").items()) add(Graph,id,id,{},"Blueprint",{});
        for (const auto& c : occurrences.choices()) add(Occurrence,c.id,c.label,c.detail,"Ocorrência",c.id);
        if (const auto& shelf = creatures.listing(); shelf.is_object()) for (const auto& row : shelf.at("itens")) {
            const std::string id = row.at("id"), name = row.at("nome");
            add(Species,id,name.empty() ? id : name,row.at("estado"),"Criatura",id);
        }
        finder.open(std::move(entries));
        ImGui::OpenPopup(popup);
    }
    const auto& center = workspace.center;
    ImGui::SetNextWindowPos({center.middle().x,center.at.y+px(24)},ImGuiCond_Always,{.5f,0});
    ImGui::SetNextWindowSize({std::min(px(640),io.DisplaySize.x-px(32)),0});
    if (!ImGui::BeginPopup(popup)) return;
    const auto* hit = finder.draw("Buscar objeto, modelo, blueprint, ocorrência, criatura ou comando");
    ImGui::EndPopup();
    if (!hit) return;
    const std::string id = hit->id.substr(1);
    switch (hit->id.front()) {
    case Run:
        // A situação pode ter mudado com a caixa aberta: vale a tabela de agora.
        for (const auto& a : actions(view)) if (a.enabled && command(a) == id) {
            a.run();
            break;
        }
        break;
    case Place: goTo(id,view); break;
    case Model: showLibrary(id,false); break;
    case Prefab: showLibrary(id,true); break;
    case Graph: showGraph(id); break;
    case Occurrence: perform(occurrences.choose(id)); break;
    case Species: editSpecies(id); break;
    }
}
} // namespace venn
