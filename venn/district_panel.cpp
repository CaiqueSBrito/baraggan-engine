#include "district_panel.hpp"
#include "canvas.hpp"
#include "editor_ui.hpp"
#include <limits>

namespace venn {
namespace {
using namespace mapview;
constexpr ImGuiWindowFlags scrolling = ui::fixed & ~ImGuiWindowFlags_NoScrollbar;
constexpr double farthest = 1.5, closest = 160.; // Pixels por metro.
constexpr double smallest = .5;                  // Menor lado de um cenário desenhado, em metros.
constexpr double curb = 3.;                      // Distância em que uma casa nova encosta na calçada, em metros.

Point low(const Json& rect) { return {rect.at(0).get<double>(),rect.at(1).get<double>()}; }
Point high(const Json& rect) { return {rect.at(2).get<double>(),rect.at(3).get<double>()}; }
bool drawable(Point a, Point b) { return b.x-a.x >= smallest && b.y-a.y >= smallest; }
Json volume(Point a, Point b, double height) { return Json::array({b.x-a.x,height,b.y-a.y}); }

template<class Body> void region(const Area& area, const char* name, ImGuiWindowFlags flags, ImVec2 padding, Body&& body) {
    if (area.size.x <= 0.f || area.size.y <= 0.f) return;
    ImGui::SetNextWindowPos(area.at);
    ImGui::SetNextWindowSize(area.size);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,padding);
    ImGui::Begin(name,nullptr,flags);
    ImGui::PopStyleVar();
    body();
    ImGui::End();
}
} // namespace

bool DistrictPanel::cancelInteraction() {
    if (gesture != Gesture::None) { gesture = Gesture::None; return true; }
    if (tool == Tool::Select) return false;
    tool = Tool::Select;
    return true;
}

void DistrictPanel::describe(const Json& district) {
    lots.clear();
    for (const auto& row : district.at("lots"))
        lots.push_back({&row,text(row.at("id")),low(row.at("rect")),high(row.at("rect")),low(row.at("position")),
                        row.at("playable").get<bool>()});
    // O lote que acabou de surgir fica selecionado para receber as medidas.
    if (!known.empty()) for (const auto& lot : lots)
        if (std::ranges::find(known,lot.id) == known.end()) selection = lot.id;
    known.clear();
    for (const auto& lot : lots) known.emplace_back(lot.id);
}

const DistrictPanel::Lot* DistrictPanel::find(std::string_view id) const {
    for (const auto& lot : lots) if (lot.id == id) return &lot;
    return nullptr;
}

const DistrictPanel::Lot* DistrictPanel::pick(Point p) const {
    const Lot* best = nullptr;
    double area = std::numeric_limits<double>::infinity();
    for (const auto& lot : lots) {
        const double size = (lot.b.x-lot.a.x)*(lot.b.y-lot.a.y);
        if (contains(p,lot.a,lot.b) && size < area) { best = &lot; area = size; }
    }
    return best;
}

DistrictPanel::Point DistrictPanel::snap(Point p) const { return snapping ? snapped(p) : p; }

void DistrictPanel::list(std::string_view open) {
    ImGui::TextColored(amber,"BAIRRO");
    for (const auto& lot : lots) {
        ImGui::PushID(lot.id.data(),lot.id.data()+lot.id.size());
        const char* kind = !lot.playable ? "cenário" : lot.id == open ? "casa aberta" : "casa";
        if (ImGui::Selectable(std::string(lot.id).c_str(),lot.id == selection)) selection = lot.id;
        ImGui::SameLine(ImGui::GetContentRegionAvail().x+ImGui::GetStyle().WindowPadding.x-ImGui::CalcTextSize(kind).x);
        ImGui::TextDisabled("%s",kind);
        ImGui::PopID();
    }
}

