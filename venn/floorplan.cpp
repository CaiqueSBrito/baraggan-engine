#include "floorplan.hpp"
#include <imgui.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <limits>
#include <span>

namespace venn {
namespace {
using Json = FloorPlan::Json;
using Point = glm::dvec2;
constexpr ImVec4 amber{.95f,.74f,.47f,1};
constexpr ImVec4 warning{1,.59f,.46f,1};
constexpr ImU32 mapBg = IM_COL32(19,25,27,255), grid = IM_COL32(45,54,56,255);
constexpr ImU32 axes = IM_COL32(73,89,90,255), outline = IM_COL32(103,125,125,255);
constexpr ImU32 ink = IM_COL32(222,229,222,255), selected = IM_COL32(242,189,120,255);
constexpr ImU32 support = IM_COL32(147,206,199,255), damageColor = IM_COL32(255,150,117,255);
constexpr double step = .25;
constexpr int topFloor = 4;
constexpr double minSegment = .10, minRoom = .65, minStairs = 3.;
constexpr double minThickness = .04, maxThickness = 1., minHeight = .15, maxHeight = 3.;

struct Choice { const char* key; const char* label; };
constexpr Choice cores[]{{"wood","Madeira"},{"concrete","Concreto"},{"metal","Metal"}};
constexpr Choice finishes[]{{"parquet","Parquet"},{"limewash","Cal"},{"sage","Verde sálvia"},{"frame_walnut","Nogueira"}};
constexpr Choice openings[]{{"none","Sem vão"},{"door","Porta"},{"window","Janela"},{"arch","Arco"},{"open","Vão total"}};

const Json& field(const Json& row, const char* key) {
    static const Json missing;
    const auto at = row.find(key);
    return at == row.end() ? missing : *at;
}
std::string_view text(const Json& value) {
    if (const auto* s = value.get_ptr<const std::string*>()) return *s;
    return {};
}
double number(const Json& row, const char* key) {
    const auto& value = field(row,key);
    return value.is_number() ? value.get<double>() : 0.;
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
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * .49f);
    if (ImGui::BeginCombo(label,choices[index].label)) {
        for (std::size_t i = 0; i < choices.size(); ++i) {
            if (ImGui::Selectable(choices[i].label,index == int(i))) index = int(i);
            if (index == int(i)) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
}
void meters(const char* label, double& value) {
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * .49f);
    ImGui::InputDouble(label,&value,0.,0.,"%.3f m");
}
void heading(const char* label) {
    ImGui::Spacing();
    ImGui::SeparatorText(label);
}
bool commit(const char* label, bool valid, const char* help = nullptr) {
    ImGui::BeginDisabled(!valid);
    const bool clicked = ImGui::Button(label,{-1,0});
    ImGui::EndDisabled();
    if (!valid && help && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s",help);
    return clicked;
}

Point minPoint(Point a, Point b) { return {std::min(a.x,b.x),std::min(a.y,b.y)}; }
Point maxPoint(Point a, Point b) { return {std::max(a.x,b.x),std::max(a.y,b.y)}; }
int dominantAxis(Point a, Point b) { return std::abs(b.x-a.x) >= std::abs(b.y-a.y) ? 0 : 1; }
int varying(Point a, Point b) { return a.x == b.x ? 1 : 0; }
Point atAxis(int axis, double u, double normal) {
    return axis == 0 ? Point{u,normal} : Point{normal,u};
}
Point project(Point p, Point a, Point b) {
    const int axis = varying(a,b);
    return atAxis(axis,std::clamp(p[axis],a[axis],b[axis]),a[1-axis]);
}
bool contains(Point p, Point a, Point b) {
    return a.x <= p.x && p.x <= b.x && a.y <= p.y && p.y <= b.y;
}
double distance(Point a, Point b) { return std::hypot(b.x-a.x,b.y-a.y); }
bool finite(Point p) { return std::isfinite(p.x) && std::isfinite(p.y); }
Json coordinates(Point p) { return Json::array({p.x,p.y}); }
Json rectangle(Point a, Point b) { return Json::array({a.x,a.y,b.x,b.y}); }
Json focus(Point p, int floor) { return {{"op","focus"},{"x",p.x},{"z",p.y},{"floor",floor}}; }

void dash(ImDrawList& list, ImVec2 a, ImVec2 b, ImU32 color, float width = 1.f) {
    const double length = std::hypot(double(b.x)-a.x,double(b.y)-a.y);
    if (length <= 0. || !std::isfinite(length)) return;
    const double dx = (double(b.x)-a.x)/length, dy = (double(b.y)-a.y)/length;
    const ImVec2 lo = list.GetClipRectMin(), hi = list.GetClipRectMax();
    double first = 0., last = length;
    const auto clip = [&](double origin, double slope, double min, double max) {
        if (!slope) return min <= origin && origin <= max;
        const double t0 = (min-origin)/slope, t1 = (max-origin)/slope;
        first = std::max(first,std::min(t0,t1));
        last = std::min(last,std::max(t0,t1));
        return first <= last;
    };
    if (!clip(a.x,dx,lo.x-width,hi.x+width) || !clip(a.y,dy,lo.y-width,hi.y+width)) return;
    const auto point = [&](double d) { return ImVec2{float(a.x+dx*d),float(a.y+dy*d)}; };
    for (double d = std::floor(first/10.)*10.; d < last && d+10. > d; d += 10.)
        list.AddLine(point(d),point(std::min(d+5.,length)),color,width);
}
void label(ImDrawList& list, ImVec2 middle, ImU32 color, const char* message) {
    const ImVec2 size = ImGui::CalcTextSize(message);
    const ImVec2 p{middle.x-size.x*.5f,middle.y-size.y*.5f};
    list.AddRectFilled({p.x-4,p.y-2},{p.x+size.x+4,p.y+size.y+2},mapBg,2);
    list.AddText(p,color,message);
}
void floorLabel(char (&buffer)[40], int floor, bool fresh = false) {
    if (!floor) std::snprintf(buffer,sizeof(buffer),"Térreo");
    else std::snprintf(buffer,sizeof(buffer),"%dº pavimento%s",floor,fresh ? " (novo)" : "");
}
} // namespace

struct FloorPlan::Canvas {
    ImDrawList& list;
    ImVec2 lo, hi;
    Point& center;
    double& scale;

