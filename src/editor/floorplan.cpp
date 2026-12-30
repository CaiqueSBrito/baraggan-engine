#include "floorplan.hpp"
#include "canvas.hpp"
#include "../ui/editor_ui.hpp"
#include <iterator>
#include <limits>
#include <span>

namespace venn {
namespace {
using namespace mapview;
constexpr ImVec4 warning = skin::error;
constexpr ImU32 support = IM_COL32(104,190,214,255);
constexpr int topFloor = 4;
constexpr double minSegment = .10, minRoom = .65, minStairs = 3.;
constexpr double minThickness = .04, maxThickness = 1., minHeight = .15, maxHeight = 3.;

struct Choice { const char* key; const char* label; };
constexpr Choice cores[]{{"wood","Madeira"},{"concrete","Concreto"},{"metal","Metal"}};
constexpr Choice finishes[]{{"parquet","Parquet"},{"limewash","Cal"},{"sage","Verde sálvia"},{"frame_walnut","Nogueira"}};
constexpr Choice openings[]{{"none","Sem vão"},{"door","Porta"},{"window","Janela"},{"arch","Arco"},{"open","Vão total"}};

constexpr ImGuiWindowFlags scrolling = ui::fixed & ~ImGuiWindowFlags_NoScrollbar;

// Janela de um painel: posição e tamanho da área, sem título e com o preenchimento dado.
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

bool flag(const Json& row, const char* key) {
    const auto& value = field(row,key);
    return value.is_boolean() && value.get<bool>();
}

int choice(std::span<const Choice> choices, std::string_view key, int fallback = 0) {
    for (std::size_t i = 0; i < choices.size(); ++i)
        if (choices[i].key == key) return int(i);
    return fallback;
}
void combo(const char* label, std::span<const Choice> choices, int& index) {
    ui::label(label);
    ImGui::PushID(label);
    if (ui::beginCombo("##escolha",choices[index].label)) {
        for (std::size_t i = 0; i < choices.size(); ++i) {
            if (ImGui::Selectable(choices[i].label,index == int(i))) index = int(i);
            if (index == int(i)) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    ImGui::PopID();
}
int dominantAxis(Point a, Point b) { return std::abs(b.x-a.x) >= std::abs(b.y-a.y) ? 0 : 1; }
int varying(Point a, Point b) { return a.x == b.x ? 1 : 0; }
Point atAxis(int axis, double u, double normal) {
    return axis == 0 ? Point{u,normal} : Point{normal,u};
}
Point project(Point p, Point a, Point b) {
    const int axis = varying(a,b);
    return atAxis(axis,std::clamp(p[axis],a[axis],b[axis]),a[1-axis]);
}
Json rectangle(Point a, Point b) { return Json::array({a.x,a.y,b.x,b.y}); }
Json focus(Point p, int floor) { return {{"op","focus"},{"x",p.x},{"z",p.y},{"floor",floor}}; }

void floorLabel(char (&buffer)[40], int floor, bool fresh = false) {
    if (!floor) std::snprintf(buffer,sizeof(buffer),"Térreo");
    else std::snprintf(buffer,sizeof(buffer),"%dº pavimento%s",floor,fresh ? " (novo)" : "");
}
} // namespace

struct FloorPlan::Canvas : mapview::Canvas {
    void stairs(Point a, Point b, ImU32 color, bool upper) const {
        rect(a,b,color,1.4f);
        const int treads = std::clamp(int((b.y-a.y)*scale/8.),1,18);
        for (int i = 1; i < treads; ++i) {
            const double z = a.y+(b.y-a.y)*i/treads;
            if (upper) dashed({a.x,z},{b.x,z},color);
            else line({a.x,z},{b.x,z},color);
        }
        const double x = (a.x+b.x)*.5, length = b.y-a.y;
        const Point end{x,a.y+length*.82};
        const double wing = std::min((b.x-a.x)*.24,length*.15);
        line({x,a.y+length*.18},end,color,1.8f);
        line(end,{x-wing,end.y-wing},color,1.8f);
        line(end,{x+wing,end.y-wing},color,1.8f);
    }
    void mark(Point p, double radius, ImU32 color, bool solid) const {
        const auto px = pixel(p);
        const float r = std::max(3.f,float(radius*scale));
        if (solid) list.AddCircleFilled(px,r,IM_COL32(255,150,117,40));
        list.AddCircle(px,r,color,0,solid ? 2.f : 1.f);
        list.AddCircleFilled(px,2.5f,color);
    }
};

bool FloorPlan::cancelInteraction() {
    if (gesture != Gesture::None) { gesture = Gesture::None; return true; }
    if (tool == Tool::Select) return false;
    tool = Tool::Select;
    hit.target.clear();
    return true;
}

void FloorPlan::describe(const Json& sheet) {
    elements.clear();
    highest = 0;
    const auto& rooms = field(sheet,"rooms");
    const auto& stairs = field(sheet,"stairs");
    const auto& walls = field(sheet,"walls");
    const auto& members = field(sheet,"members");
    elements.reserve(rooms.size()+stairs.size()+walls.size()+members.size());
    const auto append = [&](const Json& rows, Kind kind, bool rect) {
        for (const auto& row : rows) {
            const auto id = text(field(row,"id"));
            const auto& a = field(row,rect ? "rect" : "a");
            const auto& b = rect ? a : field(row,"b");
            if (id.empty() || !a.is_array() || a.size() != (rect ? 4u : 2u) || !b.is_array() || b.size() != (rect ? 4u : 2u)) continue;
            const int floor = int(number(row,"floor"));
            if (kind == Kind::Room) highest = std::max(highest,floor);
            elements.push_back({&row,id,{a[0].get<double>(),a[1].get<double>()},
                {b[rect ? 2 : 0].get<double>(),b[rect ? 3 : 1].get<double>()},floor,
                kind == Kind::Beam && text(field(row,"kind")) == "pillar" ? Kind::Pillar : kind,
                kind == Kind::Wall ? number(row,"thickness") : 0.});
        }
    };
    append(rooms,Kind::Room,true);
    append(stairs,Kind::Stairs,true);
    append(walls,Kind::Wall,false);
    append(members,Kind::Beam,false);
    if (!elements.empty()) {
        const auto id = elements.front().id;
        const auto prefix = id.substr(0,id.find('/'));
        if (house != prefix) {
            house = prefix;
            tool = Tool::Select;
            chooseFloor(0);
        }
    }
    if (floor > std::min(highest+1,topFloor)) chooseFloor(highest);
}

void FloorPlan::chooseFloor(int level) {
    floor = level;
    hit.target.clear();
    if (tool == Tool::Opening) tool = Tool::Select;
    gesture = Gesture::None;
    if ((floor > highest && tool != Tool::Room) || (floor == topFloor && tool == Tool::Stairs)) tool = Tool::Select;
    fit = true;
}

const FloorPlan::Element* FloorPlan::find(std::string_view id) const {
    if (id.empty()) return nullptr;
    for (const auto& e : elements) if (e.id == id) return &e;
    return nullptr;
}

const FloorPlan::Element* FloorPlan::target(std::string_view id) const {
    if (const auto* e = find(id)) return e;
    if (id.ends_with("/floor") || id.ends_with("/ceiling")) return find(id.substr(0,id.rfind('/')));
    return nullptr;
}

const FloorPlan::Element* FloorPlan::pick(Point p, bool impact, const Element* ignored) const {
    const Element* best = nullptr;
    int rank = 0;
    double error = std::numeric_limits<double>::infinity();
    for (const auto& e : elements) {
        if (e.floor != floor || &e == ignored) continue;
        int priority;
        double d = 0.;
        if (e.kind == Kind::Room || e.kind == Kind::Stairs) {
            if (impact && e.kind == Kind::Stairs) continue;
            if (!contains(p,e.a,e.b)) continue;
            priority = e.kind == Kind::Room ? 1 : 2;
        } else {
            if (impact && (e.kind != Kind::Wall || text(field(*e.row,"opening")) == "open")) continue;
            d = distance(p,project(p,e.a,e.b));
            const double radius = e.kind == Kind::Pillar ? .13 : e.thickness*.5;
            if (d > std::max(6./scale,radius)) continue;
            priority = e.kind == Kind::Pillar ? 5 : e.kind == Kind::Beam ? 4 : 3;
        }
        if (priority > rank || (priority == rank && d < error)) {
            best = &e;
            rank = priority;
            error = d;
        }
    }
    return best;
}

// Mesma regra de scene/stretch.py: mover um lado só abriria um vão ou uma sobreposição.
std::vector<FloorPlan::Side> FloorPlan::sides(const Element& wall) const {
    constexpr std::string_view mark = "/wall/", names[]{"west","north","east","south"};
    std::vector<Side> result;
    const auto at = wall.id.find(mark);
    if (wall.kind != Kind::Wall || at == std::string_view::npos) return result;
    const auto path = wall.id.substr(at+mark.size());
    const auto cut = path.find('/');
    if (cut == std::string_view::npos) return result;
    const auto side = path.substr(cut+1,path.find('/',cut+1)-cut-1);
    const auto* room = find(house+"/room/"+std::string(path.substr(0,cut)));
    const auto* name = std::ranges::find(names,side);
    if (!room || name == std::end(names)) return result;
    result.push_back({room,int(name-names)});
    const auto line = [](const Element& e, int index) { return (index < 2 ? e.a : e.b)[index%2]; };
    for (std::size_t i = 0; i < result.size(); ++i) {
        const auto [from,index] = result[i];
        const int other = (index+2)%4, along = 1-index%2;
        for (const auto& e : elements) {
            if (e.kind != Kind::Room || e.floor != from->floor || std::abs(line(e,other)-line(*from,index)) > 1e-6 ||
                std::min(e.b[along],from->b[along])-std::max(e.a[along],from->a[along]) <= 1e-6 ||
                std::ranges::any_of(result,[&](const Side& s) { return s.room == &e && s.index == other; })) continue;
            result.push_back({&e,other});
        }
    }
    return result;
}

void FloorPlan::grab(const Element& e, Point p) {
    anchor = p;
    moveA = e.a;
    moveB = e.b;
    gesture = Gesture::Press;
    pullA = pullB = {1,1};
    if (!deform || e.kind == Kind::Pillar) return;
    pullA = pullB = {0,0};
    if (e.kind == Kind::Stairs) {
        const double gaps[]{p.x-e.a.x,p.y-e.a.y,e.b.x-p.x,e.b.y-p.y};
        const int side = int(std::ranges::min_element(gaps)-gaps);
        (side < 2 ? pullA : pullB)[side%2] = 1;
        return;
    }
    const int axis = varying(e.a,e.b);
    if (!sides(e).empty()) pullA[1-axis] = pullB[1-axis] = 1;
    else (distance(p,e.a) < distance(p,e.b) ? pullA : pullB)[axis] = 1;
}

FloorPlan::Point FloorPlan::snap(Point p, bool guides, const Element* ignored) const {
    if (!snapping) return p;
    Point result = snapped(p);
    if (!guides) return result;
    const double radius = 9./scale;
    Point nearest{radius,radius};
    for (const auto& e : elements) {
        if (&e == ignored || (e.floor != floor && (e.kind != Kind::Room || e.floor != floor-1))) continue;
        for (int axis = 0; axis < 2; ++axis) {
            const int normal = 1-axis;
            if (p[normal] < e.a[normal]-radius || p[normal] > e.b[normal]+radius) continue;
            for (double edge : {e.a[axis],e.b[axis]}) {
                const double gap = std::abs(p[axis]-edge);
                if (gap < nearest[axis]) {
                    nearest[axis] = gap;
                    result[axis] = edge;
                }
            }
        }
    }
    return result;
}

void FloorPlan::toolbar() {
    // 0 e 1: escolher e arrastar; 2 a 7: demais ferramentas; 8: enquadrar; 9 a 11: o que o quadro mostra.
    constexpr const char* labels[]{ICON_MOUSE_POINTER_2 "  Deformar",ICON_MOVE "  Mover",ICON_SQUARE "  Cômodo",ICON_MINUS "  Parede",
        ICON_COLUMNS_3 "  Pilar",ICON_RULER "  Viga",ICON_LIST "  Escada",ICON_HAMMER "  Teste de dano",ICON_SCAN "  Enquadrar",
        ICON_MAGNET "  Encaixe",ICON_LINK "  Apoios",ICON_BOX "  Prévia 3D"};
    constexpr int count = int(std::size(labels));
    const float gap = ui::px(2);
    const auto item = [&](int i) {
        if (i < 8) {
            const Tool own = i < 2 ? Tool::Select : Tool(i-1);
            const bool active = i < 2 ? (tool == Tool::Select || tool == Tool::Opening) && deform == (i == 0) : tool == own;
            const bool blocked = (floor > highest && i >= 2 && own != Tool::Room) || (floor == topFloor && own == Tool::Stairs);
            ImGui::BeginDisabled(blocked);
            if (ui::choice(labels[i],active)) {
                gesture = Gesture::None;
                tool = own;
                if (i < 2) deform = i == 0;
            }
            ImGui::EndDisabled();
            if (i < 2) ImGui::SetItemTooltip("%s",i ? "Arrastar leva a peça inteira. O cômodo não muda." :
                "Arrastar uma parede aumenta ou diminui o cômodo.\nEscadas, vigas e paredes soltas mudam pela ponta mais perto.");
        } else if (i == 8) {
            if (ui::choice(labels[i])) {
                gesture = Gesture::None;
                fit = true;
            }
        } else {
            bool& value = i == 9 ? snapping : i == 10 ? showSupports : showPreview;
            if (ui::choice(labels[i],value)) value = !value;
            ImGui::SetItemTooltip("%s",i == 9 ? "Grade de 0,25 m e alinhamento aos eixos existentes." :
                i == 10 ? "Liga a peça escolhida ao que a sustenta." : "A cena ao lado da planta.");
        }
    };
    // Itens que não cabem na linha vão para o menu "Mais", sempre com uma linha só.
    constexpr const char* more = ICON_ELLIPSIS "##mais";
    float full = -gap;
    for (const char* label : labels) full += ui::buttonWidth(label)+gap;
    const float available = ImGui::GetContentRegionAvail().x;
    const float limit = full <= available ? available : available-ui::buttonWidth(more)-gap;
    int inlined = 0;
    for (float used = -gap; inlined < count; ++inlined) {
        used += gap+ui::buttonWidth(labels[inlined]);
        if (used > limit) break;
    }
    for (int i = 0; i < inlined; ++i) {
        if (i) ImGui::SameLine(0,gap);
        item(i);
    }
    if (inlined < count) {
        ImGui::SameLine(0,gap);
        if (ui::choice(more)) ImGui::OpenPopup("##planta_mais");
        ImGui::SetItemTooltip("Mais ferramentas");
        if (ImGui::BeginPopup("##planta_mais")) {
            for (int i = inlined; i < count; ++i) item(i);
            ImGui::EndPopup();
        }
    }
}

void FloorPlan::syncInspector(const Element* chosen) {
    if (!chosen) return;
    const bool reset = inspected != chosen->id;
    if (reset) inspected = chosen->id;
    const auto& row = *chosen->row;
    if (chosen->kind == Kind::Wall) {
        wall.sync({choice(cores,text(field(row,"core"))),flag(row,"bearing"),chosen->thickness,number(row,"height")},reset);
        const auto a = chosen->a, b = chosen->b;
        const int axis = varying(a,b);
        position.sync({axis,a[axis],b[axis],a[1-axis]},reset);
        const int kind = choice(openings,text(field(row,"opening")));
        opening.sync({kind,kind ? number(row,"center") : (a[axis]+b[axis])*.5,
            kind ? number(row,"width") : .90,flag(row,"reverse")},reset);
    } else if (chosen->kind == Kind::Room) {
        slab.sync({choice(cores,text(field(row,"floorCore")),1),choice(cores,text(field(row,"ceilingCore")),1),
            choice(finishes,text(field(row,"flooring"))),choice(finishes,text(field(row,"ceiling")),1)},reset);
    }
}

FloorPlan::Json FloorPlan::drawShape(Point a, Point b) const {
    if (!finite(a) || !finite(b)) return {};
    if (tool == Tool::Pillar) return {{"op","pillar"},{"floor",floor},{"a",coordinates(a)},{"b",coordinates(a)},{"core",cores[memberCore].key}};
    const Point lo = minPoint(a,b), hi = maxPoint(a,b);
    const Point size = hi-lo;
    switch (tool) {
    case Tool::Room: {
        const std::string_view name{roomName.data()};
        if (size.x < minRoom || size.y < minRoom || name.find_first_not_of(" \t\r\n") == std::string_view::npos) return {};
        return {{"op","room"},{"floor",floor},{"rect",rectangle(lo,hi)},{"name",name}};
    }
    case Tool::Stairs:
        if (size.x < minRoom || size.y < minStairs) return {};
        return {{"op","stairs"},{"floor",floor},{"rect",rectangle(lo,hi)}};
    case Tool::Wall:
    case Tool::Beam: {
        if (distance(a,b) < minSegment || (a.x != b.x && a.y != b.y)) return {};
        const bool isWall = tool == Tool::Wall;
        if (isWall && !(minThickness <= newWall.thickness && newWall.thickness <= maxThickness &&
                        minHeight <= newWall.height && newWall.height <= maxHeight)) return {};
        Json action{{"op",isWall ? "wall" : "beam"},{"floor",floor},{"a",coordinates(lo)},{"b",coordinates(hi)},
                    {"core",cores[isWall ? newWall.core : memberCore].key}};
        if (isWall) {
            action["bearing"] = newWall.bearing;
            action["thickness"] = newWall.thickness;
            action["height"] = newWall.height;
        }
        return action;
    }
    default: return {};
    }
}

// Cotas do contorno do pavimento: os cômodos da frente e da direita, e a medida inteira do outro lado.
void FloorPlan::outerSizes(const Canvas& map) const {
    Point low{std::numeric_limits<double>::infinity()}, high{-std::numeric_limits<double>::infinity()};
    const auto here = [&](const Element& e) { return e.floor == floor && e.kind == Kind::Room; };
    for (const auto& e : elements) if (here(e)) { low = minPoint(low,e.a); high = maxPoint(high,e.b); }
    if (!finite(low)) return;
    auto& list = map.list;
    auto& font = *ui::type.mono;
    const ImU32 trace = ImGui::GetColorU32(skin::outline), written = ImGui::GetColorU32(skin::soft);
    const float away = ui::px(28), tick = ui::px(4);
    const auto chain = [&](std::vector<double>& cuts, int axis, double line, float side) {
        std::ranges::sort(cuts);
        cuts.erase(std::unique(cuts.begin(),cuts.end(),[](double a, double b) { return b-a < .01; }),cuts.end());
        ImVec2 last{};
        for (std::size_t i = 0; i < cuts.size(); ++i) {
            auto at = map.pixel(atAxis(axis,cuts[i],line));
            (axis ? at.x : at.y) += side*away;
            list.AddLine({at.x-tick,at.y+tick},{at.x+tick,at.y-tick},written);
            if (i) {
                list.AddLine(last,at,trace);
                const auto size = meters(cuts[i]-cuts[i-1]);
                const ImVec2 box = font.CalcTextSizeA(font.FontSize,FLT_MAX,0,size.c_str());
                const ImVec2 middle{(last.x+at.x)*.5f,(last.y+at.y)*.5f};
                if ((axis ? at.y-last.y-box.y : at.x-last.x-box.x) > ui::px(6)) {
                    const ImVec2 corner = axis ? ImVec2{side > 0 ? middle.x+ui::px(7) : middle.x-ui::px(7)-box.x,middle.y-box.y*.5f} :
                        ImVec2{middle.x-box.x*.5f,side > 0 ? middle.y+ui::px(4) : middle.y-ui::px(4)-box.y};
                    list.AddText(&font,font.FontSize,corner,written,size.c_str());
                }
            }
            last = at;
        }
    };
    for (int axis = 0; axis < 2; ++axis) {
        std::vector<double> cuts, whole{low[axis],high[axis]};
        const int normal = 1-axis; // Em cima, a fileira do norte; à direita, a do leste.
        for (const auto& e : elements) {
            if (!here(e) || std::abs(axis ? e.b[normal]-high[normal] : e.a[normal]-low[normal]) > .3) continue;
            cuts.push_back(e.a[axis]);
            cuts.push_back(e.b[axis]);
        }
        chain(cuts,axis,axis ? high[normal] : low[normal],axis ? 1.f : -1.f);
        chain(whole,axis,axis ? low[normal] : high[normal],axis ? -1.f : 1.f);
    }
}

void FloorPlan::canvas(const Canvas& map, const Json& damage, const Element* chosen, std::string& element, Json& action) {
    auto& list = map.list;
    const ImVec2 size{map.hi.x-map.lo.x,map.hi.y-map.lo.y};
    if (fit || (autoFit && gesture == Gesture::None && (size.x != fittedSize.x || size.y != fittedSize.y))) {
        Point a{std::numeric_limits<double>::infinity()}, b{-std::numeric_limits<double>::infinity()};
        for (const auto& e : elements) if (e.floor == floor || (floor > highest && e.floor == floor-1)) {
            a = minPoint(a,e.a);
            b = maxPoint(b,e.b);
        }
        if (!finite(a)) { a = {-5,-5}; b = {5,5}; }
        const float margin = std::max(ui::px(140),std::min(size.x,size.y)*.26f);
        map.frame(a,b,8.,ui::px(48),margin);
        fittedSize = size;
        autoFit = true;
        fit = false;
    }
    const auto& io = ImGui::GetIO();
    const bool hovered = ImGui::IsItemHovered();
    const bool left = ImGui::IsMouseDown(ImGuiMouseButton_Left);
    const bool middle = ImGui::IsMouseDown(ImGuiMouseButton_Middle);
    const bool cancelled = (hovered || gesture != Gesture::None) && ImGui::IsMouseClicked(ImGuiMouseButton_Right);
    if (cancelled || (gesture != Gesture::None && !ImGui::IsMousePosValid())) cancelInteraction();
    if (!cancelled && gesture == Gesture::None && hovered && !left && ImGui::IsMouseClicked(ImGuiMouseButton_Middle)) {
        panStart = map.world(io.MousePos);
        autoFit = false;
        gesture = Gesture::Pan;
    }
    if (gesture == Gesture::Pan) {
        if (middle) center += panStart-map.world(io.MousePos);
        else gesture = Gesture::None;
    } else if (hovered && !left && gesture == Gesture::None && io.MouseWheel != 0.f) {
        autoFit = false;
        map.zoom(io,8.,480.);
    }

    const Point p = map.world(io.MousePos);
    const bool probing = !cancelled && hovered && gesture == Gesture::None && !middle;
    const Element* under = probing && (tool == Tool::Select || tool == Tool::Hit)
        ? pick(p,tool == Tool::Hit,tool == Tool::Select && io.KeyAlt ? chosen : nullptr) : nullptr;
    const auto stairVoid = [&](Point point) {
        for (const auto& e : elements)
            if (e.kind == Kind::Stairs && e.floor == floor-1 && contains(point,e.a,e.b)) return true;
        return false;
    };
    if (tool == Tool::Hit && under && under->kind == Kind::Room && stairVoid(p)) under = nullptr;
    const bool hasShape = tool >= Tool::Room && tool <= Tool::Stairs;
    const Point hoverPoint = hasShape && probing ? snap(p,true) : p;
    const bool start = probing && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    if (start) {
        if (tool == Tool::Select) {
            // As paredes que cercam a escada seguem o lance: deformar pela borda estica o lance.
            if (deform && under && under->kind == Kind::Wall && under->id.starts_with(house+"/stairs/"))
                if (const auto* flight = find(house+"/stairs")) under = flight;
            // A peça sob o cursor já entra em arraste: sem andar, o solto só mantém a escolha.
            element = under ? std::string(under->id) : std::string{};
            chosen = under;
            syncInspector(chosen);
            if (under && under->kind != Kind::Room) grab(*under,p);
            if (chosen && !io.KeyAlt && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) action = focus((chosen->a+chosen->b)*.5,floor);
        } else if (tool == Tool::Hit) {
            if (under) {
                hit.target = under->id;
                hit.point = under->kind == Kind::Wall ? project(p,under->a,under->b) : p;
                if (under->kind == Kind::Wall) {
                    const int n = 1-varying(under->a,under->b);
                    if (p[n] != under->a[n]) hit.side = p[n] < under->a[n] ? -1 : 1;
                }
            } else hit.target.clear();
        } else if (tool == Tool::Opening && chosen && distance(p,project(p,chosen->a,chosen->b)) <= std::max(8./scale,chosen->thickness*.5)) {
            const int axis = varying(chosen->a,chosen->b);
            opening.value.center = project(snap(p,false),chosen->a,chosen->b)[axis];
            tool = Tool::Select;
        } else if (hasShape) {
            anchor = hoverPoint;
            gesture = Gesture::Draw;
        }
    }

    // Pressionar a peça escolhida vira arraste só depois do limiar do ImGui; soltar sem mover cancela.
    if (gesture == Gesture::Press) {
        if (!left) gesture = Gesture::None;
        else if (ImGui::IsMouseDragging(ImGuiMouseButton_Left)) gesture = Gesture::Move;
    }
    const bool moving = gesture == Gesture::Move;
    const bool drawing = gesture == Gesture::Draw || moving;
    Point tip{}, previewA{}, previewB{};
    if (drawing && (hovered || left)) {
        const ImVec2 px{std::clamp(io.MousePos.x,map.lo.x,map.hi.x),std::clamp(io.MousePos.y,map.lo.y,map.hi.y)};
        const Point cursor = map.world(px);
        if (moving) {
            const Point delta = cursor-anchor;
            Point shift{};
            for (int axis = 0; axis < 2; ++axis) {
                // Um só extremo fixa o deslocamento em cada eixo; a linha continua exata.
                double error = std::numeric_limits<double>::infinity();
                for (const auto& [from,pull] : {std::pair{moveA,pullA},std::pair{moveB,pullB}}) {
                    if (pull[axis] == 0.) continue;
                    const double free = from[axis]+delta[axis], held = snap(from+delta*pull,true,chosen)[axis];
                    if (std::abs(held-free) >= error) continue;
                    error = std::abs(held-free);
                    shift[axis] = held-from[axis];
                }
            }
            previewA = moveA+shift*pullA;
            previewB = moveB+shift*pullB;
            tip = pullA == Point{} ? previewB : previewA;
        } else {
            tip = tool == Tool::Pillar ? anchor : snap(cursor,true);
            if (tool == Tool::Wall || tool == Tool::Beam) {
                const int normal = 1-dominantAxis(anchor,cursor);
                tip[normal] = anchor[normal];
            }
            previewA = minPoint(anchor,tip);
            previewB = maxPoint(anchor,tip);
        }
    }
    if (drawing && !left) {
        gesture = Gesture::None;
        if (hovered && ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
            if (moving && chosen) {
                const auto drag = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left);
                const bool changed = (drag.x != 0.f || drag.y != 0.f) && chosen->a == moveA && chosen->b == moveB &&
                    finite(previewA) && finite(previewB) && (previewA != moveA || previewB != moveB);
                const Point size = previewB-previewA;
                const int axis = varying(moveA,moveB);
                if (!changed) {}
                else if (chosen->kind == Kind::Stairs) {
                    if (size.x >= minRoom && size.y >= minStairs)
                        action = {{"op","stairs"},{"floor",floor},{"rect",rectangle(previewA,previewB)}};
                } else if (deform && !sides(*chosen).empty())
                    action = {{"op","stretch"},{"id",chosen->id},{"line",previewA[1-axis]}};
                else if (chosen->kind == Kind::Pillar || size[axis] >= minSegment)
                    action = {{"op","move"},{"id",chosen->id},{"a",coordinates(previewA)},{"b",coordinates(previewB)}};
            } else if (hasShape) action = drawShape(previewA,previewB);
        }
    }

    list.PushClipRect(map.lo,map.hi,true);
    const double spacing = map.backdrop();

    for (const auto& e : elements) {
        const bool below = e.floor == floor-1;
        if (e.floor != floor && !(below && (e.kind == Kind::Stairs || (floor > highest && e.kind == Kind::Room)))) continue;
        if (below && e.kind == Kind::Room) { map.rect(e.a,e.b,axes); continue; }
        const ImU32 color = &e == chosen ? selected : &e == under ? ink : outline;
        const auto a = map.pixel(e.a), b = map.pixel(e.b);
        switch (e.kind) {
        case Kind::Room: {
            map.fill(e.a,e.b,&e == chosen ? IM_COL32(36,136,119,120) : IM_COL32(38,44,49,200));
            map.rect(e.a,e.b,color);
            const auto name = text(field(*e.row,"name"));
            const float high = ImGui::GetFontSize();
            if (name.empty() || b.x-a.x < 30.f || b.y-a.y < high+10) break;
            const std::string size = meters((e.b.x-e.a.x)*(e.b.y-e.a.y),1," m²");
            const float wide = ui::type.bold->CalcTextSizeA(high,FLT_MAX,0,name.data(),name.data()+name.size()).x;
            const bool both = b.y-a.y > 2*high+ui::px(16);
            const float x = (a.x+b.x)*.5f, y = (a.y+b.y)*.5f-(both ? high+ui::px(1) : high*.5f);
            list.PushClipRect({a.x+5,a.y+4},{b.x-5,b.y-4},true);
            list.AddText(ui::type.bold,high,{std::max(a.x+ui::px(8),x-wide*.5f),y},&e == chosen ? selected : IM_COL32(228,233,235,255),
                         name.data(),name.data()+name.size());
            if (both) list.AddText({std::max(a.x+ui::px(8),x-ImGui::CalcTextSize(size.c_str()).x*.5f),y+high+ui::px(3)},
                                   ImGui::GetColorU32(skin::dim),size.c_str());
            list.PopClipRect();
            break;
        }
        case Kind::Stairs:
            if (below) map.fill(e.a,e.b,mapBg);
            map.stairs(e.a,e.b,below ? axes : color,below);
            break;
        case Kind::Pillar:
            list.AddRectFilled({a.x-4,a.y-4},{a.x+4,a.y+4},&e == chosen || &e == under ? color : support);
            break;
        case Kind::Beam:
            dash(list,a,b,&e == chosen || &e == under ? color : support,2);
            break;
        case Kind::Wall: {
            const auto& row = *e.row;
            const int kind = choice(openings,text(field(row,"opening")));
            const bool bearing = flag(row,"bearing");
            const float width = std::max(bearing ? 3.f : 1.5f,float(e.thickness*scale));
            const ImU32 wallColor = &e == chosen || &e == under ? color : bearing ? ink : outline;
            if (kind == 4) dash(list,a,b,wallColor,1.f);
            else if (kind == 0) list.AddLine(a,b,wallColor,width);
            else {
                const int axis = varying(e.a,e.b);
                const double normal = e.a[1-axis], c = number(row,"center"), r = number(row,"width")*.5;
                const auto left = atAxis(axis,std::clamp(c-r,e.a[axis],e.b[axis]),normal);
                const auto right = atAxis(axis,std::clamp(c+r,e.a[axis],e.b[axis]),normal);
                map.line(e.a,left,wallColor,width);
                map.line(right,e.b,wallColor,width);
                if (kind == 2) map.line(left,right,support,2.f);
                else if (kind == 3) map.dashed(left,right,wallColor);
                else {
                    const bool reverse = flag(row,"reverse");
                    const auto hinge = reverse ? right : left;
                    const double length = right[axis]-left[axis];
                    const auto open = atAxis(axis,hinge[axis],normal+(reverse ? -length : length));
                    // A folha aberta e o arco que ela percorre.
                    const auto pin = map.pixel(hinge), leaf = map.pixel(open), shut = map.pixel(reverse ? left : right);
                    const float from = std::atan2(shut.y-pin.y,shut.x-pin.x), turn = std::remainder(
                        std::atan2(leaf.y-pin.y,leaf.x-pin.x)-from,2*float(M_PI));
                    list.PathArcTo(pin,float(length*scale),from,from+turn);
                    list.PathLineTo(pin);
                    list.PathStroke(&e == chosen || &e == under ? color : support,0,1.5f);
                }
            }
            break;
        }
        }
    }

    outerSizes(map);

    if (showSupports && chosen) {
        const Point from = (chosen->a+chosen->b)*.5;
        const auto links = [&](const char* key) {
            for (const auto& id : field(*chosen->row,key)) {
                const auto* parent = target(text(id));
                if (!parent || parent == chosen || parent->floor != floor) continue;
                const Point to = (parent->a+parent->b)*.5;
                map.dashed(from,to,support,1.5f);
                list.AddCircleFilled(map.pixel(to),3.f,support);
            }
        };
        links("supports");
        links("ceilingSupports");
    }
    for (const auto& id : field(damage,"unsupported")) {
        const auto* lost = target(text(id));
        if (!lost || lost->floor != floor) continue;
        if (lost->kind == Kind::Room || lost->kind == Kind::Stairs) {
            const auto a = map.pixel(lost->a), b = map.pixel(lost->b);
            const ImVec2 c{b.x,a.y}, d{a.x,b.y};
            dash(list,a,c,damageColor); dash(list,c,b,damageColor);
            dash(list,b,d,damageColor); dash(list,d,a,damageColor);
        } else if (lost->kind == Kind::Pillar) map.mark(lost->a,.15,damageColor,false);
        else map.dashed(lost->a,lost->b,damageColor,3.f);
    }
    for (const auto& entry : field(damage,"hits")) {
        const auto* struck = target(text(field(entry,"id")));
        if (struck && struck->floor == floor) map.mark({number(entry,"x"),number(entry,"z")},number(entry,"radius"),damageColor,true);
    }

    const auto* aimed = tool == Tool::Hit ? find(hit.target) : nullptr;
    if (aimed) {
        if ((aimed->kind == Kind::Room && (!contains(hit.point,aimed->a,aimed->b) || stairVoid(hit.point))) ||
            (aimed->kind == Kind::Wall && (distance(hit.point,project(hit.point,aimed->a,aimed->b)) > 1e-6 || text(field(*aimed->row,"opening")) == "open"))) {
            hit.target.clear();
            aimed = nullptr;
        }
    }
    if (aimed) {
        map.mark(hit.point,hit.radius,selected,false);
        if (aimed->kind == Kind::Wall) {
            Point side = hit.point;
            side[1-varying(aimed->a,aimed->b)] += hit.side*(hit.radius+.12);
            map.line(hit.point,side,selected,1.5f);
            list.AddCircleFilled(map.pixel(side),3.f,selected);
        }
    }
    if (tool == Tool::Hit && under && (aimed != under || distance(hit.point,p) > 5./scale))
        map.mark(under->kind == Kind::Wall ? project(p,under->a,under->b) : p,hit.radius,damageColor,false);

    if (chosen && tool == Tool::Select && action.is_null()) {
        if (chosen->kind == Kind::Wall && position.changed()) {
            const auto& next = position.value;
            if (std::isfinite(next.line) && std::isfinite(next.start) && std::isfinite(next.end)) {
                const Point a = atAxis(next.axis,next.start,next.line), b = atAxis(next.axis,next.end,next.line);
                map.dashed(a,b,selected,2.f);
                map.measure(a,b,selected);
            }
        } else if (chosen->kind == Kind::Room || chosen->kind == Kind::Stairs) map.dimensions(chosen->a,chosen->b,selected);
        else if (chosen->kind != Kind::Pillar) map.measure(chosen->a,chosen->b,selected);
    }
    if (chosen && chosen->kind == Kind::Wall && (tool == Tool::Opening || (tool == Tool::Select && opening.changed()))) {
        const auto& gap = opening.value;
        const int axis = varying(chosen->a,chosen->b);
        const double normal = chosen->a[1-axis];
        const double c = tool == Tool::Opening && hovered ? snap(p,false)[axis] : gap.center;
        if (std::isfinite(c) && std::isfinite(gap.width)) {
            const auto point = [&](double u) { return atAxis(axis,std::clamp(u,chosen->a[axis],chosen->b[axis]),normal); };
            const auto a = gap.kind == 4 ? chosen->a : point(c-gap.width*.5), b = gap.kind == 4 ? chosen->b : point(c+gap.width*.5);
            if (gap.kind == 0) map.mark(point(c),.02,selected,false);
            else { map.dashed(a,b,selected,3.f); map.measure(a,b,selected); }
        }
    }
    if (drawing && left) {
        const auto box = [&](Point a, Point b, bool stairs) {
            const bool fits = b.x-a.x >= minRoom && b.y-a.y >= (stairs ? minStairs : minRoom);
            const ImU32 color = fits ? selected : damageColor;
            map.fill(a,b,IM_COL32(120,245,203,38));
            if (stairs) map.stairs(a,b,color,false);
            else map.rect(a,b,color,2.f);
            map.dimensions(a,b,color);
        };
        const auto edges = moving && deform && chosen ? sides(*chosen) : std::vector<Side>{};
        if (!edges.empty()) {
            const int normal = edges.front().index%2;
            for (const auto& [room,index] : edges) {
                Point a = room->a, b = room->b;
                (index < 2 ? a : b)[normal] = previewA[normal];
                box(a,b,false);
            }
        } else if (tool == Tool::Room || tool == Tool::Stairs) box(previewA,previewB,tool == Tool::Stairs);
        else if (moving && chosen && chosen->kind == Kind::Stairs) box(previewA,previewB,true);
        else if (tool == Tool::Pillar || (moving && chosen && chosen->kind == Kind::Pillar)) map.mark(tip,.13,selected,false);
        else {
            map.line(previewA,previewB,selected,2.5f);
            map.measure(previewA,previewB,selected);
        }
    }
    if (snapping && ((hasShape && probing) || (drawing && left))) {
        const auto m = map.pixel(drawing ? tip : hoverPoint);
        list.AddLine({m.x-6,m.y},{m.x+6,m.y},support,1.5f);
        list.AddLine({m.x,m.y-6},{m.x,m.y+6},support,1.5f);
    }
    const float inset = ui::px(10);
    char level[40];
    floorLabel(level,floor,floor > highest);
    ui::chip(list,{map.lo.x+inset,map.lo.y+inset},ICON_LAYERS,level);
    std::string place = "Grade "+meters(spacing)+" m";
    if (hovered || (drawing && left)) {
        const Point cursor = drawing && left ? tip : hoverPoint;
        place = "X "+meters(cursor.x)+"   Z "+meters(cursor.y)+"   ·   "+place;
    }
    ui::chip(list,{map.lo.x+inset,map.hi.y-inset-ImGui::GetFrameHeight()},snapping ? ICON_MAGNET : ICON_RULER,place.c_str());
    list.PopClipRect();
}

void FloorPlan::diagnose(const Json& damage, const Element* chosen, std::string& element) {
    const auto jump = [&](std::string_view id) {
        const auto* e = target(id);
        if (e) {
            if (e->floor != floor) chooseFloor(e->floor);
            element.assign(e->id.data(),e->id.size());
            tool = Tool::Select;
        }
    };
    const auto link = [&](std::string_view id, bool lost) {
        if (id.empty()) return;
        const bool combined = target(id) != nullptr;
        ImGui::PushID(id.data(),id.data()+id.size());
        if (lost) ImGui::PushStyleColor(ImGuiCol_Text,warning);
        if (combined && ImGui::SmallButton("Ver")) jump(id);
        if (combined) ImGui::SameLine();
        ImGui::TextWrapped("%.*s",int(id.size()),id.data());
        if (lost) ImGui::PopStyleColor();
        ImGui::PopID();
    };
    const auto& unsupported = field(damage,"unsupported");
    if (showSupports && chosen && chosen->kind != Kind::Stairs) {
        heading("Dependências estruturais");
        const auto links = [&](const char* key, const char* name) {
            const auto& list = field(*chosen->row,key);
            ImGui::PushID(key);
            ImGui::TextUnformatted(name);
            if (list.empty()) ImGui::TextDisabled("Sem apoios registrados");
            else for (const auto& entry : list) {
                const bool lost = std::find(unsupported.begin(),unsupported.end(),entry) != unsupported.end();
                link(text(entry),lost);
            }
            ImGui::PopID();
        };
        links("supports",chosen->kind == Kind::Room ? "Apoios do piso" : "Apoios da peça");
        if (chosen->kind == Kind::Room) links("ceilingSupports","Apoios do teto");
    }
    const auto& hits = field(damage,"hits");
    if (!hits.empty() || !unsupported.empty()) {
        heading("Diagnóstico · não é autoria");
        if (!unsupported.empty()) {
            ImGui::TextColored(warning,"Sem sustentação (%zu)",unsupported.size());
            for (const auto& id : unsupported) link(text(id),true);
        } else ImGui::TextDisabled("Nenhuma perda de sustentação");
        if (!hits.empty()) ImGui::Text("Impactos (%zu)",hits.size());
        int index = 0;
        for (const auto& entry : hits) {
            ImGui::PushID(index++);
            link(text(field(entry,"id")),false);
            const auto result = text(field(entry,"result"));
            ImGui::TextWrapped("PD %d · raio %.2f m · Y local %.2f m\n%.*s",int(number(entry,"pd")),number(entry,"radius"),number(entry,"height"),
                int(result.size()),result.empty() ? "" : result.data());
            ImGui::PopID();
        }
    }
}

void FloorPlan::inspector(const Json& damage, const Element* chosen, std::string& element, Json& action) {
    const auto properties = [](WallProperties& value) {
        combo("Núcleo",cores,value.core);
        meters("Espessura",value.thickness);
        meters("Altura",value.height);
        ui::checkbox("Portante",&value.bearing);
    };
    if (tool == Tool::Hit) {
        ui::headline(ICON_HAMMER,"Teste de dano");
        ImGui::TextWrapped("Clique em uma parede ou no piso para marcar o alvo. O teste não é gravado na planta.");
        const auto* aimed = find(hit.target);
        ImGui::Spacing();
        if (aimed) {
            ImGui::TextWrapped("%.*s%s",int(aimed->id.size()),aimed->id.data(),aimed->kind == Kind::Room ? "/floor" : "");
            ImGui::Text("X %.2f m   Z %.2f m",hit.point.x,hit.point.y);
        } else ImGui::TextDisabled("Nenhum alvo marcado");
        const bool wallTarget = aimed && aimed->kind == Kind::Wall;
        if (wallTarget) {
            const double limit = number(*aimed->row,"height");
            if (!std::isfinite(hit.height)) hit.height = 0.;
            hit.height = std::clamp(hit.height,0.,std::max(0.,limit));
            meters("Altura local",hit.height);
            if (!std::isfinite(hit.height)) hit.height = 0.;
            hit.height = std::clamp(hit.height,0.,std::max(0.,limit));
            const bool x = varying(aimed->a,aimed->b) == 1;
            if (ImGui::RadioButton(x ? "+X" : "+Z",hit.side > 0)) hit.side = 1;
            ImGui::SameLine();
            if (ImGui::RadioButton(x ? "-X" : "-Z",hit.side < 0)) hit.side = -1;
        } else if (aimed) ImGui::TextDisabled("Incidência de cima · altura 0 m");
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x*.62f);
        ImGui::SliderInt("PD",&hit.pd,1,5,"%d",ImGuiSliderFlags_AlwaysClamp);
        constexpr double min = .05, max = 1.5;
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x*.62f);
        ImGui::SliderScalar("Raio",ImGuiDataType_Double,&hit.radius,&min,&max,"%.2f m",ImGuiSliderFlags_AlwaysClamp);
        const bool valid = aimed && std::isfinite(hit.radius) && min <= hit.radius && hit.radius <= max;
        if (commit("Aplicar impacto",valid) && action.is_null()) {
            std::string id = hit.target;
            if (!wallTarget) id += "/floor";
            action = {{"op","hit"},{"id",id},{"x",hit.point.x},{"z",hit.point.y},{"height",wallTarget ? hit.height : 0.},
                      {"pd",hit.pd},{"radius",hit.radius},{"side",wallTarget ? hit.side : 1}};
        }
    } else if (tool >= Tool::Room && tool <= Tool::Stairs) {
        ui::title("Desenho");
        switch (tool) {
        case Tool::Room:
            ImGui::TextWrapped("Dê um nome e arraste entre cantos opostos do cômodo (mín. 0,65 m por lado).");
            ImGui::SetNextItemWidth(-1);
            ImGui::InputTextWithHint("##nome_comodo","Nome do cômodo",roomName.data(),roomName.size());
            break;
        case Tool::Wall:
            ImGui::TextWrapped("Defina a parede e arraste pelo menos 0,10 m no eixo X ou Z.");
            properties(newWall);
            if (!(minThickness <= newWall.thickness && newWall.thickness <= maxThickness &&
                  minHeight <= newWall.height && newWall.height <= maxHeight))
                ImGui::TextColored(warning,"Esp. 0,04 a 1 m · Alt. 0,15 a 3 m");
            break;
        case Tool::Pillar:
            ImGui::TextWrapped("Clique na planta para marcar o eixo do pilar.");
            combo("Núcleo",cores,memberCore);
            break;
        case Tool::Beam:
            ImGui::TextWrapped("Arraste pelo menos 0,10 m no eixo X ou Z para traçar a viga.");
            combo("Núcleo",cores,memberCore);
            break;
        case Tool::Stairs:
            ImGui::TextWrapped("Arraste a caixa do lance: mín. 0,65 m em X e 3 m em Z. Sobe em +Z para o próximo pavimento e substitui o lance existente.");
            break;
        default: break;
        }
        ImGui::TextWrapped("Roda: zoom. Botão do meio: mover a vista. Botão direito: cancelar.");
    } else if (chosen) {
        const char* name = nullptr;
        switch (chosen->kind) {
        case Kind::Room: name = "Cômodo"; break;
        case Kind::Wall: name = "Parede"; break;
        case Kind::Pillar: name = "Pilar"; break;
        case Kind::Beam: name = "Viga"; break;
        case Kind::Stairs: name = "Escada"; break;
        }
        ui::headline(ICON_PANELS_TOP_LEFT,nameOf(*chosen).c_str(),name);
        ImGui::TextDisabled("%.*s",int(chosen->id.size()),chosen->id.data());
        if (chosen->kind == Kind::Room || chosen->kind == Kind::Stairs) ImGui::Text("%.2f × %.2f m",chosen->b.x-chosen->a.x,chosen->b.y-chosen->a.y);
        else if (chosen->kind == Kind::Pillar) ImGui::Text("X %.2f m   Z %.2f m",chosen->a.x,chosen->a.y);
        else ImGui::Text("Comprimento: %.2f m",distance(chosen->a,chosen->b));
        if (ui::primary(ICON_BOX "  Ver em 3D",{-1,0}) && action.is_null()) action = focus((chosen->a+chosen->b)*.5,floor);
        if (commit("Remover da planta",true) && action.is_null()) action = {{"op","remove"},{"id",chosen->id}};
        if (chosen->kind == Kind::Room && ImGui::IsItemHovered()) ImGui::SetTooltip("Somente cômodos novos sem ativos podem ser removidos.");
        if (chosen->kind == Kind::Wall) {
            heading("Parede");
            properties(wall.value);
            const auto& prop = wall.value;
            const bool valid = wall.changed() && minThickness <= prop.thickness && prop.thickness <= maxThickness &&
                minHeight <= prop.height && prop.height <= maxHeight;
            if (commit("Aplicar propriedades",valid,"Espessura: 0,04 a 1 m. Altura: 0,15 a 3 m.") && action.is_null())
                action = {{"op","properties"},{"id",chosen->id},{"core",cores[prop.core].key},{"bearing",prop.bearing},
                          {"thickness",prop.thickness},{"height",prop.height}};
            heading("Posição no eixo");
            auto& pos = position.value;
            constexpr Choice axes[]{{"x","X"},{"z","Z"}};
            combo("Orientação",axes,pos.axis);
            meters(pos.axis == 0 ? "Início X" : "Início Z",pos.start);
            meters(pos.axis == 0 ? "Fim X" : "Fim Z",pos.end);
            meters(pos.axis == 0 ? "Linha Z" : "Linha X",pos.line);
            const bool validPosition = position.changed() && std::abs(pos.end-pos.start) >= minSegment &&
                std::isfinite(pos.start) && std::isfinite(pos.end) && std::isfinite(pos.line);
            if (commit("Aplicar posição",validPosition,"Use extremidades separadas por ao menos 0,10 m.") && action.is_null())
                action = {{"op","move"},{"id",chosen->id},{"a",coordinates(atAxis(pos.axis,std::min(pos.start,pos.end),pos.line))},
                          {"b",coordinates(atAxis(pos.axis,std::max(pos.start,pos.end),pos.line))}};
            ImGui::TextWrapped("%s",deform ? "Arraste a parede na planta para mudar o tamanho do cômodo. Botão direito cancela." :
                "Arraste a parede na planta para movê-la sem mudar o cômodo. Botão direito cancela.");
            heading("Abertura");
            auto& gap = opening.value;
            const int axis = varying(chosen->a,chosen->b);
            const double start = chosen->a[axis], end = chosen->b[axis];
            const int previous = gap.kind;
            combo("Tipo de vão",openings,gap.kind);
            const bool partial = gap.kind > 0 && gap.kind < 4;
            if (partial && (previous == 0 || previous == 4)) {
                gap.center = (start+end)*.5;
                gap.width = .90;
            }
            if (partial) {
                meters(axis == 0 ? "Centro X" : "Centro Z",gap.center);
                meters("Largura",gap.width);
                if (gap.kind == 1) ui::checkbox("Inverter porta",&gap.reverse);
                if (commit(tool == Tool::Opening ? "Cancelar marcação" : "Marcar centro na planta",true))
                    tool = tool == Tool::Opening ? Tool::Select : Tool::Opening;
                if (tool == Tool::Opening) ImGui::TextWrapped("Clique sobre o trecho para marcar o novo centro.");
            } else if (tool == Tool::Opening) tool = Tool::Select;
            const bool validOpening = opening.changed() && (!partial || (std::isfinite(gap.center) && std::isfinite(gap.width) &&
                gap.width >= minRoom && gap.center-gap.width*.5 >= start && gap.center+gap.width*.5 <= end));
            if (commit("Aplicar vão",validOpening,"Altere o tipo ou ajuste o vão aos limites da parede.") && action.is_null())
                action = {{"op","opening"},{"id",chosen->id},{"opening",openings[gap.kind].key},
                          {"center",partial ? gap.center : (start+end)*.5},{"width",partial ? gap.width : gap.kind == 4 ? end-start : 0.},
                          {"reverse",gap.kind == 1 && gap.reverse}};
        } else if (chosen->kind == Kind::Room) {
            heading("Lajes e acabamentos");
            combo("Núcleo do piso",cores,slab.value.floorCore);
            combo("Acab. do piso",finishes,slab.value.flooring);
            combo("Núcleo do teto",cores,slab.value.ceilingCore);
            combo("Acab. do teto",finishes,slab.value.ceiling);
            if (commit("Aplicar lajes",slab.changed()) && action.is_null())
                action = {{"op","slab"},{"id",chosen->id},{"floorCore",cores[slab.value.floorCore].key},
                    {"ceilingCore",cores[slab.value.ceilingCore].key},{"flooring",finishes[slab.value.flooring].key},
                    {"ceiling",finishes[slab.value.ceiling].key}};
        } else if (chosen->kind != Kind::Stairs) {
            ImGui::Text("Núcleo: %s",cores[choice(cores,text(field(*chosen->row,"core")))].label);
        }
    } else {
        ui::headline(ICON_PANELS_TOP_LEFT,"Planta da casa");
        ImGui::TextWrapped("Selecione um elemento na planta ou escolha uma ferramenta de desenho.");
        ImGui::TextWrapped("Em Deformar, arrastar uma parede muda o tamanho do cômodo; em Mover, só a parede anda.");
        if (floor > highest) ImGui::TextWrapped("Pavimento novo: desenhe o primeiro cômodo para criá-lo. O contorno inferior serve de referência.");
        ImGui::Spacing();
        ImGui::TextWrapped("Duplo clique: foco 3D. Alt + clique: selecionar sob a peça atual. Roda: zoom. Botão do meio: mover a vista.");
        ImGui::Spacing();
        ImGui::TextWrapped("Traço claro: parede portante. Traço cinza: divisória. Quadrado verde: pilar. Tracejado verde: viga ou apoio.");
    }
    const auto& hits = field(damage,"hits");
    const auto& lost = field(damage,"unsupported");
    if (tool == Tool::Hit || !hits.empty() || !lost.empty()) {
        ImGui::Spacing();
        if (commit("Limpar teste de dano",!hits.empty() || !lost.empty()) && action.is_null()) {
            action = {{"op","resetDamage"}};
            hit.target.clear();
        }
    }
    diagnose(damage,chosen,element);
}