void DistrictPanel::toolbar(bool editable) {
    constexpr const char *select = "Selecionar", *home = "Nova casa", *create = "Criar cenário", *grid = "Encaixe 0,25 m",
                         *frame = "Enquadrar", *more = "Mais";
    const auto& style = ImGui::GetStyle();
    const auto width = [](const char* name) { return ImGui::CalcTextSize(name).x; };
    const float mark = ImGui::GetFrameHeight()+style.ItemInnerSpacing.x;
    const bool whole = 4*mark+width(select)+width(home)+width(create)+width(grid)+width(frame)+2*style.FramePadding.x+
                       4*style.ItemSpacing.x <= ImGui::GetContentRegionAvail().x;
    const auto choice = [&](const char* name, Tool next) {
        if (ImGui::RadioButton(name,tool == next)) { tool = next; gesture = Gesture::None; }
        ImGui::SameLine();
    };
    ImGui::BeginDisabled(!editable);
    choice(select,Tool::Select);
    choice(home,Tool::House);
    choice(create,Tool::Create);
    ImGui::EndDisabled();
    if (whole) {
        ImGui::Checkbox(grid,&snapping);
        ImGui::SameLine();
        if (ImGui::Button(frame)) fit = true;
        return;
    }
    if (ui::menuArrow(more)) ImGui::OpenPopup("##mais");
    if (ImGui::BeginPopup("##mais")) {
        ImGui::MenuItem(grid,nullptr,&snapping);
        if (ImGui::MenuItem(frame)) fit = true;
        ImGui::EndPopup();
    }
}

