#include "district_panel.hpp"
#include "canvas.hpp"
#include "editor_ui.hpp"
#include "overlay.hpp"
#include "text_input.hpp"
#include <glm/geometric.hpp>
#include <algorithm>
#include <limits>
#include <utility>

namespace venn {
namespace {
using namespace mapview;
constexpr ImGuiWindowFlags scrolling = ui::fixed & ~ImGuiWindowFlags_NoScrollbar;
constexpr double farthest = 1.5, closest = 160.; // Pixels por metro.
constexpr double smallest = .5;                  // Menor lado de uma construção desenhada, em metros.
constexpr float ground = .03f;                   // Altura do contorno desenhado no chão da cena, em metros.
constexpr double shell = .1, eaves = .6;         // O que parede e telhado avançam além do volume do lote, em metros.
constexpr double curb = 3.;                      // Distância em que uma casa nova encosta na calçada, em metros.

Point low(const Json& rect) { return {rect.at(0).get<double>(),rect.at(1).get<double>()}; }
Point high(const Json& rect) { return {rect.at(2).get<double>(),rect.at(3).get<double>()}; }
// Nome de uma opção do bairro: pares [chave, rótulo].
std::string_view option(const Json& options, std::string_view key) {
    for (const auto& pair : options) if (text(pair.at(0)) == key) return text(pair.at(1));
    return key;
}
// Escolha com efeito imediato; `automatic` acrescenta a opção que volta ao automático (nulo).
bool choose(const char* label, const Json& options, const Json& current, const char* automatic, Json& chosen) {
    bool changed = false;
    ui::label(label);
    std::string shown = automatic ? automatic : "";
    for (const auto& pair : options) if (pair.at(0) == current) shown = pair.at(1);
    ImGui::PushID(label);
    if (ImGui::BeginCombo("##opção",shown.c_str())) {
        if (automatic && ImGui::Selectable(automatic,current.is_null()) && !current.is_null()) { chosen = nullptr; changed = true; }
        for (const auto& pair : options)
            if (ImGui::Selectable(pair.at(1).get_ref<const std::string&>().c_str(),pair.at(0) == current) && pair.at(0) != current) {
                chosen = pair.at(0);
                changed = true;
            }
        ImGui::EndCombo();
    }
    ImGui::PopID();
    return changed;
}
Json fields(std::string_view id, const char* key, Json value) {
    return {{"op","fields"},{"id",id},{"fields",{{key,std::move(value)}}}};
}
// Rua de `from` a `to` na direção em que o traço mais avança.
void roadway(Point from, Point to, double width, Point& a, Point& b) {
    const Point along = std::abs(to.x-from.x) >= std::abs(to.y-from.y) ? Point{1,0} : Point{0,1};
    const Point end = from+along*glm::dot(to-from,along), half = Point{along.y,along.x}*(width*.5);
    a = minPoint(from,end)-half;
    b = maxPoint(from,end)+half;
}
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

void DistrictPanel::begin(Start what) {
    release();
    tool = what == Start::House ? Tool::House : what == Start::Street ? Tool::Street : Tool::Create;
    frame = ImGui::GetFrameCount();
}

void DistrictPanel::duplicate() { tool = Tool::Duplicate; }

void DistrictPanel::release() {
    selection.clear();
    tool = Tool::Select;
    gesture = Gesture::None;
    shown = false;
}

bool DistrictPanel::cancelInteraction() {
    if (gesture != Gesture::None) { gesture = Gesture::None; return true; }
    if (tool == Tool::Select) return false;
    tool = Tool::Select;
    return true;
}

void DistrictPanel::describe(const Json& district) {
    lots.clear();
    for (const auto& row : district.at("lots"))
    {
        const auto type = text(row.at("type"));
        lots.push_back({&row,text(row.at("id")),low(row.at("rect")),high(row.at("rect")),low(row.at("position")),
                        type == "playable" ? Type::House : type == "street" ? Type::Street : Type::Scenery});
    }
    // O lote que acabou de surgir fica selecionado para receber as medidas.
    if (!known.empty()) for (const auto& lot : lots)
        if (std::ranges::find(known,lot.id) == known.end()) { selection = lot.id; reveal = true; }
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

void DistrictPanel::list(std::string_view open, const Json& kinds) {
    constexpr std::pair<Type,const char*> groups[]{{Type::House,"CASAS"},{Type::Street,"RUAS"},{Type::Scenery,"CONSTRUÇÕES"}};
    for (const auto& [type,title] : groups) {
        const auto amount = std::ranges::count(lots,type,&Lot::type);
        if (!amount || !ui::section((std::string(title)+"  "+std::to_string(amount)).append("###").append(title).c_str())) continue;
        for (const auto& lot : lots) {
            if (lot.type != type) continue;
            ImGui::PushID(lot.id.data(),lot.id.data()+lot.id.size());
            const std::string kind(type == Type::House ? lot.id == open ? "aberta" : "" :
                type == Type::Street ? text(field(lot.row->at("fields"),"name")) : option(kinds,text(lot.row->at("kind"))));
            if (ImGui::Selectable(std::string(lot.id).c_str(),lot.id == selection)) selection = lot.id;
            if (reveal && lot.id == selection) { ImGui::SetScrollHereY(); reveal = false; }
            ImGui::SameLine(ImGui::GetContentRegionAvail().x+ImGui::GetStyle().WindowPadding.x-ImGui::CalcTextSize(kind.c_str()).x);
            ImGui::TextDisabled("%s",kind.c_str());
            ImGui::PopID();
        }
    }
}

void DistrictPanel::toolbar(bool editable) {
    constexpr const char *select = "Selecionar", *home = "Nova casa", *create = "Construção", *road = "Rua", *grid = "Encaixe 0,25 m",
                         *frame = "Enquadrar", *more = "Mais";
    const auto& style = ImGui::GetStyle();
    const auto width = [](const char* name) { return ImGui::CalcTextSize(name).x; };
    const float mark = ImGui::GetFrameHeight()+style.ItemInnerSpacing.x;
    const bool whole = 5*mark+width(select)+width(home)+width(create)+width(road)+width(grid)+width(frame)+
                       2*style.FramePadding.x+5*style.ItemSpacing.x <= ImGui::GetContentRegionAvail().x;
    const auto choice = [&](const char* name, Tool next) {
        if (ImGui::RadioButton(name,tool == next)) { tool = next; gesture = Gesture::None; }
        ImGui::SameLine();
    };
    ImGui::BeginDisabled(!editable);
    choice(select,Tool::Select);
    choice(home,Tool::House);
    choice(create,Tool::Create);
    choice(road,Tool::Street);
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

void DistrictPanel::refresh(const Json& district, bool editable) {
    const int current = ImGui::GetFrameCount();
    if (frame+1 < current || !editable) {
        if (gesture != Gesture::Pan) gesture = Gesture::None;
        tool = Tool::Select;
    }
    frame = current;
    describe(district);
    if (newWidth <= 0.) newWidth = district.at("options").at("width");
}

std::vector<Bounds> DistrictPanel::volumes(const Json& district) {
    describe(district);
    const bool built = std::ranges::any_of(lots,[](const Lot& lot) { return lot.type != Type::Street; });
    std::vector<Bounds> result;
    for (const auto& lot : lots) if (!built || lot.type != Type::Street) result.push_back(volumeOf(lot));
    return result;
}

// Gesto do quadro, igual no mapa e na cena: `p` é o ponto do chão sob o cursor. Devolve o contorno
// do lote novo, copiado, movido ou redimensionado.
DistrictPanel::Ghost DistrictPanel::interact(const Pointer& pointer, const Json& district, bool editable, const Lot*& chosen,
                                             Json& action) {
    const Point p = pointer.p;
    // Terreno de uma casa nova, com o meio sob o cursor.
    const Point front = low(district.at("terrain")), back = high(district.at("terrain"));
    Point site = snap(p-(front+back)*.5);
    double gap = curb;
    if (snapping) for (const auto& road : district.at("roads")) {
        const auto dock = [&](const Json& edge) {
            const double away = high(edge).y-front.y-site.y;
            if (low(edge).x <= p.x && p.x <= high(edge).x && std::abs(away) < std::abs(gap)) gap = away;
        };
        if (road.at("walks").empty()) dock(road.at("road"));
        for (const auto& walk : road.at("walks")) dock(walk);
    }
    if (std::abs(gap) < curb) site.y += gap;
    if (pointer.probing && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        if (tool == Tool::Create || tool == Tool::Street) {
            anchor = snap(p);
            gesture = Gesture::Draw;
        } else if (tool == Tool::House) {
            action = {{"op","house"},{"position",coordinates(site)}};
            tool = Tool::Select;
        } else if (tool == Tool::Duplicate && chosen) {
            action = {{"op","duplicate"},{"id",chosen->id},{"position",coordinates(snap(p-(chosen->a+chosen->b)*.5+chosen->position))}};
            tool = Tool::Select;
        } else if (pointer.grip >= 0) {
            anchor = corner(*chosen,3-pointer.grip);
            gesture = Gesture::Resize;
        } else {
            chosen = pointer.under;
            selection = chosen ? chosen->id : std::string_view{};
            reveal = chosen;
            if (chosen && editable) { anchor = p; gesture = Gesture::Move; }
        }
    }

    Ghost ghost;
    auto& [a,b,visible] = ghost;
    if (gesture == Gesture::Draw && tool == Tool::Street) {
        roadway(anchor,snap(p),newWidth,a,b);
        visible = true;
    } else if (gesture == Gesture::Draw || gesture == Gesture::Resize) {
        const Point tip = snap(p);
        a = minPoint(anchor,tip);
        b = maxPoint(anchor,tip);
        visible = true;
    } else if (tool == Tool::House) {
        a = front+site;
        b = back+site;
        visible = pointer.hovered;
    } else if (chosen && (gesture == Gesture::Move || (tool == Tool::Duplicate && pointer.hovered))) {
        const Point from = gesture == Gesture::Move ? anchor : (chosen->a+chosen->b)*.5;
        const Point delta = snap(chosen->position+p-from)-chosen->position;
        a = chosen->a+delta;
        b = chosen->b+delta;
        visible = gesture != Gesture::Move || ImGui::IsMouseDragging(ImGuiMouseButton_Left);
    }
    if (ImGui::IsMouseDown(ImGuiMouseButton_Left) || gesture == Gesture::None || gesture == Gesture::Pan) return ghost;
    const auto done = std::exchange(gesture,Gesture::None);
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
        if (done == Gesture::Move) {
            // Abaixo do limiar do ImGui o deslocamento é nulo: o clique só escolhe.
            const auto drag = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left);
            if (chosen && (drag.x != 0.f || drag.y != 0.f) && a != chosen->a)
                action = {{"op","place"},{"id",chosen->id},{"position",coordinates(chosen->position+a-chosen->a)}};
        } else if (drawable(a,b)) {
            if (done == Gesture::Draw && tool == Tool::Street) {
                // Um toque sem arrastar não tem direção.
                if (std::max(b.x-a.x,b.y-a.y) >= newWidth+1.) {
                    action = {{"op","street"},{"position",coordinates((a+b)*.5)},{"size",volume(a,b,0.)}};
                    tool = Tool::Select;
                }
            } else if (done == Gesture::Draw) {
                action = {{"op","create"},{"position",coordinates((a+b)*.5)},{"size",volume(a,b,newHeight)},{"kind",newKind}};
                tool = Tool::Select;
            } else if (chosen && (a != chosen->a || b != chosen->b))
                action = {{"op","place"},{"id",chosen->id},{"position",coordinates((a+b)*.5)},
                          {"size",volume(a,b,chosen->row->at("size").at(1).get<double>())}};
        }
    }
    visible = false;
    return ghost;
}

// Volume do lote na cena; o de uma casa cobre os cômodos, sem o quintal.
Bounds DistrictPanel::volumeOf(const Lot& lot) const {
    Point a = lot.a, b = lot.b;
    double height = 0.;
    if (lot.type == Type::House) {
        const auto& rooms = lot.row->at("rooms");
        if (!rooms.empty()) { a = low(rooms.front()); b = high(rooms.front()); }
        for (const auto& room : rooms) { a = minPoint(a,low(room)); b = maxPoint(b,high(room)); }
        height = 3.*lot.row->at("floors").get<double>();
    } else if (lot.type == Type::Scenery) // A praça é aberta: só o chão dela conta.
        height = text(lot.row->at("kind")) == "praca" ? .3 : lot.row->at("size").at(1).get<double>();
    const Point middle = (a+b)*.5, half = (b-a)*.5;
    const float top = std::max(ground,float(height)), base = lot.type == Type::Street ? -.2f : 0.f;
    return {{float(middle.x),(top+base)*.5f,float(middle.y)},{float(half.x),(top-base)*.5f,float(half.y)}};
}

bool DistrictPanel::scene(const Json& district, const Overlay& overlay, glm::vec3 ray, bool inside, float reach, Json& action) {
    refresh(district,true);
    const auto open = text(district.at("open"));
    const Lot* chosen = find(selection);
    if (chosen && chosen->id == open) chosen = nullptr; // A casa aberta se edita peça por peça.
    const auto spot = [&](Point p) { return glm::vec3(float(p.x),ground,float(p.y)); };
    const bool probing = inside && gesture == Gesture::None;
    const bool sizable = tool == Tool::Select && chosen && chosen->type != Type::House;
    int grip = -1;
    ImVec2 corners[4];
    bool seen[4]{};
    if (sizable) for (int i = 0; i < 4; ++i) {
        seen[i] = overlay.project(spot(corner(*chosen,i)),corners[i]);
        const auto mouse = ImGui::GetIO().MousePos;
        if (probing && seen[i] && std::hypot(mouse.x-corners[i].x,mouse.y-corners[i].y) <= 9.f) grip = i;
    }
    const bool clicked = probing && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    const float surface = reach; // Superfície da cena sob o cursor; infinita sem nenhuma.
    const Lot* under = nullptr;
    if (clicked && tool == Tool::Select && grip < 0) for (const auto& lot : lots) {
        if (lot.id == open) continue;
        const auto volume = volumeOf(lot);
        float depth = reach;
        if (intersects(volume,overlay.eye,ray,depth)) {
            if (depth <= Overlay::nearest) continue; // Quem está dentro de um volume não o escolhe.
            reach = depth;
            under = &lot;
        } else if (std::isfinite(surface) && lot.type != Type::Street && !under) {
            // Parede e telhado ficam por fora do volume: vale a superfície atingida sobre a planta dele.
            const auto at = overlay.eye+ray*surface;
            const float top = volume.center.y+volume.half.y;
            const double out = at.y > top ? eaves : shell;
            const Point middle{volume.center.x,volume.center.z}, half{volume.half.x+out,volume.half.z+out};
            if (at.y > 2*ground && contains({at.x,at.z},middle-half,middle+half)) under = &lot;
        }
    }
    // O lote é levado pela base sob o ponto pego: numa fachada alta, o chão atrás do cursor está longe
    // demais ou nem existe. Com a base fora da vista, o clique só escolhe.
    const auto mouse = ImGui::GetIO().MousePos;
    bool based = true;
    if (gesture == Gesture::None) hold = {};
    if (under) {
        const auto hit = overlay.eye+ray*reach;
        ImVec2 base;
        based = overlay.eye.y > 0.f && overlay.project({hit.x,0.f,hit.z},base);
        if (based) hold = {base.x-mouse.x,base.y-mouse.y};
    }
    // Acima do horizonte não há chão: o gesto segue no último ponto.
    const auto toward = overlay.ray({mouse.x+hold.x,mouse.y+hold.y});
    const bool below = toward.y < -1e-3f && overlay.eye.y > 0.f;
    if (below) {
        const auto at = overlay.eye-toward*(overlay.eye.y/toward.y);
        aim = {at.x,at.z};
    }
    const bool taken = gesture != Gesture::None || (clicked && (under || grip >= 0 || tool != Tool::Select));
    const auto ghost = interact({aim,under,grip,probing && (below || tool == Tool::Select),inside && below},district,based,chosen,action);

    shown = chosen;
    if (chosen) {
        box = volumeOf(*chosen);
        overlay.box(box,selected,1.8f);
        if (sizable && !ghost.visible) for (int i = 0; i < 4; ++i) if (seen[i]) {
            const float r = i == grip ? 6.f : 4.f;
            overlay.list.AddRectFilled({corners[i].x-r,corners[i].y-r},{corners[i].x+r,corners[i].y+r},selected);
        }
    }
    if (ghost.visible) {
        const Point& a = ghost.a, b = ghost.b;
        const double height = tool == Tool::Create ? newHeight : tool == Tool::House || tool == Tool::Street || !chosen ? 0. :
                              double(box.center.y+box.half.y);
        const Point middle = (a+b)*.5, half = (b-a)*.5;
        const float top = std::max(ground,float(height));
        overlay.box({{float(middle.x),top*.5f,float(middle.y)},{float(half.x),top*.5f,float(half.y)}},selected,2.f);
        if (ImVec2 at; overlay.project(spot(middle),at)) {
            char size[48];
            std::snprintf(size,sizeof(size),"%.2f x %.2f m",b.x-a.x,b.y-a.y);
            label(overlay.list,at,selected,size);
        }
    }
    return taken;
}

DistrictPanel::Json DistrictPanel::properties(const Json& district) {
    describe(district);
    Json action;
    inspector(find(selection),district,text(district.at("open")),action);
    return action;
}

void DistrictPanel::items(const Json& district) {
    describe(district);
    list(text(district.at("open")),district.at("options").at("kinds"));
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
    const auto& roads = district.at("roads");
    const bool probing = hovered && !cancelled && gesture == Gesture::None;
    const Lot* under = probing && tool == Tool::Select ? pick(p) : nullptr;
    const bool sizable = editable && tool == Tool::Select && chosen && chosen->type != Type::House;
    int grip = -1;
    if (sizable && probing) for (int i = 0; i < 4; ++i)
        if (distance(p,corner(*chosen,i))*scale <= 9.) grip = i;
    const auto [a,b,ghost] = interact({p,under,grip,probing,hovered},district,editable,chosen,action);

    auto& list = map.list;
    list.PushClipRect(map.lo,map.hi,true);
    const double spacing = map.backdrop();
    for (const auto& road : roads) for (const auto& walk : road.at("walks")) map.fill(low(walk),high(walk),IM_COL32(92,95,92,255));
    for (const auto& road : roads) map.fill(low(road.at("road")),high(road.at("road")),IM_COL32(54,57,60,255));
    const auto dots = [&](const Json& points, double radius, ImU32 color) {
        const float size = std::max(1.5f,float(radius*scale));
        for (const auto& point : points) list.AddCircleFilled(map.pixel(low(point)),size,color,size < 4.f ? 6 : 14);
    };
    for (const auto& lot : lots) {
        if (lot.type != Type::Street) continue;
        const bool on = &lot == chosen;
        if (on) map.fill(lot.a,lot.b,IM_COL32(102,80,53,130));
        if (on || &lot == under) map.rect(lot.a,lot.b,on ? selected : ink,on ? 2.f : 1.f);
        dots(lot.row->at("trees"),1.3,IM_COL32(74,104,72,230));
        dots(lot.row->at("cars"),.9,IM_COL32(120,128,132,255));
        dots(lot.row->at("lamps"),.35,IM_COL32(246,190,104,255));
    }
    const auto title = [&](const Lot& lot, ImU32 color, bool always) {
        const std::string shown(lot.type == Type::Street && !text(field(lot.row->at("fields"),"name")).empty() ?
                                text(field(lot.row->at("fields"),"name")) : lot.id);
        const auto size = ImGui::CalcTextSize(shown.c_str());
        if (always || ((lot.b.x-lot.a.x)*scale > size.x+10. && (lot.b.y-lot.a.y)*scale > size.y+6.))
            label(list,map.pixel((lot.a+lot.b)*.5),color,shown.c_str());
    };
    for (const auto& lot : lots) {
        if (lot.type == Type::Street) continue;
        const bool on = &lot == chosen, playable = lot.type == Type::House;
        const ImU32 color = on ? selected : &lot == under ? ink : outline;
        map.fill(lot.a,lot.b,on ? IM_COL32(102,80,53,130) : playable ? IM_COL32(42,59,59,191) :
                 text(lot.row->at("kind")) == "praca" ? IM_COL32(48,62,46,220) : IM_COL32(58,54,50,220));
        if (playable) for (const auto& room : lot.row->at("rooms")) map.rect(low(room),high(room),axes);
        map.rect(lot.a,lot.b,color,on ? 2.f : 1.f);
        if (!playable) {
            // Um traço mostra para que lado a construção olha.
            constexpr Point sides[]{{0,-1},{1,0},{0,1},{-1,0}};
            const Point side = sides[lot.row->at("front").get<int>()&3], half = (lot.b-lot.a)*.5;
            const Point door = (lot.a+lot.b)*.5+side*half, across = Point{side.y,side.x}*std::min(1.2,std::min(half.x,half.y)*.6);
            map.line(door-across,door+across,selected,3.f);
        }
    }
    for (const auto& lot : lots) if (&lot != chosen) title(lot,ink,&lot == under);
    if (chosen) {
        title(*chosen,selected,true);
        if (!ghost) map.dimensions(chosen->a,chosen->b,selected);
    }
    // Um clique no vazio troca o lote escolhido por nada: o `interact` acima pode ter anulado
    // `chosen`, e as alças só valem para quem ainda existe.
    if (sizable && chosen) for (int i = 0; i < 4; ++i) {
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

bool DistrictPanel::slide(const char* label, const std::string& key, double saved, const Json& range, const char* format,
                          double& chosen) {
    float shown = held == key ? heldValue : float(saved);
    ui::label(label);
    ImGui::PushID(key.c_str());
    ImGui::SliderFloat("##valor",&shown,range.at(1).get<float>(),range.at(2).get<float>(),format,ImGuiSliderFlags_AlwaysClamp);
    ImGui::PopID();
    if (ImGui::IsItemActive()) { held = key; heldValue = shown; }
    if (!ImGui::IsItemDeactivated()) return false;
    held.clear();
    chosen = std::round(double(shown)*100.)/100.;
    return chosen != std::round(saved*100.)/100.;
}

void DistrictPanel::distances(const Json& district, Json& action) {
    if (!ui::section("Distâncias do bairro")) return;
    const auto& saved = district.at("exterior");
    const auto& ranges = district.at("options").at("exterior");
    const auto row = [&](const char* label, const char* key, const char* format, const char* help) {
        const auto& range = ranges.at(key);
        double chosen;
        if (slide(label,std::string("exterior/")+key,saved.contains(key) ? number(saved,key) : range.at(0).get<double>(),range,format,chosen)) {
            Json next = saved;
            next[key] = key == std::string_view("budget") ? Json(std::lround(chosen)) : Json(chosen);
            action = {{"op","exterior"},{"fields",std::move(next)}};
        }
        ImGui::SetItemTooltip("%s",help);
    };
    row("Visão","view","%.0f m","Até onde o bairro aparece.");
    row("Detalhe","detail","%.2f x","Multiplica as distâncias em que grades, folhas e esquadrias aparecem.");
    row("Memória","budget","%.0f MiB","Memória de vídeo reservada para as ruas e construções carregadas.");
}

void DistrictPanel::scenery(const Lot& lot, const Json& options, Json& action) {
    const auto& row = *lot.row;
    static const Json fronts = Json::array({{0,"Para cima"},{1,"Para a direita"},{2,"Para baixo"},{3,"Para a esquerda"}});
    Json chosen;
    if (choose("Tipo",options.at("kinds"),row.at("kind"),nullptr,chosen)) action = fields(lot.id,"kind",chosen);
    if (choose("Cor",options.at("colors"),row.at("color"),"Automática",chosen)) action = fields(lot.id,"color",chosen);
    if (choose("Frente",fronts,row.at("turn"),"Rua mais próxima",chosen)) action = fields(lot.id,"turn",chosen);
    static const Json lamps = Json::array({{true,"Acesa"},{false,"Sem luz"}});
    if (choose("Luz da porta",lamps,row.at("lamp"),"Automática",chosen)) action = fields(lot.id,"lamp",chosen);
}

void DistrictPanel::street(const Lot& lot, const Json& options, Json& action) {
    const auto& saved = lot.row->at("fields");
    const auto title = text(field(saved,"name"));
    ui::label("Nome");
    ImGui::PushID(lot.id.data(),lot.id.data()+lot.id.size());
    if (naming.empty()) name = title;
    inputText("##nome","",name);
    if (ImGui::IsItemActive()) naming = lot.id;
    else if (!naming.empty()) {
        naming.clear();
        if (name != title) action = fields(lot.id,"name",name.empty() ? Json() : Json(name));
    }
    const auto& controls = options.at("controls");
    const auto row = [&](const char* label, const char* key, const char* format) {
        double chosen;
        const auto& range = controls.at(key);
        if (slide(label,std::string(lot.id)+"/"+key,saved.contains(key) ? number(saved,key) : range.at(0).get<double>(),range,format,chosen))
            action = fields(lot.id,key,chosen);
    };
    row("Calçada","sidewalk","%.2f m");
    bool shown[3];
    int k = 0;
    for (const auto& prop : options.at("props")) {
        const auto& key = prop.at(0).get_ref<const std::string&>();
        shown[k] = !saved.contains(key) || saved.at(key).get<bool>();
        // Ligado é o padrão, que não ocupa o arquivo.
        if (ImGui::Checkbox(prop.at(1).get_ref<const std::string&>().c_str(),&shown[k])) action = fields(lot.id,key.c_str(),shown[k] ? Json() : Json(false));
        if (key == "lamps" && shown[k]) {
            row("Entre postes","spacing","%.0f m");
            row("Intensidade","power","%.1f");
            row("Alcance","range","%.1f m");
            ui::label("Cor da luz");
            const auto& stored = saved.contains("color") ? saved.at("color") : options.at("color");
            float color[3]{stored.at(0).get<float>(),stored.at(1).get<float>(),stored.at(2).get<float>()};
            if (tinting) std::ranges::copy(tint,color);
            if (ImGui::ColorEdit3("##cor",color,ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_Float)) {
                std::copy_n(color,3,tint.begin());
                tinting = true;
            }
            if (tinting && !ImGui::IsMouseDown(ImGuiMouseButton_Left) && !ImGui::IsAnyItemActive()) {
                tinting = false;
                const auto part = [](float v) { return std::round(double(v)*1000.)/1000.; };
                action = fields(lot.id,"color",Json::array({part(tint[0]),part(tint[1]),part(tint[2])}));
            }
        }
        if (key == "trees" && shown[k]) row("Entre árvores","planting","%.0f m");
        if (++k == 3) break;
    }
    ImGui::PopID();
}

void DistrictPanel::inspector(const Lot* chosen, const Json& district, std::string_view open, Json& action) {
    const auto& options = district.at("options");
    if (!naming.empty() && (!chosen || chosen->id != naming)) { // O nome vale mesmo para quem já clicou em outro lugar.
        if (find(naming)) action = fields(std::exchange(naming,{}),"name",name.empty() ? Json() : Json(name));
        naming.clear();
        return;
    }
    if (tool == Tool::House) {
        ImGui::TextColored(amber,"NOVA CASA");
        ImGui::TextWrapped("Clique no chão para colocar o terreno. A casa nasce sem móveis nem luzes, com portas, "
                           "janelas e dois ambientes para refazer na Planta.");
        return;
    }
    if (tool == Tool::Create) {
        ImGui::TextColored(amber,"NOVA CONSTRUÇÃO");
        ImGui::TextWrapped("Arraste no chão para desenhar a base. A frente se vira para a rua mais próxima.");
        Json kind;
        if (choose("Tipo",options.at("kinds"),newKind,nullptr,kind)) newKind = kind;
        meters("Altura",newHeight);
        newHeight = std::clamp(newHeight,smallest,60.);
        return;
    }
    if (tool == Tool::Street) {
        ImGui::TextColored(amber,"NOVA RUA");
        ImGui::TextWrapped("Arraste no chão do começo ao fim da rua. Calçadas, postes, árvores e carros nascem com ela, "
                           "e os cruzamentos se abrem sozinhos.");
        meters("Largura",newWidth);
        newWidth = std::clamp(newWidth,2.,30.);
        return;
    }
    if (!chosen) {
        ImGui::TextColored(amber,"BAIRRO");
        ImGui::TextWrapped("Arraste uma casa, construção ou rua para mudar de lugar. Puxe os cantos para mudar o tamanho.");
        distances(district,action);
        return;
    }
    const bool playable = chosen->type == Type::House;
    ImGui::TextColored(amber,playable ? "CASA  %.*s" : chosen->type == Type::Street ? "RUA  %.*s" : "CONSTRUÇÃO  %.*s",
                       int(chosen->id.size()),chosen->id.data());
    if (playable) {
        const auto plan = text(chosen->row->at("plan"));
        ImGui::TextWrapped("Planta: %.*s",int(plan.size()),plan.data());
        ImGui::Text("Pavimentos: %d",chosen->row->at("floors").get<int>());
        if (commit("Abrir esta casa",chosen->id != open,"Esta casa já está aberta.")) action = {{"op","open"},{"id",chosen->id}};
    } else if (chosen->type == Type::Street) street(*chosen,options,action);
    else scenery(*chosen,options,action);
    Values current{chosen->position};
    if (!playable) {
        const auto& size = chosen->row->at("size");
        current.width = size.at(0);
        current.height = size.at(1);
        current.depth = size.at(2);
    }
    if (!(source == current)) source = value = current;
    heading("Posição");
    meters("X",value.position.x);
    meters("Z",value.position.y);
    if (!playable) {
        heading("Tamanho");
        meters("Em X",value.width);
        if (chosen->type == Type::Scenery) meters("Altura",value.height);
        meters("Em Z",value.depth);
    }
    const bool sized = playable || (value.width > 0. && value.depth > 0. && (chosen->type == Type::Street || value.height > 0.));
    if (commit("Aplicar medidas",!(value == source) && finite(value.position) && sized,"Mude uma medida; os tamanhos são maiores que zero.")) {
        action = {{"op","place"},{"id",chosen->id},{"position",coordinates(value.position)}};
        if (!playable) action["size"] = Json::array({value.width,value.height,value.depth});
    }
    ImGui::Spacing();
    if (commit(tool == Tool::Duplicate ? "Cancelar cópia" : "Duplicar",true))
        tool = tool == Tool::Duplicate ? Tool::Select : Tool::Duplicate;
    if (tool == Tool::Duplicate) ImGui::TextWrapped("Clique no chão para colocar a cópia.");
    else if (playable) ImGui::TextWrapped("A cópia leva o conteúdo da casa.");
    const char* kept = lots.size() == 1 ? "É o último item do bairro. Crie ou duplique outro antes de remover este." :
        chosen->id == open ? "Esta casa está aberta. Para removê-la, abra o bairro inteiro ou outra casa." : nullptr;
    if (commit("Remover do bairro",!kept)) action = {{"op","remove"},{"id",chosen->id}};
    if (kept) ImGui::TextWrapped("%s",kept);
}

DistrictPanel::Json DistrictPanel::draw(const Json& district, bool editable, const Workspace& workspace) {
    refresh(district,editable);
    const auto open = text(district.at("open")); // Vazio com o bairro inteiro aberto.
    const ImVec2 padding = ImGui::GetStyle().WindowPadding;
    Json action;
    region(workspace.outline,"##bairro_lista",scrolling,padding,[&] { list(open,district.at("options").at("kinds")); });
    region(workspace.tools,"##bairro_ferramentas",ui::fixed | ImGuiWindowFlags_NoScrollWithMouse,
           {padding.x,(workspace.tools.size.y-ImGui::GetFrameHeight())*.5f},[&] { toolbar(editable); });
    region(workspace.center,"##bairro_mapa",ui::fixed | ImGuiWindowFlags_NoScrollWithMouse,{},[&] {
        ImGui::InvisibleButton("##lotes_xz",workspace.center.size,ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonMiddle);
        if (ImGui::IsItemHovered()) ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
        canvas({*ImGui::GetWindowDrawList(),ImGui::GetItemRectMin(),ImGui::GetItemRectMax(),center,scale},district,editable,action);
    });
    region(workspace.inspector,"##bairro_inspetor",scrolling,padding,[&] {
        ImGui::BeginDisabled(!editable || gesture != Gesture::None || !action.is_null());
        inspector(find(selection),district,open,action);
        ImGui::EndDisabled();
    });
    return action;
}
} // namespace venn