// Área da prévia 3D: faixa à direita numa janela larga; embaixo, numa estreita.
Area FloorPlan::preview(const Workspace& workspace) const {
    const Area& center = workspace.center;
    if (!showPreview || center.size.x <= 0.f || center.size.y <= 0.f) return {};
    if (center.size.x >= ui::px(680) && center.size.x >= center.size.y) {
        const float width = std::floor(center.size.x*.54f);
        return {{center.at.x+center.size.x-width,center.at.y},{width,center.size.y}};
    }
    const float height = std::floor(center.size.y*.48f);
    return {{center.at.x,center.at.y+center.size.y-height},{center.size.x,height}};
}

// Nome para ler: o do cômodo ou, nas demais peças, os cômodos e o lado que o ID cita.
std::string FloorPlan::nameOf(const Element& e) const {
    if (e.kind == Kind::Room) {
        const auto name = text(field(*e.row,"name"));
        return std::string(name.empty() ? e.id : name);
    }
    constexpr std::pair<std::string_view,std::string_view> words[]{{"north","norte"},{"south","sul"},{"west","oeste"},{"east","leste"},
        {"back","fundo"},{"front","frente"},{"side","lado"},{"stairs","Escada"}};
    std::string result;
    auto rest = e.id.substr(std::min(e.id.size(),e.id.find('/')+1));
    for (const std::string_view kind : {"wall/","pillar/","beam/"}) if (rest.starts_with(kind)) rest.remove_prefix(kind.size());
    while (!rest.empty()) {
        const auto part = rest.substr(0,rest.find('/'));
        rest.remove_prefix(std::min(rest.size(),part.size()+1));
        const auto* room = find(house+"/room/"+std::string(part));
        const auto* word = std::ranges::find(words,part,&std::pair<std::string_view,std::string_view>::first);
        if (!result.empty()) result += " · ";
        if (room) result += nameOf(*room);
        else result += word == std::end(words) ? part : word->second;
    }
    return result;
}