void DistrictPanel::canvas(const Canvas& map, const Json& district, bool editable, Json& action) {
    if (fit) {
        Point a{std::numeric_limits<double>::infinity()}, b{-std::numeric_limits<double>::infinity()};
        for (const auto& lot : lots) { a = minPoint(a,lot.a); b = maxPoint(b,lot.b); }
        map.frame(a,b,farthest,closest);
        fit = false;
    }
    const auto& io = ImGui::GetIO();
    const bool hovered = ImGui::IsItemHovered();
    const bool left = ImGui::IsMouseDown(ImGuiMouseButton_Left);
    const bool cancelled = (hovered || gesture != Gesture::None) && ImGui::IsMouseClicked(ImGuiMouseButton_Right);
    if (cancelled || (gesture != Gesture::None && !ImGui::IsMousePosValid())) cancelInteraction();
    if (!cancelled && gesture == Gesture::None && hovered && !left && ImGui::IsMouseClicked(ImGuiMouseButton_Middle)) {
        panStart = map.world(io.MousePos);
        gesture = Gesture::Pan;
    }
    if (gesture == Gesture::Pan) {
        if (ImGui::IsMouseDown(ImGuiMouseButton_Middle)) center += panStart-map.world(io.MousePos);
        else gesture = Gesture::None;
    } else if (hovered && !left && gesture == Gesture::None && io.MouseWheel != 0.f) map.zoom(io,farthest,closest);

    const Point p = map.world(io.MousePos);
    const Lot* chosen = find(selection);
    // Terreno de uma casa nova, com o meio sob o cursor.
    const Point front = low(district.at("terrain")), back = high(district.at("terrain"));
    Point site = snap(p-(front+back)*.5);
    if (const double gap = high(district.at("sidewalk")).y-front.y-site.y; snapping && std::abs(gap) <= curb) site.y += gap;
    const bool probing = hovered && !cancelled && gesture == Gesture::None;
    const Lot* under = probing && tool == Tool::Select ? pick(p) : nullptr;
    // Cantos do cenário selecionado: o canto oposto fica parado.
    const auto corner = [&](const Lot& lot, int i) { return Point{i&1 ? lot.b.x : lot.a.x,i&2 ? lot.b.y : lot.a.y}; };
    const bool sizable = editable && tool == Tool::Select && chosen && !chosen->playable;
    int grip = -1;
    if (sizable && probing) for (int i = 0; i < 4; ++i)
        if (distance(p,corner(*chosen,i))*scale <= 9.) grip = i;
    if (probing && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        if (tool == Tool::Create) {
            anchor = snap(p);
            gesture = Gesture::Draw;
        } else if (tool == Tool::House) {
            action = {{"op","house"},{"position",coordinates(site)}};
            tool = Tool::Select;
        } else if (tool == Tool::Duplicate && chosen) {
            action = {{"op","duplicate"},{"id",chosen->id},{"position",coordinates(snap(p-(chosen->a+chosen->b)*.5+chosen->position))}};
            tool = Tool::Select;
        } else if (grip >= 0) {
            anchor = corner(*chosen,3-grip);
            gesture = Gesture::Resize;
        } else {
            selection = under ? under->id : std::string_view{};
            chosen = under;
            if (chosen && editable) { anchor = p; gesture = Gesture::Move; }
        }
    }

    // Contorno do lote novo, copiado, movido ou redimensionado.
    Point a{}, b{};
    bool ghost = false;
    if (gesture == Gesture::Draw || gesture == Gesture::Resize) {
        const Point tip = snap(p);
        a = minPoint(anchor,tip);
        b = maxPoint(anchor,tip);
        ghost = true;
    } else if (tool == Tool::House) {
        a = front+site;
        b = back+site;
        ghost = hovered;
    } else if (chosen && (gesture == Gesture::Move || (tool == Tool::Duplicate && hovered))) {
        const Point from = gesture == Gesture::Move ? anchor : (chosen->a+chosen->b)*.5;
        const Point delta = snap(chosen->position+p-from)-chosen->position;
        a = chosen->a+delta;
        b = chosen->b+delta;
        ghost = gesture != Gesture::Move || ImGui::IsMouseDragging(ImGuiMouseButton_Left);
    }
    if (!left && gesture != Gesture::None && gesture != Gesture::Pan) {
        const auto done = gesture;
        gesture = Gesture::None;
        if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
            if (done == Gesture::Move) {
                const auto drag = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left);
                if (chosen && (drag.x != 0.f || drag.y != 0.f) && a != chosen->a)
                    action = {{"op","place"},{"id",chosen->id},{"position",coordinates(chosen->position+a-chosen->a)}};
            } else if (drawable(a,b)) {
                if (done == Gesture::Draw) {
                    action = {{"op","create"},{"position",coordinates((a+b)*.5)},{"size",volume(a,b,newHeight)}};
                    tool = Tool::Select;
                } else if (chosen && (a != chosen->a || b != chosen->b))
                    action = {{"op","place"},{"id",chosen->id},{"position",coordinates((a+b)*.5)},
                              {"size",volume(a,b,chosen->row->at("size").at(1).get<double>())}};
            }
        }
        ghost = false;
    }

    auto& list = map.list;
    list.PushClipRect(map.lo,map.hi,true);
    const double spacing = map.backdrop();
    map.fill(low(district.at("road")),high(district.at("road")),IM_COL32(54,57,60,255));
    map.fill(low(district.at("sidewalk")),high(district.at("sidewalk")),IM_COL32(92,95,92,255));
    for (const auto& lot : lots) {
        const bool on = &lot == chosen;
        const ImU32 color = on ? selected : &lot == under ? ink : outline;
        map.fill(lot.a,lot.b,on ? IM_COL32(102,80,53,130) : lot.playable ? IM_COL32(42,59,59,191) : IM_COL32(58,54,50,220));
        if (lot.playable) for (const auto& room : lot.row->at("rooms")) map.rect(low(room),high(room),axes);
        map.rect(lot.a,lot.b,color,on ? 2.f : 1.f);
        const auto middle = map.pixel((lot.a+lot.b)*.5);
        char name[96];
        std::snprintf(name,sizeof(name),"%.*s",int(lot.id.size()),lot.id.data());
        label(list,middle,on ? selected : ink,name);
        if (on && !ghost) map.dimensions(lot.a,lot.b,selected);
    }
    if (sizable) for (int i = 0; i < 4; ++i) {
        const auto px = map.pixel(corner(*chosen,i));
        const float r = i == grip ? 6.f : 4.f;
        list.AddRectFilled({px.x-r,px.y-r},{px.x+r,px.y+r},selected);
    }
    if (ghost) {
        map.fill(a,b,IM_COL32(242,189,120,45));
        map.rect(a,b,selected,2.f);
        map.dimensions(a,b,selected);
    }
    char footer[100];
    if (hovered) std::snprintf(footer,sizeof(footer),"X %.2f m  /  Z %.2f m    |    grade %g m",p.x,p.y,spacing);
    else std::snprintf(footer,sizeof(footer),"X para a direita  /  Z para baixo    |    grade %g m",spacing);
    const float top = map.hi.y-ImGui::GetFontSize()-12;
    list.AddRectFilled({map.lo.x,top},map.hi,mapBg);
    list.AddText({map.lo.x+9,top+6},ink,footer);
    list.AddRect(map.lo,map.hi,outline);
    list.PopClipRect();
}