    Point half() const { return {(hi.x-lo.x)*.5,(hi.y-lo.y)*.5}; }
    Point world(ImVec2 px) const { return center+(Point{px.x-lo.x,px.y-lo.y}-half())/scale; }
    ImVec2 pixel(Point p) const {
        const Point relative = (p-center)*scale+half();
        return {lo.x+float(relative.x),lo.y+float(relative.y)};
    }
    void line(Point a, Point b, ImU32 color, float width = 1.f) const {
        list.AddLine(pixel(a),pixel(b),color,width);
    }
    void dashed(Point a, Point b, ImU32 color, float width = 1.f) const {
        dash(list,pixel(a),pixel(b),color,width);
    }
    void rect(Point a, Point b, ImU32 color, float width = 1.f) const {
        list.AddRect(pixel(a),pixel(b),color,0,0,width);
    }
    void fill(Point a, Point b, ImU32 color) const { list.AddRectFilled(pixel(a),pixel(b),color); }
    void measure(Point a, Point b, ImU32 color) const {
        const auto pa = pixel(a), pb = pixel(b);
        const float dx = pb.x-pa.x, dy = pb.y-pa.y;
        const float length = std::hypot(dx,dy);
        if (length < 5) return;
        const ImVec2 n{-dy/length*11.f,dx/length*11.f};
        const ImVec2 l{pa.x+n.x,pa.y+n.y}, r{pb.x+n.x,pb.y+n.y};
        list.AddLine(l,r,color);
        list.AddLine({l.x-n.x*.35f,l.y-n.y*.35f},{l.x+n.x*.35f,l.y+n.y*.35f},color);
        list.AddLine({r.x-n.x*.35f,r.y-n.y*.35f},{r.x+n.x*.35f,r.y+n.y*.35f},color);
        char dimension[32];
        std::snprintf(dimension,sizeof(dimension),"%.2f m",distance(a,b));
        label(list,{(l.x+r.x)*.5f,(l.y+r.y)*.5f},color,dimension);
    }
    void dimensions(Point a, Point b, ImU32 color) const {
        measure({a.x,b.y},b,color);
        measure({b.x,a.y},b,color);
    }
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

void FloorPlan::select(std::string_view id) {
    if (selection == id) return;
    if (tool == Tool::Move || tool == Tool::Opening) tool = Tool::Select;
    selection = id;
    inspected.clear();
}

void FloorPlan::chooseFloor(int level) {
    floor = level;
    select({});
    hit.target.clear();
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

FloorPlan::Point FloorPlan::snap(Point p, bool guides, const Element* ignored) const {
    if (!snapping) return p;
    Point result{std::round(p.x/step)*step,std::round(p.y/step)*step};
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
    const auto wrap = [](float width) {
        const ImGuiStyle& style = ImGui::GetStyle();
        if (ImGui::GetItemRectMax().x+style.ItemSpacing.x+width <= ImGui::GetCursorScreenPos().x+ImGui::GetContentRegionAvail().x)
            ImGui::SameLine();
    };
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(amber,"PLANTA");
    constexpr float floorWidth = 156.f;
    wrap(floorWidth);
    ImGui::SetNextItemWidth(floorWidth);
    char level[40];
    floorLabel(level,floor,floor > highest);
    if (ImGui::BeginCombo("##pavimento",level)) {
        for (int i = 0; i <= std::min(highest+1,topFloor); ++i) {
            floorLabel(level,i,i > highest);
            if (ImGui::Selectable(level,i == floor)) chooseFloor(i);
            if (i == floor) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    const auto buttonWidth = [](const char* name) { return ImGui::CalcTextSize(name).x+ImGui::GetStyle().FramePadding.x*2; };
    wrap(buttonWidth("Enquadrar"));
    if (ImGui::Button("Enquadrar")) { gesture = Gesture::None; fit = true; }
    const auto check = [&](const char* label, bool& value) {
        wrap(ImGui::GetFrameHeight()+ImGui::GetStyle().ItemInnerSpacing.x+ImGui::CalcTextSize(label).x);
        ImGui::Checkbox(label,&value);
    };
    check("Encaixe",snapping);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Grade de 0,25 m e alinhamento aos eixos existentes.");
    check("Apoios",showSupports);
    ImGui::Separator();
    constexpr const char* labels[]{"Selecionar","Cômodo","Parede","Pilar","Viga","Escada","Teste de dano"};
    for (int i = 0; i < int(std::size(labels)); ++i) {
        if (i) wrap(buttonWidth(labels[i]));
        const bool active = tool == Tool(i) || (i == 0 && (tool == Tool::Move || tool == Tool::Opening));
        if (active) ImGui::PushStyleColor(ImGuiCol_Button,{.42f,.31f,.21f,1});
        ImGui::BeginDisabled((floor > highest && i != 0 && i != int(Tool::Room)) || (floor == topFloor && i == int(Tool::Stairs)));
        if (ImGui::Button(labels[i])) {
            gesture = Gesture::None;
            tool = Tool(i);
        }
        ImGui::EndDisabled();
        if (active) ImGui::PopStyleColor();
    }
    ImGui::Separator();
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

void FloorPlan::canvas(const Canvas& map, const Json& damage, const Element* chosen, Json& action) {
    auto& list = map.list;
    if (fit) {
        Point a{std::numeric_limits<double>::infinity()}, b{-std::numeric_limits<double>::infinity()};
        for (const auto& e : elements) if (e.floor == floor || (floor > highest && e.floor == floor-1)) {
            a = minPoint(a,e.a);
            b = maxPoint(b,e.b);
        }
        if (!finite(a)) { a = {-5,-5}; b = {5,5}; }
        center = (a+b)*.5;
        scale = std::clamp(std::min((map.hi.x-map.lo.x-86.)/std::max(.5,b.x-a.x),
                                    (map.hi.y-map.lo.y-110.)/std::max(.5,b.y-a.y)),8.,160.);
        fit = false;
    }
    const auto& io = ImGui::GetIO();
    const bool hovered = ImGui::IsItemHovered();
    const bool left = ImGui::IsMouseDown(ImGuiMouseButton_Left);
    const bool middle = ImGui::IsMouseDown(ImGuiMouseButton_Middle);
    const bool cancelled = (hovered || gesture != Gesture::None) && ImGui::IsMouseClicked(ImGuiMouseButton_Right);
    if (cancelled || !ImGui::IsMousePosValid()) cancelInteraction();
    if (!cancelled && gesture == Gesture::None && hovered && !left && ImGui::IsMouseClicked(ImGuiMouseButton_Middle)) {
        panStart = map.world(io.MousePos);
        gesture = Gesture::Pan;
    }
    if (gesture == Gesture::Pan) {
        if (middle) center += panStart-map.world(io.MousePos);
        else gesture = Gesture::None;
    } else if (hovered && !left && gesture == Gesture::None && io.MouseWheel != 0.f) {
        const auto cursor = map.world(io.MousePos);
        scale = std::clamp(scale*std::pow(1.18,io.MouseWheel),8.,480.);
        center += cursor-map.world(io.MousePos);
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
            select(under ? under->id : std::string_view{});
            chosen = under;
            syncInspector(chosen);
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
        } else if (tool == Tool::Move && chosen && distance(p,project(p,chosen->a,chosen->b)) <= std::max(8./scale,chosen->thickness*.5)) {
            anchor = p;
            moveA = chosen->a;
            moveB = chosen->b;
            gesture = Gesture::Draw;
        } else if (hasShape) {
            anchor = hoverPoint;
            gesture = Gesture::Draw;
        }
    }

    const bool drawing = gesture == Gesture::Draw;
    Point tip{}, previewA{}, previewB{};
    if (drawing && (hovered || left)) {
        const ImVec2 px{std::clamp(io.MousePos.x,map.lo.x,map.hi.x),std::clamp(io.MousePos.y,map.lo.y,map.hi.y)};
        const Point cursor = map.world(px);
        if (tool == Tool::Move) {
            const Point delta = cursor-anchor;
            const Point a = moveA+delta, b = moveB+delta;
            const Point snapA = snap(a,true,chosen), snapB = snap(b,true,chosen);
            const int axis = varying(moveA,moveB), normal = 1-axis;
            const double length = moveB[axis]-moveA[axis];
            // Um só extremo fixa o deslocamento em cada eixo; a linha continua exata.
            const double line = std::abs(snapA[normal]-a[normal]) <= std::abs(snapB[normal]-b[normal]) ? snapA[normal] : snapB[normal];
            if (std::abs(snapA[axis]-a[axis]) <= std::abs(snapB[axis]-b[axis])) {
                previewA = atAxis(axis,snapA[axis],line);
                previewB = atAxis(axis,snapA[axis]+length,line);
            } else {
                previewA = atAxis(axis,snapB[axis]-length,line);
                previewB = atAxis(axis,snapB[axis],line);
            }
            tip = previewA;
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
            if (tool == Tool::Move && chosen) {
                const auto drag = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left);
                if ((drag.x != 0.f || drag.y != 0.f) && chosen->a == moveA && chosen->b == moveB &&
                    finite(previewA) && finite(previewB) && previewA != moveA)
                    action = {{"op","move"},{"id",chosen->id},{"a",coordinates(previewA)},{"b",coordinates(previewB)}};
            } else if (hasShape) action = drawShape(previewA,previewB);
        }
        if (tool == Tool::Move) tool = Tool::Select;
    }

    list.PushClipRect(map.lo,map.hi,true);
    list.AddRectFilled(map.lo,map.hi,mapBg);
    double spacing = step;
    while (scale*spacing < 22.) spacing *= 2.;
    const Point lo = map.world(map.lo), hi = map.world(map.hi);
    for (double x = std::ceil(lo.x/spacing)*spacing; x <= hi.x; x += spacing) map.line({x,lo.y},{x,hi.y},x == 0. ? axes : grid);
    for (double z = std::ceil(lo.y/spacing)*spacing; z <= hi.y; z += spacing) map.line({lo.x,z},{hi.x,z},z == 0. ? axes : grid);

    for (const auto& e : elements) {
        const bool below = e.floor == floor-1;
        if (e.floor != floor && !(below && (e.kind == Kind::Stairs || (floor > highest && e.kind == Kind::Room)))) continue;
        if (below && e.kind == Kind::Room) { map.rect(e.a,e.b,axes); continue; }
        const ImU32 color = &e == chosen ? selected : &e == under ? ink : outline;
        const auto a = map.pixel(e.a), b = map.pixel(e.b);
        switch (e.kind) {
        case Kind::Room: {
            map.fill(e.a,e.b,&e == chosen ? IM_COL32(102,80,53,110) : IM_COL32(42,59,59,191));
            map.rect(e.a,e.b,color);
            const auto name = text(field(*e.row,"name"));
            if (!name.empty() && b.x-a.x > 30.f && b.y-a.y > ImGui::GetFontSize()+10) {
                list.PushClipRect({a.x+5,a.y+4},{b.x-5,b.y-4},true);
                list.AddText({a.x+8,a.y+7},&e == chosen ? selected : ink,name.data(),name.data()+name.size());
                list.PopClipRect();
            }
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
                    map.line(hinge,open,wallColor);
                    map.dashed(open,reverse ? left : right,wallColor);
                }
            }
            break;
        }
        }
    }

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
        if (tool == Tool::Room || tool == Tool::Stairs) {
            const bool fits = (previewB.x-previewA.x >= minRoom) && (previewB.y-previewA.y >= (tool == Tool::Stairs ? minStairs : minRoom));
            const ImU32 color = fits ? selected : damageColor;
            map.fill(previewA,previewB,IM_COL32(242,189,120,38));
            if (tool == Tool::Stairs) map.stairs(previewA,previewB,color,false);
            else map.rect(previewA,previewB,color,2.f);
            map.dimensions(previewA,previewB,color);
        } else if (tool == Tool::Pillar) map.mark(tip,.13,selected,false);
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
    const float footerY = map.hi.y-ImGui::GetFontSize()-12.f;
    list.AddRectFilled({map.lo.x,footerY},{map.hi.x,map.hi.y},mapBg);
    char coordinates[100];
    if (hovered || (drawing && left)) {
        const Point cursor = drawing && left ? tip : hoverPoint;
        std::snprintf(coordinates,sizeof(coordinates),"X %.2f m  /  Z %.2f m    |    grade %g m",cursor.x,cursor.y,spacing);
    } else std::snprintf(coordinates,sizeof(coordinates),"X para a direita  /  Z para baixo    |    grade %g m",spacing);
    list.AddText({map.lo.x+9,footerY+6},ink,coordinates);
    list.AddRect(map.lo,map.hi,outline);
    list.PopClipRect();
}

void FloorPlan::diagnose(const Json& damage, const Element* chosen) {
    const auto jump = [&](std::string_view id) {
        const auto* e = target(id);
        if (e) {
            if (e->floor != floor) chooseFloor(e->floor);
            select(e->id);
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

void FloorPlan::inspector(const Json& damage, const Element* chosen, Json& action) {
    const auto properties = [](WallProperties& value) {
        combo("Núcleo",cores,value.core);
        meters("Espessura",value.thickness);
        meters("Altura",value.height);
        ImGui::Checkbox("Portante",&value.bearing);
    };
    if (tool == Tool::Hit) {
        ImGui::TextColored(warning,"TESTE DE DANO");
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
        ImGui::TextColored(amber,"DESENHO");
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
                ImGui::TextColored(warning,"Esp. 0,04–1 m · Alt. 0,15–3 m");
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
        case Kind::Room: name = "CÔMODO"; break;
        case Kind::Wall: name = "PAREDE"; break;
        case Kind::Pillar: name = "PILAR"; break;
        case Kind::Beam: name = "VIGA"; break;
        case Kind::Stairs: name = "ESCADA"; break;
        }
        ImGui::TextColored(amber,"%s",name);
        if (chosen->kind == Kind::Room) {
            const auto title = text(field(*chosen->row,"name"));
            ImGui::TextWrapped("%.*s",int(title.size()),title.empty() ? "" : title.data());
        }
        ImGui::TextWrapped("%.*s",int(chosen->id.size()),chosen->id.data());
        if (chosen->kind == Kind::Room || chosen->kind == Kind::Stairs) ImGui::Text("%.2f × %.2f m",chosen->b.x-chosen->a.x,chosen->b.y-chosen->a.y);
        else if (chosen->kind == Kind::Pillar) ImGui::Text("X %.2f m   Z %.2f m",chosen->a.x,chosen->a.y);
        else ImGui::Text("Comprimento: %.2f m",distance(chosen->a,chosen->b));
        if (commit("Focar em 3D",gesture == Gesture::None) && action.is_null()) action = focus((chosen->a+chosen->b)*.5,floor);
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
            if (commit(tool == Tool::Move ? "Cancelar arraste" : "Mover na planta",true)) tool = tool == Tool::Move ? Tool::Select : Tool::Move;
            if (tool == Tool::Move) ImGui::TextWrapped("Arraste pelo trecho selecionado. Botão direito cancela.");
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
                if (gap.kind == 1) ImGui::Checkbox("Inverter porta",&gap.reverse);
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
        ImGui::Spacing();
        if (commit("Remover da planta",true) && action.is_null()) action = {{"op","remove"},{"id",chosen->id}};
        if (chosen->kind == Kind::Room && ImGui::IsItemHovered()) ImGui::SetTooltip("Somente cômodos novos sem ativos podem ser removidos.");
    } else {
        ImGui::TextColored(amber,"INSPETOR");
        ImGui::TextWrapped("Selecione um elemento na planta ou escolha uma ferramenta de desenho.");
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
    diagnose(damage,chosen);
}

FloorPlan::Json FloorPlan::draw(const Json& sheet, View&) {
    const int currentFrame = ImGui::GetFrameCount();
    if (frame+1 != currentFrame) {
        gesture = Gesture::None;
        if (tool == Tool::Move || tool == Tool::Opening) tool = Tool::Select;
    }
    frame = currentFrame;
    if (!sheet.is_object()) {
        gesture = Gesture::None;
        ImGui::TextDisabled("Planta indisponível para esta casa.");
        return {};
    }
    describe(sheet);
    toolbar();
    ImGui::Spacing();
    const ImVec2 available = ImGui::GetContentRegionAvail();
    if (available.x <= 0.f || available.y <= 0.f) { elements.clear(); return {}; }
    const float panelWidth = std::clamp(available.x*.32f,200.f,290.f);
    const bool stacked = available.x < 500.f;
    const ImVec2 canvasSize{stacked ? available.x : available.x-panelWidth-ImGui::GetStyle().ItemSpacing.x,
                            stacked ? available.y*.55f : available.y};
    const auto& damage = field(sheet,"damage");
    const auto* chosen = find(selection);
    if (!chosen || chosen->floor != floor) { select({}); chosen = nullptr; }
    if (const auto* aimed = find(hit.target); !aimed || aimed->floor != floor) hit.target.clear();
    syncInspector(chosen);
    Json action;
    if (ImGui::BeginChild("##planta_canvas",canvasSize,ImGuiChildFlags_None,ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
        const auto size = ImGui::GetContentRegionAvail();
        if (size.x > 0.f && size.y > 0.f) {
            ImGui::InvisibleButton("##mapa_xz",size,ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonMiddle);
            if (ImGui::IsItemHovered()) ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
            const Canvas map{*ImGui::GetWindowDrawList(),ImGui::GetItemRectMin(),ImGui::GetItemRectMax(),center,scale};
            canvas(map,damage,chosen,action);
        }
    }
    ImGui::EndChild();
    if (!stacked) ImGui::SameLine();
    if (const auto* next = find(selection); next != chosen) {
        chosen = next;
        syncInspector(chosen);
    }
    if (ImGui::BeginChild("##planta_inspetor",{0,0},ImGuiChildFlags_Borders)) {
        ImGui::BeginDisabled(gesture != Gesture::None || !action.is_null());
        inspector(damage,chosen,action);
        ImGui::EndDisabled();
    }
    ImGui::EndChild();
    elements.clear();
    return action;
}
} // namespace venn