// Lista de pavimentos e elementos do pavimento atual; `reveal` rola até a escolha vinda de fora.
void FloorPlan::elementList(std::string& element, bool reveal) {
    ui::group("Pavimentos");
    const int last = std::min(highest+1,topFloor);
    for (int i = last; i >= 0; --i) {
        char level[40];
        floorLabel(level,i,i > highest);
        const auto rooms = std::ranges::count_if(elements,[&](const Element& e) { return e.kind == Kind::Room && e.floor == i; });
        const std::string note = rooms ? std::to_string(rooms) : "";
        if (ui::row(level,i == floor,{.icon = i > highest ? ICON_PLUS : ICON_LAYERS,.note = note.c_str()}) && i != floor) {
            chooseFloor(i);
            element.clear();
        }
    }
    ui::group("Estrutura");
    struct Group { Kind kind; const char *heading, *icon; };
    constexpr Group groups[]{{Kind::Room,"Cômodos",ICON_PANELS_TOP_LEFT},{Kind::Wall,"Paredes e vãos",ICON_DOOR_OPEN},
        {Kind::Pillar,"Pilares",ICON_COLUMNS_3},{Kind::Beam,"Vigas",ICON_RULER},{Kind::Stairs,"Escadas",ICON_LIST}};
    // Uma linha por grupo e, com ele aberto, uma por peça.
    struct Row { const Element* item; const Group* group; std::size_t count; };
    std::vector<Row> rows;
    for (const auto& group : groups) {
        const auto own = [&](const Element& e) { return e.floor == floor && e.kind == group.kind; };
        const auto count = std::size_t(std::ranges::count_if(elements,own));
        if (!count) continue;
        rows.push_back({nullptr,&group,count});
        bool& open = unfolded[std::size_t(group.kind)];
        if (reveal) open |= std::ranges::any_of(elements,[&](const Element& e) { return own(e) && e.id == element; });
        if (open) for (const auto& e : elements) if (own(e)) rows.push_back({&e,&group,0});
    }
    const float height = std::round(ImGui::GetTextLineHeight()+ui::px(7));
    if (reveal) {
        const auto at = std::ranges::find_if(rows,[&](const Row& row) { return row.item && row.item->id == element; });
        if (at != rows.end()) {
            const float top = ImGui::GetCursorPosY()+float(at-rows.begin())*height;
            ImGui::SetScrollY(std::max(0.f,top-(ImGui::GetContentRegionAvail().y-height)*.5f));
        }
    }
    ImGui::PushStyleVarY(ImGuiStyleVar_ItemSpacing,0);
    ImGuiListClipper clipper;
    clipper.Begin(int(rows.size()),height);
    while (clipper.Step()) {
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
            const auto& [item,group,count] = rows[std::size_t(i)];
            ImGui::PushID(i);
            if (item) {
                if (ui::row(nameOf(*item).c_str(),item->id == element,{.icon = group->icon,.indent = ui::px(16)}))
                    element.assign(item->id.data(),item->id.size());
                ImGui::SetItemTooltip("%.*s",int(item->id.size()),item->id.data());
            } else {
                bool& open = unfolded[std::size_t(group->kind)];
                if (ui::row(group->heading,false,{.icon = open ? ICON_CHEVRON_DOWN : ICON_CHEVRON_RIGHT,
                                                  .note = std::to_string(count).c_str()})) open = !open;
            }
            ImGui::PopID();
        }
    }
    ImGui::PopStyleVar();
}