void DistrictPanel::inspector(const Lot* chosen, std::string_view open, Json& action) {
    if (tool == Tool::House) {
        ImGui::TextColored(amber,"NOVA CASA");
        ImGui::TextWrapped("Clique no mapa para colocar o terreno. A casa nasce sem móveis nem luzes, com portas, "
                           "janelas e dois ambientes para refazer na Planta.");
        return;
    }
    if (tool == Tool::Create) {
        ImGui::TextColored(amber,"NOVO CENÁRIO");
        ImGui::TextWrapped("Arraste no mapa para desenhar a base do volume.");
        meters("Altura",newHeight);
        newHeight = std::clamp(newHeight,smallest,60.);
        return;
    }
    if (!chosen) {
        ImGui::TextColored(amber,"LOTES");
        ImGui::TextWrapped("Arraste um lote para mudar de lugar. Puxe os cantos de um cenário para mudar o tamanho.");
        return;
    }
    ImGui::TextColored(amber,"LOTE  %.*s",int(chosen->id.size()),chosen->id.data());
    ImGui::TextUnformatted(chosen->playable ? "Casa jogável" : "Cenário");
    if (chosen->playable) {
        const auto plan = text(chosen->row->at("plan"));
        ImGui::TextWrapped("Planta: %.*s",int(plan.size()),plan.data());
        ImGui::Text("Pavimentos: %d",chosen->row->at("floors").get<int>());
        if (commit("Abrir esta casa",chosen->id != open,"Esta casa já está aberta.")) action = {{"op","open"},{"id",chosen->id}};
    }
    Values current{chosen->position};
    if (!chosen->playable) {
        const auto& size = chosen->row->at("size");
        current.width = size.at(0);
        current.height = size.at(1);
        current.depth = size.at(2);
    }
    if (!(source == current)) source = value = current;
    heading("Posição");
    meters("X",value.position.x);
    meters("Z",value.position.y);
    if (!chosen->playable) {
        heading("Tamanho");
        meters("Largura",value.width);
        meters("Altura",value.height);
        meters("Profundidade",value.depth);
    }
    const bool sized = chosen->playable || (value.width > 0. && value.height > 0. && value.depth > 0.);
    if (commit("Aplicar medidas",!(value == source) && finite(value.position) && sized,"Mude uma medida; os tamanhos são maiores que zero.")) {
        action = {{"op","place"},{"id",chosen->id},{"position",coordinates(value.position)}};
        if (!chosen->playable) action["size"] = Json::array({value.width,value.height,value.depth});
    }
    ImGui::Spacing();
    if (commit(tool == Tool::Duplicate ? "Cancelar cópia" : "Duplicar",true))
        tool = tool == Tool::Duplicate ? Tool::Select : Tool::Duplicate;
    if (tool == Tool::Duplicate) ImGui::TextWrapped("Clique no mapa para colocar a cópia.");
    else if (chosen->playable) ImGui::TextWrapped("A cópia leva o conteúdo da casa.");
    const char* kept = lots.size() == 1 ? "É o último lote do bairro. Crie ou duplique outro antes de remover este." :
        chosen->id == open ? "Esta casa está aberta. Para removê-la, abra o bairro inteiro ou outra casa." : nullptr;
    if (commit("Remover do bairro",!kept)) action = {{"op","remove"},{"id",chosen->id}};
    if (kept) ImGui::TextWrapped("%s",kept);
}

DistrictPanel::Json DistrictPanel::draw(const Json& district, bool editable, const Workspace& workspace) {
    const int current = ImGui::GetFrameCount();
    if (frame+1 != current || !editable) {
        if (gesture != Gesture::Pan) gesture = Gesture::None;
        tool = Tool::Select;
    }
    frame = current;
    describe(district);
    const auto open = text(district.at("open")); // Vazio com o bairro inteiro aberto.
    const ImVec2 padding = ImGui::GetStyle().WindowPadding;
    Json action;
    region(workspace.outline,"##bairro_lista",scrolling,padding,[&] { list(open); });
    region(workspace.tools,"##bairro_ferramentas",ui::fixed | ImGuiWindowFlags_NoScrollWithMouse,
           {padding.x,(workspace.tools.size.y-ImGui::GetFrameHeight())*.5f},[&] { toolbar(editable); });
    region(workspace.center,"##bairro_mapa",ui::fixed | ImGuiWindowFlags_NoScrollWithMouse,{},[&] {
        ImGui::InvisibleButton("##lotes_xz",workspace.center.size,ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonMiddle);
        if (ImGui::IsItemHovered()) ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
        canvas({*ImGui::GetWindowDrawList(),ImGui::GetItemRectMin(),ImGui::GetItemRectMax(),center,scale},district,editable,action);
    });
    region(workspace.inspector,"##bairro_inspetor",scrolling,padding,[&] {
        ImGui::BeginDisabled(!editable || gesture != Gesture::None || !action.is_null());
        inspector(find(selection),open,action);
        ImGui::EndDisabled();
    });
    return action;
}
} // namespace venn
