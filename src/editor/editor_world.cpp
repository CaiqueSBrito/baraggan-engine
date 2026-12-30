#include "editor.hpp"
#include "../ui/editor_ui.hpp"
#include "../ui/overlay.hpp"
#include "../render/renderer.hpp"
#include "../platform/text_input.hpp"
#include "../world/height_ray.hpp"
#include "canvas.hpp"
#include <algorithm>
#include <cmath>
#include <limits>

// Mundo único: as categorias de autoria, as regiões, o caminho até uma casa e de volta, e as ações de jogo.
namespace venn {
using glm::vec2;
using glm::vec3;
using namespace ui;
namespace {
struct Category { const char *icon, *name, *what; };
constexpr Category categories[] = { // Mesma ordem de Editor::WorldTool.
    {ICON_BLOCKS,"Construções","Casas e construções; duplo clique entra na casa"},
    {ICON_MOUNTAIN,"Terreno","Relevo: criar, esculpir, camadas e mapa de alturas"},
    {ICON_PALETTE,"Pintura","Materiais do solo, bioma e proteção"},
    {ICON_ROUTE,"Ruas","Traçado, medidas e o perfil no relevo"},
    {ICON_DROPLET,"Água","Rios e lagos"},
    {ICON_TREES,"Vegetação e PCG","Geração por regras e objetos espalhados"},
    {ICON_SCAN,"Regiões","Áreas nomeadas do mundo"},
    {ICON_USERS,"Pessoas","Moradores, vida das ruas e criaturas"},
    {ICON_FLAG,"Ocorrências","Onde cada missão acontece"},
};

// Lotes de casas jogáveis do bairro, com a caixa em XZ do mundo.
struct HouseLot { const std::string& id; vec2 low, high; int floors; };
template<class Visit> void houseLots(const nlohmann::json& district, Visit&& visit) {
    if (district.empty()) return;
    for (const auto& lot : district.at("lots")) {
        if (lot.at("type") != "playable") continue;
        const auto& r = lot.at("rect");
        visit(HouseLot{lot.at("id").get_ref<const std::string&>(),{r.at(0).get<float>(),r.at(1).get<float>()},
                    {r.at(2).get<float>(),r.at(3).get<float>()},lot.value("floors",1)});
    }
}

const nlohmann::json& regionsOf(const nlohmann::json& draft) {
    static const nlohmann::json none = nlohmann::json::object();
    const auto spatial = draft.find("spatial");
    if (spatial == draft.end()) return none;
    const auto regions = spatial->find("regions");
    return regions == spatial->end() ? none : *regions;
}

nlohmann::json box(vec2 a, vec2 b) {
    const auto rounded = [](float v) { return std::round(double(v)*100)/100; };
    const vec2 low = glm::min(a,b), high = glm::max(glm::max(a,b),low+vec2(1));
    return {rounded(low.x),rounded(low.y),rounded(high.x),rounded(high.y)};
}

// Grava ou, com `rect` nulo, apaga uma região do rascunho; chaves vazias somem para não marcar alteração à toa.
void setRegion(nlohmann::json& draft, const std::string& name, nlohmann::json rect) {
    auto& spatial = draft["spatial"];
    auto& regions = spatial["regions"];
    if (rect.is_null()) regions.erase(name);
    else regions[name] = std::move(rect);
    if (regions.empty()) spatial.erase("regions");
    if (spatial.empty()) draft.erase("spatial");
}

bool validName(const std::string& name) {
    return !name.empty() && name.find('/') == name.npos && name.front() != ' ' && name.back() != ' ';
}
} // namespace

bool Editor::brushArmed() const {
    if (!area() || workspace.space != Space::Scene) return false;
    if (!worldProject) return terrainTool.open;
    return (worldTool == WorldTool::Terrain || worldTool == WorldTool::Paint || worldTool == WorldTool::Plants)
        && mesh.room && mesh.room->heightGrid;
}

void Editor::chooseWorldTool(WorldTool next) {
    if (next == worldTool) return;
    worldTool = next;
    select(-1);
    lots.release();
    drawingRegion = false;
    regionStart.reset();
    terrainTool.gesture = false;
    terrainTool.path.clear();
    if (next != WorldTool::Plants) terrainTool.leaveGraph();
    // O pincel de cada categoria: relevo nos primeiros, material e proteção nos dois últimos.
    constexpr int paint = 7;
    if (next == WorldTool::Terrain && terrainTool.tool >= paint) terrainTool.tool = 0;
    if (next == WorldTool::Paint && terrainTool.tool < paint) terrainTool.tool = paint;
}

float Editor::groundHeight(vec2 at) const {
    if (mesh.room && mesh.room->heightGrid)
        if (const auto ground = mesh.room->heightGrid->sample(glm::dvec2(at.x,at.y))) return float(ground->height);
    return 0;
}

std::optional<vec3> Editor::groundHit(vec3 eye, vec3 ray) const {
    if (mesh.room && mesh.room->heightGrid)
        if (const auto hit = heightRay(*mesh.room->heightGrid,eye,ray,1e6f)) return eye+ray*float(hit->distance);
    if (ray.y >= -1e-4f || eye.y <= 0) return {};
    return eye-ray*(eye.y/ray.y);
}

std::string Editor::houseAt(vec3 eye, vec3 ray) const {
    float depth = 1e5f;
    std::optional<vec3> hit;
    if (pick(mesh,eye,ray,depth) >= 0) hit = eye+ray*depth;
    else hit = groundHit(eye,ray);
    std::string found;
    if (!hit) return found;
    const vec2 at{hit->x+viewOrigin.x,hit->z+viewOrigin.z};
    constexpr float eaves = .8f; // Telhado e parede passam da planta do lote.
    houseLots(district,[&](const HouseLot& lot) {
        if (glm::all(glm::greaterThanEqual(at,lot.low-eaves)) && glm::all(glm::lessThanEqual(at,lot.high+eaves))) found = lot.id;
    });
    return found;
}

void Editor::openHouse(const std::string& id) { visit({{"source",source},{"casa",id}}); }
void Editor::leaveHouse() { visit({{"source",source},{"casa",nullptr}}); }

void Editor::frameHouse(View& view) {
    houseLots(district,[&](const HouseLot& lot) {
        if (area() || lot.id != houses[house]) return;
        const vec2 half = (lot.high-lot.low)*.5f, middle = (lot.high+lot.low)*.5f-vec2(viewOrigin.x,viewOrigin.z);
        const float height = 3.f*float(std::max(1,lot.floors));
        const vec3 center{middle.x,height*.5f,middle.y};
        constexpr float slope = .6f; // Inclinação em radianos.
        vec2 way{view.forward.x,view.forward.z};
        way = glm::length(way) > 1e-3f ? glm::normalize(way) : vec2(0,1);
        view.forward = {way.x*std::cos(slope),-std::sin(slope),way.y*std::cos(slope)};
        const float radius = glm::length(vec3(half.x,height*.5f,half.y));
        view.eye = center-view.forward*(radius*1.3f/std::tan(glm::radians(mesh.fov)*.5f));
    });
}

std::string Editor::campaignBlocked() const {
    return modified() ? "Salve antes de jogar. O preparo é automático." :
           occurrences.campaigning() ? "A campanha de teste já está aberta." : "";
}

void Editor::testCampaign(Json action) {
    if (const auto why = campaignBlocked(); !why.empty()) return notify(why);
    if (blockedPlay()) return;
    action["op"] = "campaign";
    if (request("occurrence",house,action))
        notify("Abrindo a campanha de teste em outra janela. Acompanhe em Tarefas.");
}

void Editor::playWorld() {
    if (!worldProject) return play();
    testCampaign({{"modo","novo"}});
}

void Editor::playFromCamera(const View& view) {
    if (!worldProject) return play(&view);
    const vec3 from = view.eye+viewOrigin;
    testCampaign({{"modo","novo"},{"inicio",{from.x,from.z,glm::degrees(std::atan2(view.forward.x,view.forward.z))}}});
}

void Editor::continueCampaign() { testCampaign({{"modo","continuar"}}); }

void Editor::worldList(View& view) {
    if (workspace.outline.size.x <= 0) return;
    ImGui::SetNextWindowPos(workspace.outline.at);
    ImGui::SetNextWindowSize(workspace.outline.size);
    ImGui::Begin("##mundo",nullptr,fixed & ~ImGuiWindowFlags_NoScrollbar);
    title("Mundo");
    for (int i = 0; i < int(std::size(categories)); ++i) {
        if (row(categories[i].name,int(worldTool) == i,{.icon = categories[i].icon})) chooseWorldTool(WorldTool(i));
        ImGui::SetItemTooltip("%s",categories[i].what);
    }
    ImGui::Dummy({0,px(4)});
    if (ImGui::BeginChild("##do_mundo")) switch (worldTool) {
    case WorldTool::Buildings:
    case WorldTool::Streets: lots.items(district); break;
    case WorldTool::Regions: {
        group("Regiões");
        const auto& regions = regionsOf(draft);
        for (const auto& [name,rect] : regions.items())
            if (row(name.c_str(),region == name,{.icon = ICON_SCAN})) {
                region = regionName = name;
                drawingRegion = false;
            }
        if (regions.empty()) ImGui::TextDisabled("Nenhuma região.");
        break;
    }
    case WorldTool::People: {
        group("Casas");
        const auto npcs = draft.find("npcs");
        houseLots(district,[&](const HouseLot& lot) {
            const auto prefix = lot.id+"/";
            int living = 0;
            if (npcs != draft.end()) for (const auto& [id,npc] : npcs->items()) living += id.starts_with(prefix);
            const auto count = std::to_string(living);
            if (row(("Casa "+lot.id).c_str(),false,{.icon = ICON_HOUSE,.note = count.c_str()})) openHouse(lot.id);
            ImGui::SetItemTooltip("Abrir a casa para editar quem mora nela");
        });
        break;
    }
    case WorldTool::Occurrences: {
        group("Ocorrências");
        const auto open = occurrences.opened();
        for (const auto& choice : occurrences.choices())
            if (row(choice.label.c_str(),choice.id == open,{.icon = ICON_FLAG})) {
                perform(occurrences.choose(choice.id));
                go(Space::Occurrences);
                if (occurrences.opened() == choice.id) occurrences.begin(view.eye,view.forward);
            }
        break;
    }
    default: break;
    }
    ImGui::EndChild();
    ImGui::End();
}

void Editor::regionInspector(View& view) {
    const auto& regions = regionsOf(draft);
    if (!region.empty() && !regions.contains(region)) region.clear();
    headline(ICON_SCAN,region.empty() ? "Regiões" : region.c_str(),region.empty() ? "" : "Região do mundo");
    if (region.empty()) {
        ImGui::PushTextWrapPos();
        ImGui::TextColored(skin::soft,drawingRegion ? "Arraste no chão do mundo de um canto ao outro." :
                                                     "Escolha uma região na lista ou na cena, ou desenhe outra.");
        ImGui::PopTextWrapPos();
        if (primary(drawingRegion ? "Cancelar desenho" : ICON_PLUS "  Nova região",{-FLT_MIN,0})) drawingRegion = !drawingRegion;
        return;
    }
    label("Nome");
    ImGui::PushID(region.c_str());
    inputText("##nome","Nome da região",regionName);
    const bool renamed = ImGui::IsItemDeactivatedAfterEdit();
    ImGui::PopID();
    if (renamed && regionName != region) {
        if (!validName(regionName) || regions.contains(regionName)) {
            notify("Use um nome novo, sem barras nem espaços nas pontas.");
            regionName = region;
        } else {
            Json rect = regions.at(region);
            setRegion(draft,region,nullptr);
            setRegion(draft,regionName,std::move(rect));
            region = regionName;
            recordStudio();
        }
        return;
    }
    const Json& rect = regionsOf(draft).at(region);
    vec2 low{rect.at(0).get<float>(),rect.at(1).get<float>()}, high{rect.at(2).get<float>(),rect.at(3).get<float>()};
    label("Canto mínimo X, Z");
    bool changed = ImGui::DragFloat2("##minimo",&low.x,.1f,0,0,"%.2f m");
    label("Canto máximo X, Z");
    changed |= ImGui::DragFloat2("##maximo",&high.x,.1f,0,0,"%.2f m");
    ImGui::Text("Tamanho  %.1f x %.1f m",double(high.x-low.x),double(high.y-low.y));
    if (changed) setRegion(draft,region,box(low,high));
    if (ui::choice(drawingRegion ? "Cancelar desenho" : "Redesenhar no mapa",drawingRegion)) drawingRegion = !drawingRegion;
    ImGui::SameLine();
    if (ImGui::Button("Ver")) {
        const vec2 middle = (low+high)*.5f;
        view.eye = vec3(middle.x,groundHeight(middle),middle.y)-view.forward*std::max({high.x-low.x,high.y-low.y,8.f});
    }
    if (ImGui::Button(ICON_PLUS "  Nova região",{-FLT_MIN,0})) {
        region.clear();
        drawingRegion = true;
        return;
    }
    redButton();
    const bool removed = ImGui::Button(ICON_TRASH_2 "  Remover região",{-FLT_MIN,0});
    ImGui::PopStyleColor(4);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Apaga só o nome da área; o que está nela fica.");
    if (removed) {
        setRegion(draft,region,nullptr);
        region.clear();
        recordStudio();
    }
}

void Editor::worldInspector(View& view) {
    if (itemInspector()) return;
    const auto category = categories[int(worldTool)];
    const auto chosenStreet = [&] {
        if (district.empty() || lots.chosen().empty()) return;
        lifeSection(true);
    };
    switch (worldTool) {
    case WorldTool::Buildings: {
        headline(category.icon,category.name);
        if (primary(ICON_HOUSE "  Nova casa",{-FLT_MIN,0})) lots.begin(DistrictPanel::Start::House);
        if (ImGui::Button(ICON_BLOCKS "  Construção de cenário",{-FLT_MIN,0})) lots.begin(DistrictPanel::Start::Scenery);
        ImGui::PushTextWrapPos();
        ImGui::TextDisabled("Para repetir uma planta, escolha a casa e use Duplicar. Duplo clique na casa entra nela.");
        ImGui::PopTextWrapPos();
        reshape(lots.properties(district));
        ambientSection(view);
        break;
    }
    case WorldTool::Streets:
        headline(category.icon,category.name);
        if (primary(ICON_PLUS "  Nova rua",{-FLT_MIN,0})) lots.begin(DistrictPanel::Start::Street);
        reshape(lots.properties(district));
        chosenStreet();
        terrainPanel(true,Ground::Streets);
        break;
    case WorldTool::Terrain: terrainPanel(true,Ground::Terrain); break;
    case WorldTool::Paint: terrainPanel(true,Ground::Paint); break;
    case WorldTool::Water: terrainPanel(true,Ground::Water); break;
    case WorldTool::Plants: terrainPanel(true,Ground::Plants); break;
    case WorldTool::Regions: regionInspector(view); break;
    case WorldTool::People:
        headline(category.icon,category.name);
        ImGui::PushTextWrapPos();
        ImGui::TextDisabled("Os moradores pertencem às casas: abra uma na lista. Aqui ficam as ruas e as criaturas soltas.");
        ImGui::PopTextWrapPos();
        lifeSection(false);
        previewSection();
        creaturesSection(view);
        break;
    case WorldTool::Occurrences:
        headline(category.icon,category.name);
        ImGui::PushTextWrapPos();
        ImGui::TextColored(skin::soft,"Clique num marcador do mapa ou num item da lista para abrir a ocorrência.");
        ImGui::PopTextWrapPos();
        if (primary(ICON_PLUS "  Nova ocorrência aqui",{-FLT_MIN,0})) {
            go(Space::Occurrences);
            perform({{"op","new"}});
        }
        if (ImGui::Button("Abrir a aba Ocorrências",{-FLT_MIN,0})) go(Space::Occurrences);
        break;
    }
}

bool Editor::worldViewport(View& view, const Overlay& overlay, vec3 ray) {
    const bool mundo = worldScene();
    const bool missions = worldProject && (workspace.space == Space::Occurrences ||
                                           (mundo && worldTool == WorldTool::Occurrences));
    if (!mundo && !missions) return false;
    const auto& io = ImGui::GetIO();
    const bool inside = over(io.MousePos) && !io.WantCaptureMouse;
    const bool clicked = inside && ImGui::IsMouseClicked(0);
    // Retângulo em XZ do mundo, acompanhando o relevo.
    const auto outline = [&](vec2 low, vec2 high, ImU32 color, float width) {
        low -= vec2(viewOrigin.x,viewOrigin.z);
        high -= vec2(viewOrigin.x,viewOrigin.z);
        constexpr int steps = 24;
        const vec2 corners[]{low,{high.x,low.y},high,{low.x,high.y}};
        const auto spot = [&](vec2 p) { return vec3(p.x,groundHeight(p)+.15f,p.y); };
        for (int side = 0; side < 4; ++side) for (int k = 0; k < steps; ++k)
            overlay.stroke(spot(glm::mix(corners[side],corners[(side+1)%4],float(k)/steps)),
                           spot(glm::mix(corners[side],corners[(side+1)%4],float(k+1)/steps)),color,width);
    };
    const auto caption = [&](vec2 at, ImU32 color, const std::string& text) {
        const vec2 local = at-vec2(viewOrigin.x,viewOrigin.z);
        if (ImVec2 p; overlay.project({local.x,groundHeight(local)+.3f,local.y},p))
            mapview::label(overlay.list,p,color,text.c_str());
    };
    const ImU32 faint = IM_COL32(190,220,205,170), strong = ImGui::GetColorU32(accent);
    bool taken = false;
    if (mundo && worldTool == WorldTool::Regions) {
        const auto hit = groundHit(view.eye,ray);
        const auto ground = [&] { return vec2(hit->x+viewOrigin.x,hit->z+viewOrigin.z); };
        if (ImGui::IsKeyPressed(ImGuiKey_Escape,false)) {
            drawingRegion = false;
            regionStart.reset();
        }
        if (drawingRegion && clicked && hit) {
            regionStart = regionEnd = ground();
            taken = true;
        } else if (clicked && hit) {
            // A menor região sob o ponto: as de dentro continuam alcançáveis.
            float best = std::numeric_limits<float>::max();
            const vec2 at = ground();
            std::string found;
            for (const auto& [name,rect] : regionsOf(draft).items()) {
                const vec2 low{rect.at(0).get<float>(),rect.at(1).get<float>()}, high{rect.at(2).get<float>(),rect.at(3).get<float>()};
                const float size = (high.x-low.x)*(high.y-low.y);
                if (size < best && glm::all(glm::greaterThanEqual(at,low)) && glm::all(glm::lessThanEqual(at,high))) {
                    best = size;
                    found = name;
                }
            }
            region = regionName = found;
            taken = !found.empty();
        }
        if (regionStart) {
            taken = true;
            if (hit) regionEnd = ground();
            outline(glm::min(*regionStart,*regionEnd),glm::max(*regionStart,*regionEnd),strong,2);
            if (!ImGui::IsMouseDown(0)) {
                if (region.empty()) {
                    for (size_t n = regionsOf(draft).size()+1;; ++n) {
                        region = "regiao-"+std::to_string(n);
                        if (!regionsOf(draft).contains(region)) break;
                    }
                    regionName = region;
                }
                setRegion(draft,region,box(*regionStart,*regionEnd));
                recordStudio();
                regionStart.reset();
                drawingRegion = false;
            }
        }
        for (const auto& [name,rect] : regionsOf(draft).items()) {
            const vec2 low{rect.at(0).get<float>(),rect.at(1).get<float>()}, high{rect.at(2).get<float>(),rect.at(3).get<float>()};
            outline(low,high,name == region ? strong : faint,name == region ? 2.f : 1.3f);
            caption((low+high)*.5f,name == region ? strong : faint,name);
        }
    }
    if (mundo && worldTool == WorldTool::Buildings && inside && ImGui::IsMouseDoubleClicked(0))
        if (const auto id = houseAt(view.eye,ray); !id.empty()) {
            openHouse(id);
            return true;
        }
    if (missions) {
        std::string chosen;
        float closest = 16;
        for (const auto& pin : occurrences.pins()) {
            ImVec2 p;
            if (!overlay.project(pin.point,p)) continue;
            overlay.list.AddCircleFilled(p,7,IM_COL32(8,16,23,200));
            overlay.list.AddCircle(p,7,IM_COL32(220,195,154,240),0,1.6f);
            mapview::label(overlay.list,{p.x,p.y+px(14)},IM_COL32(220,195,154,240),pin.label.c_str());
            const float distance = std::hypot(p.x-io.MousePos.x,p.y-io.MousePos.y);
            if (clicked && distance < closest) {
                closest = distance;
                chosen = pin.id;
            }
        }
        if (!chosen.empty()) {
            go(Space::Occurrences);
            perform(occurrences.choose(chosen));
            return true;
        }
        const auto linked = occurrences.linkedHouses();
        houseLots(district,[&](const HouseLot& lot) {
            const bool on = std::ranges::find(linked,lot.id) != linked.end();
            if (on) outline(lot.low,lot.high,strong,2);
            else if (occurrences.linking()) outline(lot.low,lot.high,faint,1);
            if (on || occurrences.linking()) caption((lot.low+lot.high)*.5f,on ? strong : faint,"Casa "+lot.id);
        });
        if (occurrences.linking() && clicked)
            if (const auto id = houseAt(view.eye,ray); !id.empty()) {
                occurrences.toggleHouse(id);
                return true;
            }
    }
    return taken;
}
} // namespace venn