FloorPlan::Json FloorPlan::draw(const Json& sheet, View&, const Workspace& workspace, std::string& element) {
    const int currentFrame = ImGui::GetFrameCount();
    if (frame+1 != currentFrame) {
        gesture = Gesture::None;
        if (tool == Tool::Opening) tool = Tool::Select;
    }
    frame = currentFrame;
    const ImGuiStyle& style = ImGui::GetStyle();
    if (!sheet.is_object()) {
        gesture = Gesture::None;
        region(workspace.center,"##planta_mapa",ui::fixed,style.WindowPadding,[] { ImGui::TextDisabled("Planta indisponível para esta casa."); });
        shown = element;
        return {};
    }
    describe(sheet);
    // A escolha vinda de fora (lista, Bancada, Cena) leva o pavimento junto e centraliza a vista.
    const Element* chosen = find(element);
    if (chosen && chosen->floor != floor) chooseFloor(chosen->floor);
    const bool reveal = chosen && element != shown;
    if (reveal) {
        center = (chosen->a+chosen->b)*.5;
        autoFit = fit = false;
    }
    const auto& damage = field(sheet,"damage");
    Json action;
    region(workspace.outline,"##planta_lista",scrolling,style.WindowPadding,[&] { elementList(element,reveal); });
    if (const auto* aimed = find(hit.target); !aimed || aimed->floor != floor) hit.target.clear();
    chosen = find(element);
    syncInspector(chosen);
    const Area scene = preview(workspace);
    Area map = workspace.center;
    if (scene.size.x > 0.f && scene.size.y > 0.f) {
        if (scene.at.x > map.at.x) map.size.x = scene.at.x-map.at.x;
        else map.size.y = scene.at.y-map.at.y;
    }
    region(workspace.tools,"##planta_ferramentas",ui::fixed | ImGuiWindowFlags_NoScrollWithMouse,
        ImVec2{ui::px(8),std::max(0.f,(workspace.tools.size.y-ImGui::GetFrameHeight())*.5f)},[&] { toolbar(); });
    // Clicar no mapa não o põe na frente da aproximação.
    region(map,"##planta_mapa",ui::fixed | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoBringToFrontOnFocus,ImVec2{},[&] {
        const auto size = ImGui::GetContentRegionAvail();
        if (size.x <= 0.f || size.y <= 0.f) return;
        ImGui::InvisibleButton("##mapa_xz",size,ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonMiddle);
        if (ImGui::IsItemHovered()) ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
        const Canvas mapView{{*ImGui::GetWindowDrawList(),ImGui::GetItemRectMin(),ImGui::GetItemRectMax(),center,scale}};
        canvas(mapView,damage,chosen,element,action);
    });
    constexpr double normal = 48.; // Pixels por metro a 100%.
    if (map.size.x > ui::px(260))
        if (const float wanted = ui::zoomer("##planta_zoom",map,float(scale/normal))) {
            scale = std::clamp(wanted*normal,8.,480.);
            autoFit = false;
        }
    chosen = find(element);
    syncInspector(chosen);
    region(workspace.inspector,"##planta_inspetor",scrolling,style.WindowPadding,[&] {
        ImGui::BeginDisabled(gesture != Gesture::None || !action.is_null());
        inspector(damage,chosen,element,action);
        ImGui::EndDisabled();
    });
    shown = element;
    elements.clear();
    return action;
}
} // namespace venn
