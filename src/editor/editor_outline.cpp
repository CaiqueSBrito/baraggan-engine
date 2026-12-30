#include "editor.hpp"
#include "../ui/editor_ui.hpp"
#include "search.hpp"
#include <imgui.h>
#include <algorithm>
#include <cmath>
#include <string_view>

namespace venn {
using namespace ui;
namespace {
constexpr const char* groups[] = {"Instâncias","Objetos","NPCs","Luzes","Sons","Interruptores"};
constexpr std::string_view decalGroup = "Decalques", levelMark = " / ";

bool differs(const nlohmann::json* a, const nlohmann::json* b) { return !a != !b || (a && *a != *b); }

// Entradas diferentes até `depth` níveis abaixo de dois objetos.
int differences(const nlohmann::json& a, const nlohmann::json& b, int depth) {
    if (a == b) return 0;
    if (!depth || !a.is_object() || !b.is_object()) return 1;
    int count = 0;
    static const nlohmann::json none = nlohmann::json::object();
    for (const auto& [key,value] : a.items()) {
        const auto other = b.find(key);
        count += differences(value,other == b.end() ? none : *other,depth-1);
    }
    for (const auto& [key,value] : b.items()) if (!a.contains(key)) count += differences(none,value,depth-1);
    return count;
}
} // namespace

const Editor::Json* Editor::entry(const Json& d, const char* section, const std::string& id) {
    const auto group = d.find(section);
    if (group == d.end() || !group->is_object()) return nullptr;
    const auto it = group->find(id);
    return it == group->end() ? nullptr : &*it;
}

bool Editor::unsaved(const Object& o) const {
    if (o.pose != o.saved) return true;
    for (const char* section : {"instances","npcs","objects","sounds","devices","acoustics","motion","bindings","properties"})
        if (differs(entry(draft,section,o.id),entry(saved,section,o.id))) return true;
    if (!o.isLight) return false;
    if (differs(lightRecord(draft,o.id),lightRecord(saved,o.id))) return true;
    const auto fixed = Json::json_pointer("/finishes")/houses[house]/"lights"/o.id;
    return differs(draft.contains(fixed) ? &draft.at(fixed) : nullptr,saved.contains(fixed) ? &saved.at(fixed) : nullptr);
}

int Editor::countUnsaved() const {
    int count = 0;
    if (!area()) for (const auto& o : std::span(objects).first(bakedCount)) count += o.pose != o.saved;
    if (!studioDirty) return count;
    for (const auto& [section,value] : draft.items()) {
        const auto was = saved.find(section);
        static const Json none = Json::object();
        // Acabamentos guardam casa, assunto e item; as demais seções, só o item.
        count += differences(value,was == saved.end() ? none : *was,section == "finishes" ? 3 : 1);
    }
    for (const auto& [section,value] : saved.items()) if (!draft.contains(section)) ++count;
    return count;
}

const char* Editor::iconOf(const Object& o) {
    return o.isNpc ? ICON_USER : o.isLight ? ICON_LIGHTBULB : o.isSound ? ICON_AUDIO_LINES : o.isSwitch ? ICON_TOGGLE_RIGHT :
        o.isEmpty ? ICON_TARGET : ICON_BOX;
}

bool Editor::listable(const Object& o, std::string_view query) {
    return query.empty() || search::matches(o.path+" "+o.room+" "+o.resource,query);
}

void Editor::listRows() {
    listed = true;
    rows.clear();
    members.clear();
    if (area()) return;
    const std::string wanted = search::fold(filter);
    auto matches = [&](const Object& o) { return listable(o,wanted); };
    auto group = [&](int depth, std::string key, std::string text, bool open) {
        if (!wanted.empty()) open = true;
        else if (const auto fold = folds.find(key); fold != folds.end()) open = fold->second;
        const int first = int(members.size());
        rows.push_back({Row::Kind::Group,depth,-1,first,first,std::move(key),std::move(text),open});
        return rows.size()-1;
    };
    auto piece = [&](int depth, int index, bool shown) {
        members.push_back(index);
        const auto& o = objects[index];
        if (shown) rows.push_back({Row::Kind::Object,depth,index,0,0,o.id,
                                   o.isSwitch ? o.path : o.loose() ? o.resource : o.name(),false});
    };
    rows.push_back({Row::Kind::House,0,-1,0,0,{},"Casa "+houses[house],true});

    // Pavimento e cômodo na ordem em que a casa os traz.
    std::vector<std::pair<std::string_view,std::vector<int>>> rooms;
    for (size_t i = 0; i < bakedCount; ++i) {
        const auto& o = objects[i];
        if (mesh.batches[o.range.batch].removed() && !hidden.contains(o.id)) continue;
        if (!matches(o)) continue;
        auto at = std::ranges::find(rooms,std::string_view(o.room),[](const auto& room) { return room.first; });
        if (at == rooms.end()) at = rooms.insert(rooms.end(),{o.room,{}});
        at->second.push_back(int(i));
    }
    auto level = [](std::string_view room) { return room.substr(0,room.find(levelMark)); };
    std::vector<std::string_view> levels;
    for (const auto& [room,pieces] : rooms)
        if (std::ranges::find(levels,level(room)) == levels.end()) levels.push_back(level(room));
    for (const auto name : levels) {
        const size_t floor = group(1,std::string(name),std::string(name),true);
        for (const auto& [room,pieces] : rooms) {
            if (level(room) != name) continue;
            const bool open = rows[floor].open;
            const auto rest = room.size() > name.size() ? room.substr(name.size()+levelMark.size()) : room;
            const size_t at = rows.size();
            size_t inside = at;
            if (open) inside = group(2,std::string(room),std::string(rest),false);
            const bool shown = open && rows[inside].open;
            for (int index : pieces) piece(3,index,shown);
            if (open) rows[inside].last = int(members.size());
        }
        rows[floor].last = int(members.size());
    }
    for (const char* name : groups) {
        const size_t at = group(1,name,name,false);
        for (size_t i = bakedCount; i < objects.size(); ++i)
            if (objects[i].room == name && matches(objects[i])) piece(2,int(i),rows[at].open);
        rows[at].last = int(members.size());
        if (!wanted.empty() && rows[at].first == rows[at].last) rows.pop_back();
    }
    const int decals = int(Finishes::decalCount(draft,houses[house]));
    if (wanted.empty() || search::matches(decalGroup,wanted)) {
        const size_t at = group(1,std::string(decalGroup),std::string(decalGroup),false);
        rows[at].index = decals; // Decalques não são objetos: a contagem fica aqui.
        if (rows[at].open) for (int i = 0; i < decals; ++i)
            rows.push_back({Row::Kind::Decal,2,i,0,0,"decalque/"+std::to_string(i),"Decalque "+std::to_string(i+1),false});
    }
    rows.front().last = int(members.size());
}

void Editor::outline(View& view) {
    if (workspace.outline.size.x <= 0 || workspace.outline.size.y <= 0) return;
    const auto& io = ImGui::GetIO();
    ImGui::SetNextWindowPos(workspace.outline.at);
    ImGui::SetNextWindowSize(workspace.outline.size);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize,{1,1});
    ImGui::Begin("##lista",nullptr,fixed);
    ImGui::PopStyleVar();
    const auto& style = ImGui::GetStyle();
    const float edge = style.WindowPadding.x, square = ImGui::GetFrameHeight();
    const float available = ImGui::GetContentRegionAvail().x, buttonX = edge+available-square;
    title("Hierarquia");
    if (ImGui::GetItemRectSize().x+style.ItemSpacing.x+square <= available) ImGui::SameLine(buttonX);
    else ImGui::SetCursorPosX(std::max(edge,buttonX));
    std::function<void()> run;
    if (choice(ICON_PLUS "##mais",false,{square,0})) ImGui::OpenPopup("##criar");
    ImGui::SetItemTooltip("Criar na cena");
    if (ImGui::BeginPopup("##criar")) {
        menuEntries("Criar",view,run);
        ImGui::EndPopup();
    }

