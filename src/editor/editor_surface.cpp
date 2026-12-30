#include "editor.hpp"
#include "../ui/editor_ui.hpp"
#include "../world/finishes.hpp"
#include <imgui.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <set>
#include <string_view>

namespace venn {
using glm::vec2;
using glm::vec3;

namespace {
using Json = nlohmann::json;

// Pavimento do `sheet` tem 3 m; o campo `floor` é o índice do pavimento.
constexpr float storey = 3.f, wallMargin = .1f, pillarRadius = .3f, beamReach = .3f;

enum class Part { Wall, Pillar, Beam, Stair, Room };
struct Found { const Json* row; Part part; };

const char* label(Part part) {
    switch (part) {
        case Part::Wall: return "Parede";
        case Part::Pillar: return "Pilar";
        case Part::Beam: return "Viga";
        case Part::Stair: return "Escada";
        case Part::Room: return "Cômodo";
    }
    return "Elemento";
}

const Json& rows(const Json& sheet, const char* key) {
    static const Json empty = Json::array();
    const auto it = sheet.find(key);
    return it != sheet.end() && it->is_array() ? *it : empty;
}

vec2 point(const Json& value) {
    return {value.at(0).get<float>(), value.at(1).get<float>()};
}

float base(const Json& row) {
    return storey*float(row.value("floor",0.0));
}

// Pavimento do ponto, decidido uma vez: superfície horizontal pertence ao pavimento para onde ela olha
// (piso de y = 3 é do pavimento de cima; teto, do de baixo).
int levelOf(vec3 p, vec3 normal) {
    const float lift = normal.y >= .5f ? wallMargin : normal.y <= -.5f ? -wallMargin : 0.f;
    return int(std::floor((p.y+lift)/storey));
}

int floorOf(const Json& row) {
    return int(row.value("floor",0.0));
}

// Nome de textura que alguma camada oferece como fonte.
bool knownSource(const Json& layers, const std::string& name) {
    if (!layers.is_array()) return false;
    for (int i = 0; i < int(layers.size()); ++i) {
        const auto* source = Finishes::source(layers,i);
        if (source && *source == name) return true;
    }
    return false;
}

// `rect` do sheet é [x0, z0, x1, z1].
bool inRect(const Json& row, vec2 q) {
    const auto& rect = row.at("rect");
    const float x0 = rect.at(0).get<float>(), z0 = rect.at(1).get<float>();
    const float x1 = rect.at(2).get<float>(), z1 = rect.at(3).get<float>();
    return q.x >= std::min(x0,x1) && q.x <= std::max(x0,x1) && q.y >= std::min(z0,z1) && q.y <= std::max(z0,z1);
}

float segmentDistance(vec2 p, vec2 a, vec2 b) {
    const vec2 ab = b-a;
    const float length = glm::dot(ab,ab);
    const float t = length > 0 ? glm::clamp(glm::dot(p-a,ab)/length,0.f,1.f) : 0.f;
    return glm::length(p-(a+ab*t));
}

std::optional<Found> find(const Json& sheet, std::string_view id) {
    if (!sheet.is_object()) return {};
    for (const Json& row : rows(sheet,"walls")) if (row.value("id",std::string()) == id) return Found{&row,Part::Wall};
    for (const Json& row : rows(sheet,"members")) {
        if (row.value("id",std::string()) != id) continue;
        return Found{&row,row.value("kind",std::string()) == "beam" ? Part::Beam : Part::Pillar};
    }
    for (const Json& row : rows(sheet,"stairs")) if (row.value("id",std::string()) == id) return Found{&row,Part::Stair};
    for (const Json& row : rows(sheet,"rooms")) if (row.value("id",std::string()) == id) return Found{&row,Part::Room};
    return {};
}

// Elemento da planta que contém o ponto. Normal horizontal: parede ou pilar mais próximo;
// vertical: viga, escada ou cômodo. Sem elemento, devolve nulo.
std::optional<Found> locate(const Json& sheet, vec3 p, vec3 normal) {
    if (!sheet.is_object()) return {};
    const vec2 q{p.x,p.z};
    const int level = levelOf(p,normal);
    std::optional<Found> best;
    float bestDistance = 0;
    const auto nearest = [&](const Json& row, Part part, float reach) {
        const float distance = segmentDistance(q,point(row.at("a")),point(row.at("b")));
        if (distance > reach || (best && distance >= bestDistance)) return;
        best = Found{&row,part};
        bestDistance = distance;
    };
    if (std::abs(normal.y) < .5f) {
        for (const Json& row : rows(sheet,"walls")) {
            if (floorOf(row) == level) nearest(row,Part::Wall,row.value("thickness",0.0)*.5f+wallMargin);
        }
        for (const Json& row : rows(sheet,"members")) {
            if (row.value("kind",std::string()) == "pillar" && floorOf(row) == level) nearest(row,Part::Pillar,pillarRadius+wallMargin);
        }
        return best;
    }
    // A viga fica na altura do teto do pavimento dela; a faixa vertical basta para achá-la.
    for (const Json& row : rows(sheet,"members")) {
        if (row.value("kind",std::string()) == "beam" && std::abs(p.y-(base(row)+storey)) <= beamReach+wallMargin)
            nearest(row,Part::Beam,beamReach);
    }
    if (best) return best;
    for (const Json& row : rows(sheet,"stairs")) if (floorOf(row) == level && inRect(row,q)) return Found{&row,Part::Stair};
    for (const Json& row : rows(sheet,"rooms")) if (floorOf(row) == level && inRect(row,q)) return Found{&row,Part::Room};
    return {};
}

// Distância do raio ao triângulo, em unidades do raio; negativa quando não acerta.
float hitTriangle(vec3 eye, vec3 ray, vec3 a, vec3 b, vec3 c) {
    const vec3 u = b-a, v = c-a, p = glm::cross(ray,v), d = eye-a;
    const float det = glm::dot(u,p);
    if (std::abs(det) < 1e-10f) return -1;
    const float s = glm::dot(d,p)/det;
    if (s < 0 || s > 1) return -1;
    const vec3 q = glm::cross(d,u);
    const float t = glm::dot(ray,q)/det;
    if (t < 0 || s+t > 1) return -1;
    const float hit = glm::dot(v,q)/det;
    return hit >= .025f ? hit : -1;
}

std::string zoneName(const Room* room, vec3 at) {
    const Zone* zone = room ? room->zone(at) : nullptr;
    return zone ? std::string(zone->name) : std::string();
}

std::string layerTitle(const Json& layers, int layer) {
    if (!layers.is_array() || layer < 0 || std::size_t(layer) >= layers.size() || !layers[layer].is_string()) return "Camada";
    return layers[layer].get<std::string>();
}

} // namespace

bool Editor::chooseSurface(int batch, vec3 eye, vec3 ray, float depth) {
    select(-1);
    surface = {};
    element.clear();
    ambience = {};
    if (batch < 0 || size_t(batch) >= mesh.batches.size()) return false;
    const Batch& box = mesh.batches[batch];
    const uint32_t first = batch ? mesh.batches[batch-1].end : 0;
    // O lote vem do `pick`, então o triângulo é o que fica à mesma profundidade.
    uint32_t found = UINT32_MAX;
    float error = 1e-3f;
    for (uint32_t k = first; k < box.end; k += 3) {
        const auto& a = mesh.vertices[mesh.indices[k]];
        const auto& b = mesh.vertices[mesh.indices[k+1]];
        const auto& c = mesh.vertices[mesh.indices[k+2]];
        const float distance = hitTriangle(eye,ray,a.position,b.position,c.position);
        if (distance < 0 || std::abs(distance-depth) > error) continue;
        error = std::abs(distance-depth);
        found = k;
    }
    if (found == UINT32_MAX) return false;

    const auto& a = mesh.vertices[mesh.indices[found]];
    const auto& b = mesh.vertices[mesh.indices[found+1]];
    const auto& c = mesh.vertices[mesh.indices[found+2]];
    vec3 normal = a.normal+b.normal+c.normal;
    normal = glm::dot(normal,normal) > 0 ? glm::normalize(normal) : glm::normalize(a.normal);
    const vec3 at = eye+ray*depth;
    surface.layer = int(std::lround(a.layer));
    surface.point = at;
    surface.normal = normal;

    if (const auto part = locate(sheet,at,normal)) element = part->row->value("id",std::string());

    // Outros objetos e outros cômodos que usam a mesma camada; o próprio lugar não entra.
    const std::string ownRoom = zoneName(mesh.room,at);
    const int ownObject = batch < int(owners.size()) ? owners[batch] : -1;
    std::set<std::string> names;
    for (size_t b = 0; b < mesh.batches.size(); ++b) {
        const Batch& other = mesh.batches[b];
        if (other.removed() || int(b) == batch) continue;
        const uint32_t begin = b ? mesh.batches[b-1].end : 0;
        bool uses = false;
        for (uint32_t k = begin; k < other.end && !uses; k += 3) uses = std::lround(mesh.vertices[mesh.indices[k]].layer) == surface.layer;
        if (!uses) continue;
        const int owner = b < owners.size() ? owners[b] : -1;
        if (owner >= 0) {
            if (owner != ownObject) names.insert(objects[owner].name());
            continue;
        }
        const std::string room = zoneName(mesh.room,other.center);
        if (!room.empty() && room != ownRoom) names.insert(room);
    }
    surface.shared.assign(names.begin(),names.end());
    return true;
}

void Editor::chooseElement(std::string id) {
    select(-1);
    surface = {};
    element = std::move(id);
    ambience = {};
}

std::optional<Bounds> Editor::elementBounds() const {
    const auto found = find(sheet,element);
    if (!found) return {};
    const Json& row = *found->row;
    const float low = base(row);
    vec2 a{}, b{};
    float reach = 0, bottom = low, top = low+storey;
    switch (found->part) {
        case Part::Wall:
            a = point(row.at("a")); b = point(row.at("b"));
            reach = float(row.value("thickness",0.0))*.5f;
            top = low+float(row.value("height",double(storey)));
            break;
        case Part::Pillar:
            a = point(row.at("a")); b = point(row.at("b"));
            reach = pillarRadius;
            break;
        case Part::Beam:
            a = point(row.at("a")); b = point(row.at("b"));
            reach = beamReach;
            bottom = low+storey-beamReach; top = low+storey+beamReach;
            break;
        case Part::Stair:
        case Part::Room: {
            const auto& rect = row.at("rect");
            a = {rect.at(0).get<float>(),rect.at(1).get<float>()};
            b = {rect.at(2).get<float>(),rect.at(3).get<float>()};
            break;
        }
    }
    const vec2 mid = (a+b)*.5f, half = glm::abs(a-b)*.5f + vec2(reach);
    return Bounds{{mid.x,(bottom+top)*.5f,mid.y},{half.x,(top-bottom)*.5f,half.y}};
}

bool Editor::paint(const std::string& texture) {
    if (surface.layer < 0) {
        notify("Escolha uma superfície da cena para pintar.");
        return false;
    }
    if (!Finishes::editable(layers,surface.layer)) {
        notify("Esta superfície não tem material ajustável.");
        return false;
    }
    if (area()) {
        notify("Abra uma casa para pintar esta superfície.");
        return false;
    }
    if (!Finishes::texture(draft,layers,houses[house],surface.layer,texture)) {
        // Falso também quando a textura já é a atual: recusa só se o nome não existe.
        if (!knownSource(layers,texture)) notify("Essa textura não se aplica a esta superfície.");
        return false;
    }
    request("show",house);
    recordStudio();
    return true;
}

bool Editor::paint(int batch, vec3 eye, vec3 ray, float depth, const std::string& texture) {
    if (!chooseSurface(batch,eye,ray,depth)) {
        notify("Aponte para uma superfície da cena.");
        return false;
    }
    return paint(texture);
}

void Editor::surfaceInspector() {
    if (!element.empty()) {
        const auto found = find(sheet,element);
        ui::title(found ? label(found->part) : "Elemento");
        ImGui::TextWrapped("%s",element.c_str());
        if (ImGui::Button("Editar na Planta")) workspace.space = Space::Plan;
    }
    if (surface.layer < 0) {
        ImGui::TextWrapped("Clique numa superfície da cena para ver o material dela.");
        return;
    }
    if (!ui::section("Material")) return;
    ImGui::TextWrapped("Camada: %s",layerTitle(layers,surface.layer).c_str());
    if (!Finishes::editable(layers,surface.layer)) {
        ImGui::TextWrapped("Esta superfície não tem material ajustável.");
        return;
    }
    if (house < houses.size() && Finishes::material(draft,layers,houses[house],surface.layer)) request("show",house);
    if (surface.shared.empty()) return;
    std::string names;
    const size_t shown = std::min<size_t>(surface.shared.size(),3);
    for (size_t i = 0; i < shown; ++i) names += (i ? ", " : "") + surface.shared[i];
    if (surface.shared.size() > shown) names += " e mais " + std::to_string(surface.shared.size()-shown);
    ImGui::TextWrapped("Este material também aparece em: %s.",names.c_str());
    if (ImGui::IsItemHovered() && surface.shared.size() > shown) {
        std::string all;
        for (size_t i = 0; i < surface.shared.size(); ++i) all += (i ? ", " : "") + surface.shared[i];
        if (ImGui::BeginTooltip()) {
            ImGui::PushTextWrapPos(ui::px(360));
            ImGui::TextUnformatted(all.c_str());
            ImGui::PopTextWrapPos();
            ImGui::EndTooltip();
        }
    }
}

} // namespace venn
