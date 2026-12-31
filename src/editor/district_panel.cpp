#include "district_panel.hpp"
#include "canvas.hpp"
#include "../ui/editor_ui.hpp"
#include "../ui/overlay.hpp"
#include "../platform/text_input.hpp"
#include "../world/finishes.hpp"
#include <glm/geometric.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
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
constexpr double joinGap = 3.;                   // Distância em que a ponta de uma rua nova se prende a outra, em metros.
constexpr double pi = 3.14159265358979323846;
constexpr float unseen = -1e9f;                  // Alça fora da vista na cena.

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
    if (ui::beginCombo("##opção",shown.c_str())) {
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
// Gira `v` em graus no plano x-z, no sentido de `scenery.turned`: +X vai para +Z.
Point turned(Point v, double degrees) {
    const double a = degrees*pi/180., c = std::cos(a), s = std::sin(a);
    return {v.x*c-v.y*s,v.x*s+v.y*c};
}
glm::vec3 spin(glm::vec3 v, double degrees) {
    const Point p = turned({v.x,v.z},degrees);
    return {float(p.x),v.y,float(p.y)};
}
// Cantos de uma caixa de meio-tamanho `half`, centrada em `middle` e girada `angle` graus.
std::array<Point,4> footprint(Point middle, Point half, double angle) {
    constexpr Point signs[]{{-1,-1},{1,-1},{1,1},{-1,1}};
    std::array<Point,4> result;
    for (int i = 0; i < 4; ++i) result[i] = middle+turned(signs[i]*half,angle);
    return result;
}
// Contorno de uma base girada entre duas alturas: arestas de baixo, de cima e as verticais.
void prism(const Overlay& overlay, const std::array<Point,4>& base, float bottom, float top, ImU32 color, float width) {
    const auto at = [](Point p, float y) { return glm::vec3(float(p.x),y,float(p.y)); };
    for (int i = 0; i < 4; ++i) {
        const Point from = base[i], to = base[(i+1)&3];
        overlay.stroke(at(from,bottom),at(to,bottom),color,width);
        overlay.stroke(at(from,top),at(to,top),color,width);
        overlay.stroke(at(from,bottom),at(from,top),color,width);
    }
}
// Pontos [x,z] de uma lista do bairro.
std::vector<Point> pointsOf(const Json& polyline) {
    std::vector<Point> points;
    points.reserve(polyline.size());
    for (const auto& point : polyline) points.push_back(low(point));
    return points;
}
// Ponto a metade do comprimento acumulado de uma linha de rua: onde fica o rótulo.
Point halfway(const Json& line) {
    double total = 0.;
    for (std::size_t i = 0; i + 1 < line.size(); ++i) total += distance(low(line[i]),low(line[i+1]));
    double walked = 0.;
    for (std::size_t i = 0; i + 1 < line.size(); ++i) {
        const Point a = low(line[i]), d = low(line[i+1])-a;
        const double step = glm::length(d);
        if (step > 0. && walked+step >= total*.5) return a+d*((total*.5-walked)/step);
        walked += step;
    }
    return low(line.front());
}
Json pathJson(const std::vector<Point>& points) {
    Json result = Json::array();
    for (const auto& point : points) result.push_back(coordinates(point));
    return result;
}
// Valor padrão de um campo para um tipo de rua; o tipo clássico é "".
const Json& standard(const Json& streetOptions, std::string_view kind, const char* key) {
    return streetOptions.at("defaults").at(std::string(kind)).at(key);
}
// Distância de `p` à linha central `line`; `foot` é o ponto mais perto e `along` a direção do trecho.
double nearestOnLine(const Json& line, Point p, Point& foot, Point& along) {
    double best = std::numeric_limits<double>::infinity();
    for (std::size_t i = 0; i + 1 < line.size(); ++i) {
        const Point a = low(line[i]), d = low(line[i+1])-a;
        const double length = glm::dot(d,d);
        const Point q = a+d*(length > 0. ? std::clamp(glm::dot(p-a,d)/length,0.,1.) : 0.);
        if (const double gap = distance(p,q); gap < best) { best = gap; foot = q; along = d; }
    }
    return best;
}
// Bordas esquerda e direita de uma faixa, pareadas ponto a ponto com a linha central.
struct Edges {
    std::vector<Point> left, right;
};
Edges strip(const std::vector<Point>& center, double width) {
    Edges edges;
    const std::size_t last = center.size()-1;
    for (std::size_t i = 0; i <= last; ++i) {
        const Point d = center[std::min(i+1,last)]-center[i ? i-1 : 0];
        const double length = glm::length(d);
        const Point dir = length > 0. ? d/length : Point{1,0}, side = Point{-dir.y,dir.x}*(width*.5);
        edges.left.push_back(center[i]+side);
        edges.right.push_back(center[i]-side);
    }
    return edges;
}
// Contorno de uma faixa: as duas bordas e as duas pontas.
template<class Draw> void boundary(const Edges& edges, Draw&& draw) {
    const std::size_t last = edges.left.size()-1;
    for (std::size_t i = 0; i < last; ++i) {
        draw(edges.left[i],edges.left[i+1]);
        draw(edges.right[i],edges.right[i+1]);
    }
    draw(edges.left.front(),edges.right.front());
    draw(edges.left.back(),edges.right.back());
}
// Linha que passa por todos os pontos: Catmull-Rom centrípeta, com as pontas refletidas.
std::vector<Point> curve(const std::vector<Point>& points) {
    std::vector<Point> distinct;
    for (const auto& point : points) if (distinct.empty() || distance(distinct.back(),point) > 1e-6) distinct.push_back(point);
    const std::size_t n = distinct.size();
    if (n < 3) return distinct;
    std::vector<Point> ext(n+2);
    std::copy(distinct.begin(),distinct.end(),ext.begin()+1);
    ext.front() = distinct[0]*2.-distinct[1];
    ext.back() = distinct[n-1]*2.-distinct[n-2];
    std::vector<double> knot(n+2,0.);
    for (std::size_t k = 0; k+1 < n+2; ++k) knot[k+1] = knot[k]+std::sqrt(distance(ext[k],ext[k+1]));
    std::vector<Point> out{distinct.front()};
    out.reserve((n-1)*16+1);
    for (std::size_t i = 0; i + 1 < n; ++i) {
        const Point p0 = ext[i], p1 = ext[i+1], p2 = ext[i+2], p3 = ext[i+3];
        const double t0 = knot[i], t1 = knot[i+1], t2 = knot[i+2], t3 = knot[i+3];
        for (int s = 1; s <= 16; ++s) {
            const double u = t1+(t2-t1)*s/16.;
            const Point a1 = p0*((t1-u)/(t1-t0))+p1*((u-t0)/(t1-t0));
            const Point a2 = p1*((t2-u)/(t2-t1))+p2*((u-t1)/(t2-t1));
            const Point a3 = p2*((t3-u)/(t3-t2))+p3*((u-t2)/(t3-t2));
            const Point b1 = a1*((t2-u)/(t2-t0))+a2*((u-t0)/(t2-t0));
            const Point b2 = a2*((t3-u)/(t3-t1))+a3*((u-t1)/(t3-t1));
            out.push_back(b1*((t2-u)/(t2-t1))+b2*((u-t1)/(t2-t1)));
        }
    }
    return out;
}
// Canto mínimo e máximo de um polígono de [x,z].
Point boxLow(const Json& polygon) {
    Point result{std::numeric_limits<double>::infinity()};
    for (const auto& point : polygon) result = minPoint(result,low(point));
    return result;
}
Point boxHigh(const Json& polygon) {
    Point result{-std::numeric_limits<double>::infinity()};
    for (const auto& point : polygon) result = maxPoint(result,low(point));
    return result;
}
// Alças em pixels; `unseen` marca vértice fora da vista na cena.
bool onScreen(glm::vec2 at) { return at.x > unseen*.5f; }
// Alça quadrada de vértice ou de canto; a sob o cursor cresce.
void squareKnob(ImDrawList& list, glm::vec2 at, bool hot) {
    const float r = hot ? 6.f : 4.f;
    list.AddRectFilled({at.x-r,at.y-r},{at.x+r,at.y+r},selected);
}
// Alças de uma rua: quadrado em cada vértice e bolinha em cada meio. `vertexHot` e `middleHot` são os índices sob o cursor, ou -1.
void streetKnobs(ImDrawList& list, const std::vector<glm::vec2>& knobs, int vertexHot, int middleHot) {
    for (std::size_t i = 0; i < knobs.size(); ++i) if (onScreen(knobs[i])) squareKnob(list,knobs[i],int(i) == vertexHot);
    for (std::size_t i = 0; i + 1 < knobs.size(); ++i) if (onScreen(knobs[i]) && onScreen(knobs[i+1])) {
        const glm::vec2 middle = (knobs[i]+knobs[i+1])*.5f;
        list.AddCircleFilled({middle.x,middle.y},int(i) == middleHot ? 4.f : 3.f,selected);
    }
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
        const Type kind = type == "playable" ? Type::House : type == "street" ? Type::Street : Type::Scenery;
        Lot lot{&row,text(row.at("id")),low(row.at("rect")),high(row.at("rect")),low(row.at("position")),kind};
        if (kind == Type::Street) {
            lot.width = row.at("width").get<double>();
            lot.path = &row.at("path");
            lot.line = &row.at("line");
        } else lot.angle = number(row,"angle");
        lots.push_back(lot);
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

// Construção ou casa sob o ponto, desfeita do giro; sem nenhuma, a rua mais perto.
const DistrictPanel::Lot* DistrictPanel::pick(Point p) const {
    const Lot* best = nullptr;
    double area = std::numeric_limits<double>::infinity();
    for (const auto& lot : lots) {
        if (lot.type == Type::Street) continue;
        const double size = (lot.b.x-lot.a.x)*(lot.b.y-lot.a.y);
        const Point middle = (lot.a+lot.b)*.5, local = middle+turned(p-middle,-lot.angle);
        if (contains(local,lot.a,lot.b) && size < area) { best = &lot; area = size; }
    }
    return best ? best : streetAt(p);
}

// Rua cuja linha central passa a até metade da largura de `p`; a mais perto vence.
const DistrictPanel::Lot* DistrictPanel::streetAt(Point p) const {
    const Lot* best = nullptr;
    double reach = std::numeric_limits<double>::infinity();
    for (const auto& lot : lots) {
        if (lot.type != Type::Street) continue;
        Point foot, along;
        const double gap = nearestOnLine(*lot.line,p,foot,along);
        if (gap <= lot.width*.5 && gap < reach) { best = &lot; reach = gap; }
    }
    return best;
}

// Alça sob o cursor entre os vértices de uma rua (quadrados) e os meios de trecho (bolinhas), em pixels.
DistrictPanel::Handle DistrictPanel::gripAt(const std::vector<glm::vec2>& vertices, glm::vec2 mouse) {
    for (std::size_t i = 0; i < vertices.size(); ++i)
        if (glm::distance(vertices[i],mouse) <= 9.f) return {Handle::Kind::Vertex,int(i)};
    for (std::size_t i = 0; i + 1 < vertices.size(); ++i)
        if (glm::distance((vertices[i]+vertices[i+1])*.5f,mouse) <= 7.f) return {Handle::Kind::Middle,int(i)};
    return {};
}

// Ponta de rua: prende-se à rua mais perto (trecho ou extremo) quando cabe; senão cai na grade.
DistrictPanel::Point DistrictPanel::endpoint(Point point, const Lot* self, bool& joined) const {
    Point best{};
    double score = std::numeric_limits<double>::infinity();
    joined = false;
    for (const auto& lot : lots) {
        if (lot.type != Type::Street || &lot == self) continue;
        Point foot, along;
        const double gap = nearestOnLine(*lot.line,point,foot,along);
        if (gap-lot.width*.5 < joinGap && gap < score) { best = foot; score = gap; joined = true; }
        for (const Point end : {low(lot.line->front()),low(lot.line->back())}) {
            if (const double reach = distance(point,end); reach < lot.width && reach < score) { best = end; score = reach; joined = true; }
        }
    }
    return joined ? best : snap(point);
}

// Trecho quase na horizontal ou vertical vira reto, no eixo de maior avanço.
DistrictPanel::Point DistrictPanel::aligned(Point from, Point to) const {
    if (!snapping) return to;
    const Point d = to-from;
    const double angle = std::fmod(std::abs(std::atan2(d.y,d.x))*180./pi,90.);
    if (std::min(angle,90.-angle) >= 3.) return to;
    return std::abs(d.x) >= std::abs(d.y) ? Point{to.x,from.y} : Point{from.x,to.y};
}

DistrictPanel::Point DistrictPanel::snap(Point p) const { return snapping ? snapped(p) : p; }

void DistrictPanel::list(std::string_view open, const Json& options) {
    constexpr std::pair<Type,const char*> groups[]{{Type::House,"Casas"},{Type::Street,"Ruas"},{Type::Scenery,"Construções"}};
    for (const auto& [type,title] : groups) {
        const auto amount = std::ranges::count(lots,type,&Lot::type);
        if (!amount || !ui::section((std::string(title)+"  "+std::to_string(amount)).append("###").append(title).c_str())) continue;
        for (const auto& lot : lots) {
            if (lot.type != type) continue;
            ImGui::PushID(lot.id.data(),lot.id.data()+lot.id.size());
            std::string kind;
            if (type == Type::House) kind = lot.id == open ? "aberta" : "";
            else if (type == Type::Street) {
                const auto& values = field(*lot.row,"values");
                const auto named = text(field(values,"name"));
                kind = std::string(named.empty() ? option(options.at("street").at("kinds"),text(field(values,"kind"))) : named);
            } else kind = std::string(option(options.at("kinds"),text(lot.row->at("kind"))));
            if (ui::row(std::string(lot.id).c_str(),lot.id == selection,{.icon = type == Type::House ? ICON_HOUSE :
                    type == Type::Street ? ICON_ROUTE : ICON_BLOCKS,.note = kind.c_str()})) selection = lot.id;
            if (reveal && lot.id == selection) { ImGui::SetScrollHereY(); reveal = false; }
            ImGui::PopID();
        }
    }
}

void DistrictPanel::toolbar(bool editable) {
    constexpr struct { const char* name; Tool tool; } tools[]{{ICON_MOUSE_POINTER_2 "  Selecionar",Tool::Select},
        {ICON_HOUSE "  Nova casa",Tool::House},{ICON_LAYOUT_GRID "  Quadra",Tool::Block},
        {ICON_BLOCKS "  Construção",Tool::Create},{ICON_ROUTE "  Rua",Tool::Street}};
    constexpr const char *grid = ICON_MAGNET "  Encaixe", *frame = ICON_SCAN "  Enquadrar", *more = ICON_ELLIPSIS "##mais";
    const float gap = ui::px(2);
    const float room = ImGui::GetContentRegionAvail().x;
    float names = float(std::size(tools))*gap;
    for (const auto& item : tools) names += ui::buttonWidth(item.name);
    const bool whole = names+ui::buttonWidth(grid)+gap+ui::buttonWidth(frame) <= room;
    const bool brief = names+ui::buttonWidth(more) > room; // Só os ícones, com o nome na dica.
    ImGui::BeginDisabled(!editable);
    for (const auto& item : tools) {
        constexpr std::size_t icon = sizeof(ICON_HOUSE)-1;
        const std::string shown = brief ? std::string(item.name,icon)+"##"+(item.name+icon) : item.name;
        if (ui::choice(shown.c_str(),tool == item.tool)) { tool = item.tool; gesture = Gesture::None; }
        if (brief && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s",item.name+icon+2);
        ImGui::SameLine(0,gap);
    }
    ImGui::EndDisabled();
    if (whole) {
        if (ui::choice(grid,snapping)) snapping = !snapping;
        ImGui::SetItemTooltip("Grade de 0,25 m");
        ImGui::SameLine(0,gap);
        if (ui::choice(frame)) fit = true;
        return;
    }
    if (ui::choice(more)) ImGui::OpenPopup("##mais");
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
    if (newWidth <= 0.) newWidth = standard(district.at("options").at("street"),newStreetKind,"width").get<double>();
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
        const auto dock = [&](const Json& polygon) {
            const Point lo = boxLow(polygon), hi = boxHigh(polygon);
            const double away = hi.y-front.y-site.y;
            if (lo.x <= p.x && p.x <= hi.x && std::abs(away) < std::abs(gap)) gap = away;
        };
        if (road.at("walks").empty()) for (const auto& polygon : road.at("road")) dock(polygon);
        for (const auto& walk : road.at("walks")) dock(walk);
    }
    if (std::abs(gap) < curb) site.y += gap;
    const bool hit = pointer.probing && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    if (hit) {
        if (tool == Tool::Create || tool == Tool::Street) {
            anchor = tool == Tool::Street ? endpoint(p,nullptr,anchorJoined) : snap(p);
            gesture = Gesture::Draw;
        } else if (tool == Tool::House) {
            action = {{"op","house"},{"position",coordinates(site)}};
            tool = Tool::Select;
        } else if (tool == Tool::Block) {
            if (!*blockBlocked()) { // Impedida, a ferramenta continua na mão e o inspetor diz por quê.
                const auto tidy = [](float v) { return std::round(double(v)*1000.)/1000.; };
                action = {{"op","block"},{"prefix",std::string(blockId)},{"position",coordinates(snap(p))},
                          {"spacing",Json::array({tidy(blockStep[0]),tidy(blockStep[1])})},
                          {"columns",blockCount[0]},{"rows",blockCount[1]},{"width",tidy(blockWidth)},{"seed",blockSeed}};
                if (*blockTemplate) action["template"] = std::string(blockTemplate);
                tool = Tool::Select;
            }
        } else if (tool == Tool::Duplicate && chosen) {
            action = {{"op","duplicate"},{"id",chosen->id},{"position",coordinates(snap(p-(chosen->a+chosen->b)*.5+chosen->position))}};
            tool = Tool::Select;
        } else if (editable && chosen && pointer.handle.kind == Handle::Kind::Middle) {
            // Vértice novo no meio do trecho, já sob o cursor.
            auto points = pointsOf(*chosen->path);
            const auto i = std::size_t(pointer.handle.index);
            if (points.size() < 32) {
                points.insert(points.begin()+std::ptrdiff_t(i+1),(points[i]+points[i+1])*.5);
                bend = std::move(points);
                vertex = int(i)+1;
                gesture = Gesture::Vertex;
            }
        } else if (editable && chosen && pointer.handle.kind == Handle::Kind::Vertex) {
            auto points = pointsOf(*chosen->path);
            const auto i = std::size_t(pointer.handle.index);
            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && points.size() > 2) {
                points.erase(points.begin()+std::ptrdiff_t(i));
                action = {{"op","path"},{"id",chosen->id},{"path",pathJson(points)}};
            } else {
                bend = std::move(points);
                vertex = int(i);
                gesture = Gesture::Vertex;
            }
        } else if (editable && chosen && pointer.handle.kind == Handle::Kind::Corner) {
            anchor = corner(*chosen,3-pointer.handle.index);
            gesture = Gesture::Resize;
        } else {
            chosen = pointer.under;
            selection = chosen ? chosen->id : std::string_view{};
            reveal = chosen;
            if (chosen && editable) { anchor = p; gesture = Gesture::Move; }
        }
    }

    Ghost ghost;
    Point moved{};
    bool joined = false;
    if (gesture == Gesture::Draw && tool == Tool::Street) {
        const Point tip = endpoint(aligned(anchor,p),nullptr,joined);
        ghost.trace = {anchor,tip};
        ghost.width = newWidth;
        if (anchorJoined) ghost.joints.push_back(anchor);
        if (joined) ghost.joints.push_back(tip);
        ghost.visible = true;
    } else if (gesture == Gesture::Draw || gesture == Gesture::Resize) {
        const Point tip = snap(p);
        ghost.a = minPoint(anchor,tip);
        ghost.b = maxPoint(anchor,tip);
        ghost.visible = true;
    } else if (gesture == Gesture::Vertex) {
        const auto at = std::size_t(vertex);
        const bool end = vertex == 0 || at+1 == bend.size();
        bend[at] = end ? endpoint(p,chosen,joined) : snap(p);
        ghost.trace = curve(bend);
        ghost.width = chosen->width;
        if (joined) ghost.joints.push_back(bend[at]);
        ghost.visible = true;
    } else if (tool == Tool::House) {
        ghost.a = front+site;
        ghost.b = back+site;
        ghost.visible = pointer.hovered;
    } else if (tool == Tool::Block) {
        const Point middle = snap(p), half{blockCount[0]*double(blockStep[0])*.5,blockCount[1]*double(blockStep[1])*.5};
        ghost.a = middle-half;
        ghost.b = middle+half;
        ghost.visible = pointer.hovered;
    } else if (chosen && (gesture == Gesture::Move || (tool == Tool::Duplicate && pointer.hovered))) {
        const Point from = gesture == Gesture::Move ? anchor : (chosen->a+chosen->b)*.5;
        moved = snap(chosen->position+p-from)-chosen->position;
        if (chosen->type == Type::Street) {
            auto points = pointsOf(*chosen->path);
            for (auto& q : points) q += moved;
            ghost.trace = curve(points);
            ghost.width = chosen->width;
        } else {
            ghost.a = chosen->a+moved;
            ghost.b = chosen->b+moved;
            ghost.angle = chosen->angle;
        }
        ghost.visible = gesture != Gesture::Move || ImGui::IsMouseDragging(ImGuiMouseButton_Left);
    }
    if (ImGui::IsMouseDown(ImGuiMouseButton_Left) || gesture == Gesture::None || gesture == Gesture::Pan) return ghost;
    const auto done = std::exchange(gesture,Gesture::None);
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
        if (done == Gesture::Move) {
            // Abaixo do limiar do ImGui o deslocamento é nulo: o clique só escolhe.
            const auto drag = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left);
            if (chosen && (drag.x != 0.f || drag.y != 0.f) && moved != Point{})
                action = {{"op","place"},{"id",chosen->id},{"position",coordinates(chosen->position+moved)}};
        } else if (done == Gesture::Vertex) {
            if (chosen && bend != pointsOf(*chosen->path))
                action = {{"op","path"},{"id",chosen->id},{"path",pathJson(bend)}};
        } else if (done == Gesture::Draw && tool == Tool::Street) {
            // Um toque sem arrastar não tem direção.
            if (glm::distance(ghost.trace.front(),ghost.trace.back()) >= newWidth+1.) {
                action = {{"op","street"},{"path",pathJson(ghost.trace)}};
                if (!newStreetKind.empty()) action["kind"] = newStreetKind;
                if (newWidth != standard(district.at("options").at("street"),newStreetKind,"width").get<double>())
                    action["width"] = newWidth;
                tool = Tool::Select;
            }
        } else if (drawable(ghost.a,ghost.b)) {
            if (done == Gesture::Draw) {
                action = {{"op","create"},{"position",coordinates((ghost.a+ghost.b)*.5)},
                          {"size",volume(ghost.a,ghost.b,newHeight)},{"kind",newKind}};
                tool = Tool::Select;
            } else if (chosen && (ghost.a != chosen->a || ghost.b != chosen->b))
                action = {{"op","place"},{"id",chosen->id},{"position",coordinates((ghost.a+ghost.b)*.5)},
                          {"size",volume(ghost.a,ghost.b,chosen->row->at("size").at(1).get<double>())}};
        }
    }
    ghost.visible = false;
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
    const auto mouse = ImGui::GetIO().MousePos;
    // Alças na tela: vértices do trecho ou cantos de uma construção sem giro.
    std::vector<glm::vec2> knobs;
    Handle handle;
    ImVec2 corners[4];
    bool seen[4]{};
    if (sizable && chosen->type == Type::Street) {
        for (const auto& v : pointsOf(*chosen->path)) {
            ImVec2 at;
            knobs.push_back(overlay.project(spot(v),at) ? glm::vec2(at.x,at.y) : glm::vec2(unseen));
        }
        if (probing) handle = gripAt(knobs,glm::vec2(mouse.x,mouse.y));
    } else if (sizable && chosen->angle == 0.) {
        for (int i = 0; i < 4; ++i) {
            seen[i] = overlay.project(spot(corner(*chosen,i)),corners[i]);
            if (probing && seen[i] && std::hypot(mouse.x-corners[i].x,mouse.y-corners[i].y) <= 9.f)
                handle = Handle{Handle::Kind::Corner,i};
        }
    }
    const bool clicked = probing && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    const float surface = reach; // Superfície da cena sob o cursor; infinita sem nenhuma.
    const Lot* under = nullptr;
    if (clicked && tool == Tool::Select && handle.kind == Handle::Kind::None) for (const auto& lot : lots) {
        if (lot.id == open || lot.type == Type::Street) continue; // Rua se escolhe pelo trecho, mais abaixo.
        const auto volume = volumeOf(lot);
        // Construção girada é pega no quadro desgirado: o raio gira junto, em torno do centro.
        const bool turned = lot.type == Type::Scenery && lot.angle != 0.;
        const glm::vec3 eye = turned ? volume.center+spin(overlay.eye-volume.center,-lot.angle) : overlay.eye;
        const glm::vec3 dir = turned ? spin(ray,-lot.angle) : ray;
        float depth = reach;
        if (intersects(volume,eye,dir,depth)) {
            if (depth <= Overlay::nearest) continue; // Quem está dentro de um volume não o escolhe.
            reach = depth;
            under = &lot;
        } else if (std::isfinite(surface) && !under) {
            // Parede e telhado ficam por fora do volume: vale a superfície atingida sobre a planta dele.
            const auto at = overlay.eye+ray*surface;
            const glm::vec3 local = turned ? volume.center+spin(at-volume.center,-lot.angle) : at;
            const float top = volume.center.y+volume.half.y;
            const double out = at.y > top ? eaves : shell;
            const Point middle{volume.center.x,volume.center.z}, half{volume.half.x+out,volume.half.z+out};
            if (at.y > 2*ground && contains({local.x,local.z},middle-half,middle+half)) under = &lot;
        }
    }
    // Rua não tem volume: o trecho pego no chão vale se o raio o atinge antes do que já foi escolhido.
    if (clicked && tool == Tool::Select && handle.kind == Handle::Kind::None && ray.y < 0.f) {
        const float t = (ground-overlay.eye.y)/ray.y;
        if (t > 0.f && t < reach) {
            const auto q = overlay.eye+ray*t;
            if (const Lot* street = streetAt({q.x,q.z})) { under = street; reach = t; }
        }
    }
    // O lote é levado pela base sob o ponto pego: numa fachada alta, o chão atrás do cursor está longe
    // demais ou nem existe. Com a base fora da vista, o clique só escolhe.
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
    const bool taken = gesture != Gesture::None || (clicked && (under || handle.kind != Handle::Kind::None || tool != Tool::Select));
    const Lot* picked = chosen;
    const auto ghost = interact({aim,under,handle,probing && (below || tool == Tool::Select),inside && below},district,based,chosen,action);

    shown = chosen;
    if (chosen) {
        box = volumeOf(*chosen);
        if (chosen->type == Type::Scenery) {
            const auto plan = footprint({box.center.x,box.center.z},{box.half.x,box.half.z},chosen->angle);
            prism(overlay,plan,box.center.y-box.half.y,box.center.y+box.half.y,selected,1.8f);
        } else if (chosen->type == Type::Street) {
            // A pista desenhada pelo traçado, e não a caixa em volta da curva.
            boundary(strip(pointsOf(*chosen->line),chosen->width),[&](Point from, Point to) {
                overlay.stroke(spot(from),spot(to),selected,1.8f);
            });
        } else overlay.box(box,selected,1.8f);
        // Alças só do lote que o ponteiro escolheu, e só fora do gesto em curso.
        if (sizable && chosen == picked && !ghost.visible) {
            if (chosen->type == Type::Street) {
                const int vertexHot = handle.kind == Handle::Kind::Vertex ? handle.index : -1;
                const int middleHot = handle.kind == Handle::Kind::Middle ? handle.index : -1;
                streetKnobs(overlay.list,knobs,vertexHot,middleHot);
            } else for (int i = 0; i < 4; ++i) if (seen[i]) {
                const float r = handle.kind == Handle::Kind::Corner && handle.index == i ? 6.f : 4.f;
                overlay.list.AddRectFilled({corners[i].x-r,corners[i].y-r},{corners[i].x+r,corners[i].y+r},selected);
            }
        }
    }
    if (ghost.visible && !ghost.trace.empty()) {
        // Traçado de rua em curso: contorno da pista e juntas com o que já existe.
        boundary(strip(ghost.trace,ghost.width),[&](Point from, Point to) {
            overlay.stroke(spot(from),spot(to),selected,1.8f);
        });
        for (const auto& joint : ghost.joints) overlay.ring(spot(joint),glm::vec3(.4f,0.f,0.f),glm::vec3(0.f,0.f,.4f),selected);
    } else if (ghost.visible) {
        const Point a = ghost.a, b = ghost.b;
        const bool flat = tool == Tool::House || tool == Tool::Street || tool == Tool::Block || !chosen;
        const double height = tool == Tool::Create ? newHeight : flat ? 0. : double(box.center.y+box.half.y);
        const Point middle = (a+b)*.5, half = (b-a)*.5;
        const float top = std::max(ground,float(height));
        prism(overlay,footprint(middle,half,ghost.angle),0.f,top,selected,2.f);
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
    list(text(district.at("open")),district.at("options"));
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
    // Alças na tela: vértices do trecho ou cantos de uma construção sem giro.
    Handle handle;
    std::vector<glm::vec2> knobs;
    std::array<ImVec2,4> corners{};
    if (sizable && chosen->type == Type::Street) {
        for (const auto& v : pointsOf(*chosen->path)) {
            const auto px = map.pixel(v);
            knobs.emplace_back(px.x,px.y);
        }
        if (probing) handle = gripAt(knobs,glm::vec2(io.MousePos.x,io.MousePos.y));
    } else if (sizable && chosen->angle == 0.) {
        for (int i = 0; i < 4; ++i) {
            corners[i] = map.pixel(corner(*chosen,i));
            if (probing && std::hypot(io.MousePos.x-corners[i].x,io.MousePos.y-corners[i].y) <= 9.)
                handle = Handle{Handle::Kind::Corner,i};
        }
    }
    const Lot* picked = chosen;
    const auto ghost = interact({p,under,handle,probing,hovered},district,editable,chosen,action);

    auto& list = map.list;
    list.PushClipRect(map.lo,map.hi,true);
    const double spacing = map.backdrop();
    for (const auto& road : roads) {
        for (const auto& polygon : road.at("walks")) map.fillConvex(polygon,IM_COL32(92,95,92,255));
        for (const auto& polygon : road.at("road")) map.fillConvex(polygon,IM_COL32(54,57,60,255));
        for (const auto& polygon : road.at("medians")) map.fillConvex(polygon,IM_COL32(88,110,84,255));
    }
    const auto dots = [&](const Json& points, double radius, ImU32 color) {
        const float size = std::max(1.5f,float(radius*scale));
        for (const auto& point : points) list.AddCircleFilled(map.pixel(low(point)),size,color,size < 4.f ? 6 : 14);
    };
    // Contorno de polígono girado, em quatro segmentos.
    const auto drawPlan = [&](const std::array<Point,4>& plan, ImU32 color, float width) {
        for (int i = 0; i < 4; ++i) map.line(plan[i],plan[(i+1)&3],color,width);
    };
    // Faixa de rua: um quadrilátero por segmento do trecho, com o contorno da pista por cima.
    const auto ribbon = [&](const std::vector<Point>& center, double width, ImU32 fill, ImU32 edge, float thickness) {
        const Edges edges = strip(center,width);
        for (std::size_t i = 0; i + 1 < edges.left.size(); ++i) {
            const Point quad[4]{edges.left[i],edges.left[i+1],edges.right[i+1],edges.right[i]};
            map.fillConvex(quad,4,fill);
        }
        boundary(edges,[&](Point from, Point to) { map.line(from,to,edge,thickness); });
    };
    for (const auto& lot : lots) {
        if (lot.type != Type::Street) continue;
        const bool on = &lot == chosen;
        if (on || &lot == under) ribbon(pointsOf(*lot.line),lot.width,on ? IM_COL32(32,72,63,190) : 0,
                                        on ? selected : ink,on ? 2.f : 1.f);
        dots(lot.row->at("trees"),1.3,IM_COL32(74,104,72,230));
        dots(lot.row->at("cars"),.9,IM_COL32(120,128,132,255));
        dots(lot.row->at("lamps"),.35,IM_COL32(246,190,104,255));
    }
    const auto title = [&](const Lot& lot, ImU32 color, bool always) {
        const std::string shown(lot.type == Type::Street && !text(field(field(*lot.row,"values"),"name")).empty() ?
                                text(field(field(*lot.row,"values"),"name")) : lot.id);
        const auto size = ImGui::CalcTextSize(shown.c_str());
        if (always || ((lot.b.x-lot.a.x)*scale > size.x+10. && (lot.b.y-lot.a.y)*scale > size.y+6.))
            label(list,map.pixel(lot.type == Type::Street ? halfway(*lot.line) : (lot.a+lot.b)*.5),color,shown.c_str());
    };
    for (const auto& lot : lots) {
        if (lot.type == Type::Street) continue;
        const bool on = &lot == chosen, playable = lot.type == Type::House;
        const ImU32 color = on ? selected : &lot == under ? ink : outline;
        const auto plan = footprint((lot.a+lot.b)*.5,(lot.b-lot.a)*.5,lot.angle);
        map.fillConvex(plan.data(),4,on ? IM_COL32(32,72,63,190) : playable ? IM_COL32(20,42,40,220) :
                       text(lot.row->at("kind")) == "praca" ? IM_COL32(48,62,46,220) : IM_COL32(58,54,50,220));
        if (playable) for (const auto& room : lot.row->at("rooms")) map.rect(low(room),high(room),axes);
        drawPlan(plan,color,on ? 2.f : 1.f);
        if (!playable) {
            // Um traço mostra para que lado a construção olha, já girado junto com ela.
            constexpr Point sides[]{{0,-1},{1,0},{0,1},{-1,0}};
            const Point side = sides[lot.row->at("front").get<int>()&3], half = (lot.b-lot.a)*.5;
            const Point door = (lot.a+lot.b)*.5+turned(side*half,lot.angle);
            const Point across = turned(Point{side.y,side.x}*std::min(1.2,std::min(half.x,half.y)*.6),lot.angle);
            map.line(door-across,door+across,selected,3.f);
        }
    }
    for (const auto& lot : lots) if (&lot != chosen) title(lot,ink,&lot == under);
    if (chosen) {
        title(*chosen,selected,true);
        if (!ghost.visible) map.dimensions(chosen->a,chosen->b,selected);
    }
    // Alças só do lote que o ponteiro escolheu, e só fora do gesto em curso.
    if (chosen && chosen == picked && !ghost.visible) {
        if (chosen->type == Type::Street) {
            const int vertexHot = handle.kind == Handle::Kind::Vertex ? handle.index : -1;
            const int middleHot = handle.kind == Handle::Kind::Middle ? handle.index : -1;
            streetKnobs(list,knobs,vertexHot,middleHot);
        } else if (sizable && chosen->angle == 0.) for (int i = 0; i < 4; ++i) {
            const float r = handle.kind == Handle::Kind::Corner && handle.index == i ? 6.f : 4.f;
            list.AddRectFilled({corners[i].x-r,corners[i].y-r},{corners[i].x+r,corners[i].y+r},selected);
        }
    }
    if (ghost.visible && !ghost.trace.empty()) {
        ribbon(ghost.trace,ghost.width,IM_COL32(120,245,203,45),selected,2.f);
        for (const auto& joint : ghost.joints) list.AddCircle(map.pixel(joint),6,selected,0,2);
    } else if (ghost.visible) {
        const auto plan = footprint((ghost.a+ghost.b)*.5,(ghost.b-ghost.a)*.5,ghost.angle);
        map.fillConvex(plan.data(),4,IM_COL32(120,245,203,45));
        drawPlan(plan,selected,2.f);
        map.dimensions(ghost.a,ghost.b,selected);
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

bool DistrictPanel::slide(const char* label, const std::string& key, double saved, double min, double max, const char* format,
                          double& chosen) {
    float shown = held == key ? heldValue : float(saved);
    ui::label(label);
    ImGui::PushID(key.c_str());
    ImGui::SliderFloat("##valor",&shown,float(min),float(max),format,ImGuiSliderFlags_AlwaysClamp);
    ImGui::PopID();
    if (ImGui::IsItemActive()) { held = key; heldValue = shown; }
    if (!ImGui::IsItemDeactivated()) return false;
    held.clear();
    chosen = std::round(double(shown)*100.)/100.;
    return chosen != std::round(saved*100.)/100.;
}

void DistrictPanel::distances(const Json& district, Json& action) {
    if (!ui::section("Exterior do bairro")) return;
    const auto& saved = district.at("exterior");
    const auto& ranges = district.at("options").at("exterior");
    const auto row = [&](const char* label, const char* key, const char* format, const char* help) {
        const auto& range = ranges.at(key);
        double chosen;
        if (slide(label,std::string("exterior/")+key,saved.contains(key) ? number(saved,key) : range.at(0).get<double>(),
                  range.at(1).get<double>(),range.at(2).get<double>(),format,chosen)) {
            Json next = saved;
            next[key] = key == std::string_view("budget") ? Json(std::lround(chosen)) : Json(chosen);
            action = {{"op","exterior"},{"fields",std::move(next)}};
        }
        ImGui::SetItemTooltip("%s",help);
    };
    row("Visão","view","%.0f m","Até onde o bairro aparece.");
    row("Detalhe","detail","%.2f x","Multiplica as distâncias em que grades, folhas e esquadrias aparecem.");
    row("Objetos pequenos","small","%.0f m","Reduz o alcance do pedrisco e detritos sem interação. Zero conserva o alcance normal de detalhe.");
    row("Memória","budget","%.0f MiB","Memória de vídeo reservada para as ruas e construções carregadas.");
    row("Reverberação","echo","%.2f x","Força do eco exterior em passagens estreitas ou cobertas.");
    if (ui::section("Atmosfera")) {
        Json next = saved;
        if (Finishes::exterior(next,{})) action = {{"op","exterior"},{"fields",std::move(next)}};
    }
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
    const auto& range = options.at("canopy");
    double canopy;
    if (slide("Densidade da copa",std::string(lot.id)+"/canopy",number(row,"canopy"),
              range.at(0).get<double>(),range.at(1).get<double>(),"%.2f x",canopy))
        action = fields(lot.id,"canopy",canopy);
    ImGui::SetItemTooltip("Multiplica as folhas das árvores vistas de perto, sem mudar os galhos.");
}

void DistrictPanel::street(const Lot& lot, const Json& options, Json& action) {
    const auto& values = lot.row->at("values");
    const auto title = text(field(values,"name"));
    ui::label("Nome");
    ImGui::PushID(lot.id.data(),lot.id.data()+lot.id.size());
    if (naming.empty()) name = title;
    inputText("##nome","",name);
    if (ImGui::IsItemActive()) naming = lot.id;
    else if (!naming.empty()) {
        naming.clear();
        if (name != title) action = fields(lot.id,"name",name.empty() ? Json() : Json(name));
    }
    const auto& streetOptions = options.at("street");
    const auto& ranges = streetOptions.at("ranges");
    // Campo numérico com faixa de options.street.ranges; `whole` grava inteiro.
    const auto slider = [&](const char* label, const char* key, const char* format, const char* help, bool whole) {
        double chosen;
        if (slide(label,std::string(lot.id)+"/"+key,number(values,key),ranges.at(key).at(0).get<double>(),
                  ranges.at(key).at(1).get<double>(),format,chosen))
            action = fields(lot.id,key,whole ? Json(std::lround(chosen)) : Json(chosen));
        ImGui::SetItemTooltip("%s",help);
    };
    // Liga/desliga com o rótulo de options.street.toggles.
    const auto toggle = [&](const char* key, const char* help) {
        const std::string label(option(streetOptions.at("toggles"),key));
        bool on = values.at(key).get<bool>();
        if (ui::checkbox(label.c_str(),&on)) action = fields(lot.id,key,Json(on));
        ImGui::SetItemTooltip("%s",help);
    };
    Json next;
    if (choose("Tipo",streetOptions.at("kinds"),values.at("kind"),nullptr,next)) action = fields(lot.id,"kind",next);
    ImGui::SetItemTooltip("Tipo de rua: define os padrões de largura, calçada e mobiliário.");
    if (ui::section("Pista")) {
        slider("Largura","width","%.1f m","Largura da pista.",false);
        slider("Canteiro","median","%.1f m","Faixa central entre os dois sentidos.",false);
        slider("Raio da esquina","corner","%.1f m","Arredondamento onde a rua encontra outra.",false);
        slider("Retorno","turnaround","%.1f m","Raio do retorno na ponta final.",false);
        toggle("marks","Faixas pintadas na pista.");
        toggle("crossings","Faixa de pedestre nas esquinas.");
        if (choose("Piso",streetOptions.at("floors"),values.at("floor"),nullptr,next)) action = fields(lot.id,"floor",next);
        ImGui::SetItemTooltip("Material do asfalto ou calçamento.");
    }
    if (ui::section("Calçada")) {
        slider("Largura","sidewalk","%.2f m","Faixa de pedestre ao lado da pista.",false);
        slider("Altura da guia","curb","%.3f m","Degrau entre a pista e a calçada.",false);
    }
    if (ui::section("Desgaste")) {
        slider("Desgaste","wear","%.2f","Quanto a pista parece gasta.",false);
        slider("Buracos","holes","%.1f por 100 m","Buracos por 100 metros.",false);
        slider("Remendos","patches","%.1f por 100 m","Remendos por 100 metros.",false);
        slider("Bueiros","drains","%.0f m","Distância entre bueiros; 0 não põe nenhum.",false);
    }
    if (ui::section("Postes e verde")) {
        toggle("lamps","Postes com luz na rua.");
        if (values.at("lamps").get<bool>()) {
            slider("Entre postes","spacing","%.0f m","Distância entre um poste e outro.",false);
            slider("Intensidade","power","%.1f","Força da luz.",false);
            slider("Alcance","range","%.1f m","Até onde a luz chega.",false);
            ui::label("Cor da luz");
            const auto& stored = values.at("color");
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
        toggle("trees","Árvores ao longo da calçada.");
        if (values.at("trees").get<bool>()) {
            slider("Entre árvores","planting","%.0f m","Distância entre árvores.",false);
            slider("Densidade da copa","canopy","%.2f x","Multiplica as folhas das árvores vistas de perto, sem mudar os galhos.",false);
        }
        toggle("cars","Carros estacionados na rua.");
    }
    if (ui::section("Mobiliário")) {
        toggle("signs","Placas com o nome da rua.");
        slider("Pontos de ônibus","stops","%.0f","Abrigos de ônibus na rua.",true);
        slider("Orelhões","phones","%.0f","Telefones públicos na calçada.",true);
        slider("Lixeiras","bins","%.0f","Lixeiras na calçada.",true);
        slider("Bancas","kiosks","%.0f","Bancas de jornal e de lanche.",true);
    }
    ImGui::PopID();
}

const char* DistrictPanel::blockBlocked() const {
    const std::string_view prefix = blockId;
    if (prefix.empty()) return "Informe o prefixo dos IDs da quadra.";
    if (prefix.contains('/') || prefix.front() == ' ' || prefix.back() == ' ') return "O prefixo não aceita barras nem espaços nas pontas.";
    if (*blockTemplate) {
        const Lot* model = find(blockTemplate);
        if (!model || model->type != Type::House) return "A casa modelo saiu do bairro. Escolha outra.";
    }
    return "";
}

void DistrictPanel::block() {
    ui::headline(ICON_LAYOUT_GRID,"Nova quadra");
    ImGui::TextWrapped("Clique no chão para colocar o centro. O contorno mostra a área das ruas em volta dos lotes.");
    ImGui::PushID("quadra");
    ui::label("Prefixo");
    ImGui::InputText("##prefixo",blockId,sizeof(blockId));
    ImGui::SetItemTooltip("Começo dos IDs das casas e ruas criadas.");
    ui::label("Casa modelo");
    if (ui::beginCombo("##modelo",*blockTemplate ? blockTemplate : "Casa nova")) {
        if (ImGui::Selectable("Casa nova",!*blockTemplate)) blockTemplate[0] = '\0';
        for (const auto& lot : lots) {
            if (lot.type != Type::House || lot.id.size() >= sizeof(blockTemplate)) continue;
            const std::string id(lot.id);
            if (ImGui::Selectable(id.c_str(),lot.id == blockTemplate)) std::snprintf(blockTemplate,sizeof(blockTemplate),"%s",id.c_str());
        }
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("Opcional. Cada lote recebe uma cópia dela, com o interior.");
    ui::label("Semente");
    ImGui::InputScalar("##semente",ImGuiDataType_U32,&blockSeed);
    ui::label("Colunas e linhas");
    int count[2]{blockCount[0],blockCount[1]};
    if (ImGui::InputInt2("##quantidade",count)) for (int i = 0; i < 2; ++i) blockCount[i] = std::clamp(count[i],1,8);
    ImGui::SetItemTooltip("De 1 a 8 lotes em cada direção.");
    ui::label("Passo X, Z");
    float spacing[2]{blockStep[0],blockStep[1]};
    if (ImGui::InputFloat2("##passo",spacing,"%.2f m"))
        for (int i = 0; i < 2; ++i) if (std::isfinite(spacing[i])) blockStep[i] = std::clamp(spacing[i],6.f,500.f);
    ImGui::SetItemTooltip("De 6 a 500 m entre os centros de dois lotes.");
    ui::label("Largura da rua");
    float wide = blockWidth;
    if (ImGui::InputFloat("##largura",&wide,0.f,0.f,"%.2f m") && std::isfinite(wide)) blockWidth = std::clamp(wide,2.f,20.f);
    ImGui::SetItemTooltip("De 2 a 20 m.");
    ImGui::PopID();
    if (const char* why = blockBlocked(); *why) {
        ImGui::PushStyleColor(ImGuiCol_Text,ui::notice);
        ImGui::TextWrapped(ICON_TRIANGLE_ALERT "  %s",why);
        ImGui::PopStyleColor();
    }
    ImGui::TextWrapped("Depois de gerar, casas e ruas ficam manuais: mudar estes campos não altera o que já foi criado.");
}

void DistrictPanel::inspector(const Lot* chosen, const Json& district, std::string_view open, Json& action) {
    const auto& options = district.at("options");
    if (!naming.empty() && (!chosen || chosen->id != naming)) { // O nome vale mesmo para quem já clicou em outro lugar.
        if (find(naming)) action = fields(std::exchange(naming,{}),"name",name.empty() ? Json() : Json(name));
        naming.clear();
        return;
    }
    if (tool == Tool::House) {
        ui::headline(ICON_HOUSE,"Nova casa");
        ImGui::TextWrapped("Clique no chão para colocar o terreno. A casa nasce sem móveis nem luzes, com portas, "
                           "janelas e dois ambientes para refazer na Planta.");
        if (commit("Criar uma quadra inteira",true)) tool = Tool::Block; // Na cena não há barra de ferramentas do bairro.
        return;
    }
    if (tool == Tool::Block) {
        block();
        return;
    }
    if (tool == Tool::Create) {
        ui::headline(ICON_BOXES,"Nova construção");
        ImGui::TextWrapped("Arraste no chão para desenhar a base. A frente se vira para a rua mais próxima.");
        Json kind;
        if (choose("Tipo",options.at("kinds"),newKind,nullptr,kind)) newKind = kind;
        meters("Altura",newHeight);
        newHeight = std::clamp(newHeight,smallest,60.);
        return;
    }
    if (tool == Tool::Street) {
        ui::headline(ICON_ROUTE,"Nova rua");
        ImGui::TextWrapped("Arraste no chão do começo ao fim da rua. Calçadas, postes, árvores e carros nascem com ela, "
                           "e os cruzamentos se abrem sozinhos.");
        Json kind;
        if (choose("Tipo",options.at("street").at("kinds"),Json(newStreetKind),nullptr,kind)) {
            newStreetKind = kind.get<std::string>();
            newWidth = standard(options.at("street"),newStreetKind,"width").get<double>();
        }
        meters("Largura",newWidth);
        newWidth = std::clamp(newWidth,2.,30.);
        return;
    }
    if (!chosen) {
        ui::headline(ICON_MAP,"Planta do bairro");
        ImGui::TextWrapped("Arraste uma casa, construção ou rua para mudar de lugar. Puxe os cantos para mudar o tamanho.");
        distances(district,action);
        return;
    }
    const bool playable = chosen->type == Type::House;
    const bool road = chosen->type == Type::Street;
    ui::headline(playable ? ICON_HOUSE : road ? ICON_ROUTE : ICON_BLOCKS,std::string(chosen->id).c_str(),
                 playable ? "Casa" : road ? "Rua" : "Construção");
    if (playable) {
        const auto plan = text(chosen->row->at("plan"));
        ImGui::TextWrapped("Planta: %.*s",int(plan.size()),plan.data());
        ImGui::Text("Pavimentos: %d",chosen->row->at("floors").get<int>());
        Json color;
        if (choose("Cor da fachada",options.at("colors"),chosen->row->at("color"),"Padrão (cal)",color)) action = fields(chosen->id,"color",color);
        ImGui::SetItemTooltip("Pinta as paredes externas, as empenas e o muro rebocado. Os cômodos não mudam.");
        if (commit("Abrir esta casa",chosen->id != open,"Esta casa já está aberta.")) action = {{"op","open"},{"id",chosen->id}};
    } else if (chosen->type == Type::Street) street(*chosen,options,action);
    else scenery(*chosen,options,action);
    Values current{chosen->position};
    if (chosen->type == Type::Scenery) {
        const auto& size = chosen->row->at("size");
        current.width = size.at(0);
        current.height = size.at(1);
        current.depth = size.at(2);
    }
    if (!(source == current)) source = value = current;
    heading("Posição");
    meters("X",value.position.x);
    meters("Z",value.position.y);
    if (chosen->type == Type::Scenery) {
        heading("Tamanho");
        meters("Em X",value.width);
        meters("Altura",value.height);
        meters("Em Z",value.depth);
    }
    const bool sized = playable || chosen->type == Type::Street || (value.width > 0. && value.depth > 0. && value.height > 0.);
    if (commit("Aplicar medidas",!(value == source) && finite(value.position) && sized,"Mude uma medida; os tamanhos são maiores que zero.")) {
        action = {{"op","place"},{"id",chosen->id},{"position",coordinates(value.position)}};
        if (chosen->type == Type::Scenery) action["size"] = Json::array({value.width,value.height,value.depth});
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
    region(workspace.outline,"##bairro_lista",scrolling,padding,[&] { list(open,district.at("options")); });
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