    // Uma peça escolhida fora da lista aparece nela: limpa o filtro que a esconde e abre os grupos dela.
    const bool revealing = reveal && selected >= 0;
    if (revealing) {
        const auto& o = objects[selected];
        if (!listable(o,search::fold(filter))) filter[0] = 0;
        folds[o.room] = true;
        if (const auto mark = o.room.find(levelMark); mark != o.room.npos) folds[o.room.substr(0,mark)] = true;
        line = o.id;
        listed = false;
    }
    reveal = false;
    if (!area()) {
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::InputTextWithHint("##filtro",ICON_SEARCH "  Buscar na cena",filter,sizeof(filter))) listed = false;
    }
    if (!listed) listRows();

    // As linhas vão de borda a borda do painel; as margens ficam dentro delas.
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,{px(4),0});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,{edge,px(2)});
    ImGui::SetCursorPosX(0);
    const float height = std::round(ImGui::GetTextLineHeight()+px(7)), indent = px(13);
    const float room = ImGui::GetContentRegionAvail().y, mapHeight = px(176);
    const float map = !area() && sheet.is_object() && available >= px(120) && room >= mapHeight+8*height ? mapHeight : 0.f;
    ImGui::BeginChild("##linhas",{workspace.outline.size.x,std::max(1.f,room-map)},ImGuiChildFlags_AlwaysUseWindowPadding);
    ImGui::PopStyleVar();
    if (area()) lots.items(district);
    const float full = ImGui::GetContentRegionAvail().x;
    auto& list = *ImGui::GetWindowDrawList();
    int go = -1;    // Linha escolhida neste quadro.
    int fold = -1;  // Linha a abrir ou fechar.
    int toLine = -1;
    auto at = std::ranges::find(rows,line,&Row::key);
    if (ImGui::IsWindowFocused() && !io.WantCaptureKeyboard && !io.KeyCtrl && !rows.empty()) {
        const int now = at == rows.end() ? 0 : int(at-rows.begin()), last = int(rows.size())-1;
        if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) go = std::min(now+1,last);
        if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) go = std::max(now-1,0);
        const auto& row = rows[now];
        if (row.kind == Row::Kind::Group && ImGui::IsKeyPressed(row.open ? ImGuiKey_LeftArrow : ImGuiKey_RightArrow)) fold = now;
        else if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow))
            for (go = now; go > 0 && rows[go].depth >= row.depth;) --go;
        if (ImGui::IsKeyPressed(ImGuiKey_Enter,false)) {
            if (row.kind == Row::Kind::Group) fold = now;
            else if (row.kind == Row::Kind::Object && selected == row.index) focus(view);
        }
        toLine = go;
    }
    bool extend = false, enter = false;
    if (revealing && at != rows.end()) toLine = int(at-rows.begin());
    if (toLine >= 0) { // Só rola quando a linha está fora da vista.
        const float y = float(toLine)*height, top = ImGui::GetScrollY(), space = ImGui::GetWindowHeight();
        if (y < top || y+height > top+space) ImGui::SetScrollY(std::max(0.f,y-space*.4f));
    }

    auto toggle = [&](std::set<std::string,std::less<>>& set, const Row& row, bool on) {
        if (row.kind == Row::Kind::Object) on ? void(set.erase(row.key)) : void(set.insert(row.key));
        else for (int k = row.first; k < row.last; ++k) {
            const auto& id = objects[members[k]].id;
            on ? void(set.erase(id)) : void(set.insert(id));
        }
        if (&set == &hidden) applyHidden();
    };
    auto all = [&](const std::set<std::string,std::less<>>& set, const Row& row) {
        if (set.empty()) return false;
        if (row.kind == Row::Kind::Object) return set.contains(row.key);
        return row.first < row.last && std::ranges::all_of(std::span(members).subspan(row.first,row.last-row.first),
                                                           [&](int k) { return set.contains(objects[k].id); });
    };
    const bool nothing = selected < 0 && rule.empty() && decal < 0 && element.empty() && surface.layer < 0 && occurrences.selection().empty();
    const Row* change = nullptr;
    std::set<std::string,std::less<>>* changing = nullptr;
    bool changeFrom = false;
    ImGuiListClipper clipper;
    clipper.Begin(int(rows.size()),height);
    while (clipper.Step()) for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
        const auto& row = rows[i];
        const Object* o = row.kind == Row::Kind::Object ? &objects[row.index] : nullptr;
        const bool chosen = o ? (o->isSwitch || o->loose() ? row.index == selected :
                                 std::ranges::find(selection,o->id) != selection.end()) :
            row.kind == Row::Kind::Decal ? row.index == decal : row.kind == Row::Kind::House && nothing;
        ImGui::PushID(i);
        const ImVec2 low = ImGui::GetCursorScreenPos();
        ImGui::SetNextItemAllowOverlap();
        if (ImGui::InvisibleButton("##linha",{full,height})) {
            if (row.kind == Row::Kind::Group) fold = i;
            else {
                go = i;
                extend = io.KeyCtrl && o;
                enter = o && ImGui::IsMouseDoubleClicked(0);
            }
            line = row.key;
        }
        // O botão de ocultar, por cima da linha, também conta como estar sobre ela.
        const bool over = ImGui::IsWindowHovered() && io.MousePos.y >= low.y && io.MousePos.y < low.y+height;
        if (chosen || over) bleed(low.y,low.y+height,chosen ? skin::selection : skin::rgb(0x2a3136),chosen);
        const float x = low.x+indent*float(std::max(0,row.depth-1)), y = low.y+std::floor((height-ImGui::GetFontSize())*.5f), middle = low.y+height*.5f;
        const bool dim = all(hidden,row), held = all(locked,row);
        const ImU32 ink = ImGui::GetColorU32(dim ? skin::dim : chosen ? skin::chosen : skin::text), faint = ImGui::GetColorU32(skin::dim);
        const int count = row.kind == Row::Kind::Group ? row.key == decalGroup ? row.index : row.last-row.first : 0;
        if (count) list.AddText({x-px(5),y},faint,row.open ? ICON_CHEVRON_DOWN : ICON_CHEVRON_RIGHT);

        // Da direita para a esquerda: ocultar e travar, contagem, problema, alteração e blueprint.
        float right = low.x+full;
        const float cell = px(19);
        const bool switches = (o || row.last > row.first) && row.kind != Row::Kind::Decal;
        for (const bool lock : {true,false}) {
            const bool on = lock ? held : dim;
            if (!switches || (!over && !on)) continue;
            right -= cell;
            ImGui::SetCursorScreenPos({right,low.y});
            if (ImGui::InvisibleButton(lock ? "##travar" : "##ocultar",{cell,height})) {
                change = &row;
                changing = lock ? &locked : &hidden;
                changeFrom = on;
            }
            ImGui::SetItemTooltip("%s",lock ? on ? "Destravar" : "Travar: a cena não seleciona nem arrasta" :
                                               on ? "Mostrar" : "Ocultar só no editor");
            list.AddText({right+px(2),y},ImGui::GetColorU32(ImGui::IsItemHovered() ? skin::chosen : on ? accent : skin::dim),
                         lock ? on ? ICON_LOCK : ICON_LOCK_OPEN : on ? ICON_EYE_OFF : ICON_EYE);
        }
        auto mark = [&](const char* text, ImU32 color) {
            right -= ImGui::CalcTextSize(text).x+px(5);
            list.AddText({right,y},color,text);
        };
        if (row.kind == Row::Kind::Group) if (count) mark(std::to_string(count).c_str(),faint);
        if (o) {
            if (problems.about(o->id)) mark(ICON_TRIANGLE_ALERT,ImGui::GetColorU32(warning));
            if (unsaved(*o)) {
                right -= px(11);
                list.AddCircleFilled({right+px(4),middle},px(3.2f),ImGui::GetColorU32(skin::notice));
            }
            if (entry(draft,"bindings",o->id)) mark(ICON_WORKFLOW,faint);
        }
        const float limit = right-px(4);
        list.PushClipRect({x,low.y},{std::max(x,limit),low.y+height},true);
        const char* icon = o ? iconOf(*o) : row.kind == Row::Kind::House ? ICON_HOUSE : row.kind == Row::Kind::Decal ? ICON_DROPLET :
            row.key == "NPCs" ? ICON_USERS : row.key == "Luzes" ? ICON_LIGHTBULB : row.key == "Sons" ? ICON_AUDIO_LINES :
            row.key == "Interruptores" ? ICON_TOGGLE_RIGHT : row.key == decalGroup ? ICON_DROPLET : row.key == "Objetos" ? ICON_TARGET :
            row.key == "Instâncias" ? ICON_BOXES : row.depth == 1 ? ICON_LAYERS : ICON_DOOR_OPEN;
        const float from = row.kind == Row::Kind::House ? x : x+px(13);
        list.AddText({from,y},ImGui::GetColorU32(chosen ? accent : skin::dim),icon);
        const float textX = from+px(20);
        const char* name = row.label.c_str();
        if (limit > textX) {
            ImGui::PushStyleColor(ImGuiCol_Text,ink);
            ImGui::RenderTextEllipsis(&list,{textX,y},{limit,low.y+height},limit,limit,name,name+row.label.size(),nullptr);
            ImGui::PopStyleColor();
        }
        list.PopClipRect();
        if (row.key == line && ImGui::IsWindowFocused())
            list.AddRect({low.x-px(4),low.y},{low.x+full+px(4),low.y+height},ImGui::GetColorU32(skin::jade),0,0,px(1));
        if (over && !ImGui::IsAnyItemActive() && ImGui::IsMouseHoveringRect(low,{right,low.y+height}) &&
            (o || ImGui::CalcTextSize(name).x > limit-textX)) {
            if (ImGui::BeginTooltip()) {
                ImGui::PushTextWrapPos(px(360));
                ImGui::TextUnformatted(name);
                if (o) ImGui::TextDisabled("%s\n%s",o->id.c_str(),o->resource.c_str());
                ImGui::PopTextWrapPos();
                ImGui::EndTooltip();
            }
        }
        ImGui::SetCursorScreenPos({low.x,low.y+height});
        ImGui::PopID();
    }
    clipper.End();
    if (change) toggle(*changing,*change,changeFrom);
    if (fold >= 0 && (rows[fold].last > rows[fold].first || rows[fold].index > 0)) {
        folds[rows[fold].key] = !rows[fold].open;
        line = rows[fold].key;
        listed = false;
    }
    if (go >= 0) {
        const auto& row = rows[go];
        line = row.key;
        if (row.kind == Row::Kind::Object) {
            // Duplo clique abre o que a peça faz; sem blueprint, enquadra.
            select(row.index,extend);
            if (enter && !extend) entry(draft,"bindings",row.key) ? openBlueprint(row.key) : focus(view);
        } else if (row.kind != Row::Kind::Group) {
            const int index = row.kind == Row::Kind::Decal ? row.index : -1;
            select(-1);
            decal = index;
        }
        reveal = false;
    }
    // O que não é peça: cada linha leva ao lugar em que se edita.
    group("Projeto");
    const auto projectRow = [](const char* name, const char* icon, const char* note = "") {
        const bool fits = !*note || px(27)+ImGui::CalcTextSize(name).x+
            type.mono->CalcTextSizeA(type.mono->FontSize,FLT_MAX,0,note).x <= ImGui::GetContentRegionAvail().x;
        const bool pressed = row(name,false,{.icon = icon,.note = fits ? note : ""});
        if (!fits && ImGui::BeginItemTooltip()) {
            ImGui::PushTextWrapPos(px(360));
            ImGui::Text("%s\n%s",name,note);
            ImGui::PopTextWrapPos();
            ImGui::EndTooltip();
        }
        return pressed;
    };
    const auto lead = [&](const char* name, const char* icon, const char* place) {
        if (!projectRow(name,icon)) return;
        select(-1);
        workspace.inspectorOpen = true;
        landing = place;
    };
    const std::string opened = occurrences.opened();
    if (projectRow("Ocorrência",ICON_FLAG,opened.c_str())) run = [this] { Editor::go(Space::Occurrences); };
    if (!area()) {
        lead("Ambiente",ICON_CLOUD_MOON,"Ambiente");
        lead("Personagens",ICON_USERS,"Personagens jogáveis");
        lead("Regras da cena",ICON_WORKFLOW,"Regras da cena");
        lead("Itens e ações",ICON_GAMEPAD_2,"Itens do jogo");
    }
    ImGui::PopStyleVar();
    ImGui::EndChild();
    if (map > 0) roomMap(view);
    ImGui::End();
    if (run) run();
}
} // namespace venn
