#include "editor.hpp"
#include "../ui/editor_ui.hpp"
#include "../world/outdoors.hpp"
#include "../world/height_ray.hpp"
#include "../ui/overlay.hpp"
#include "../render/renderer.hpp"
#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <string_view>

namespace venn {
using glm::vec2;
using glm::vec3;
using namespace ui;

// Lote mais próximo depois de `after`; inclui a arquitetura. A parede não tem dono editável:
// não selecionar móveis através dela.
static int pickAfter(const EditMesh& mesh, vec3 eye, vec3 ray, float after, float& depth) {
    int closest = -1;
    uint32_t begin = 0;
    for (size_t i = 0; i < mesh.batches.size(); ++i) {
        const Batch& box = mesh.batches[i];
        uint32_t first = begin;
        begin = box.end;
        if (box.skipped()) continue;
        float near = after, far = depth;
        for (int a = 0; a < 3; ++a) {
            float distance = box.center[a]-eye[a];
            if (std::abs(ray[a]) < 1e-7f) {
                if (std::abs(distance) > box.half[a]) { far = -1; break; }
                continue;
            }
            float t = distance/ray[a], r = box.half[a]/std::abs(ray[a]);
            near = std::max(near,t-r);
            far = std::min(far,t+r);
        }
        if (near > far) continue;
        auto point = [&](uint32_t k) { return mesh.vertices[mesh.indices[k]].position; };
        for (uint32_t k = first; k < box.end; k += 3) {
            vec3 a = point(k), u = point(k+1)-a, v = point(k+2)-a;
            vec3 p = cross(ray,v), d = eye-a;
            float det = dot(u,p);
            if (std::abs(det) < 1e-10f) continue;
            float s = dot(d,p)/det;
            if (s < 0 || s > 1) continue;
            vec3 q = cross(d,u);
            float t = dot(ray,q)/det;
            if (t < 0 || s+t > 1) continue;
            float hit = dot(v,q)/det;
            if (hit >= after && hit < depth) {
                depth = hit;
                closest = int(i);
            }
        }
    }
    return closest;
}

int pick(const EditMesh& mesh, vec3 eye, vec3 ray, float& depth) { return pickAfter(mesh,eye,ray,.025f,depth); }

// Nome legível do som do passo: step_ground e step_tile têm nome próprio; os demais, o ID sem prefixo nem sublinhados.
static std::string stepLabel(std::string_view step) {
    if (step == "step_ground") return "Terra";
    if (step == "step_tile") return "Piso";
    if (step.starts_with("step_")) step.remove_prefix(5);
    std::string name(step);
    std::ranges::replace(name,'_',' ');
    if (!name.empty() && name[0] >= 'a' && name[0] <= 'z') name[0] += 'A'-'a';
    return name;
}

Bounds Editor::extent(const Object& o) const {
    if (o.point()) return {{o.pose[0],o.pose[1],o.pose[2]},vec3(.12f)};
    if (o.isEmpty) return {{o.pose[0],o.pose[1]+.35f,o.pose[2]},{.25f,.35f,.25f}};
    if (o.isNpc) return {{o.pose[0],o.pose[1]+o.npcHeight*.5f,o.pose[2]},{o.npcRadius,o.npcHeight*.5f,o.npcRadius}};
    if (o.instance >= 0) return mesh.studio->instances[o.instance].bounds;
    if (o.isSwitch) return o.switchBox;
    vec3 lo(INFINITY), hi(-INFINITY);
    for (auto& b : mesh.batches.subspan(o.range.batch,o.range.count)) {
        lo = glm::min(lo,b.center-b.half);
        hi = glm::max(hi,b.center+b.half);
    }
    return {(lo+hi)*.5f,(hi-lo)*.5f};
}

bool Editor::over(ImVec2 mouse) const { return canvas.contains(mouse); }

// Prévia onde a cena aparece: centro da janela, planta ou grafo. Fora da edição, a janela toda.
Area Editor::sceneArea() const {
    Area area{{0,0},ImGui::GetIO().DisplaySize};
    switch (workspace.space) {
    case Space::Scene:
    case Space::Occurrences:
    case Space::Test: area = workspace.center; break;
    case Space::Help:
    case Space::Intelligence:
    case Space::Creatures: area = {}; break; // O painel ocupa a vista.
    case Space::Plan: area = districtMap ? Area{} : plan.preview(workspace); break;
    case Space::Blueprint: area = graph.preview(workspace); break;
    case Space::Play: break;
    }
    area.at = {std::round(area.at.x),std::round(area.at.y)};
    area.size = {std::round(area.size.x),std::round(area.size.y)};
    return area;
}

// Decide a área da cena e mostra a imagem dela no fundo. A área só muda com o mouse solto, para
// o recorte não andar enquanto se arrasta uma peça.
void Editor::frameScene(View& view) {
    const auto& io = ImGui::GetIO();
    if (mode != Editing) {
        canvas = {{0,0},io.DisplaySize};
        canvasWindow = {};
        view.area = {};
        return;
    }
    const bool changed = canvasSpace != workspace.space || canvasWindow.x != io.DisplaySize.x || canvasWindow.y != io.DisplaySize.y;
    if (changed || (!ImGui::IsMouseDown(ImGuiMouseButton_Left) && !workspace.resizing)) {
        canvas = sceneArea();
        canvasSpace = workspace.space;
        canvasWindow = io.DisplaySize;
    }
    if (canvas.size.x < 1 || canvas.size.y < 1) {
        view.area = {16,16};
        return;
    }
    view.area = {uint32_t(std::lround(canvas.size.x*io.DisplayFramebufferScale.x)),
                 uint32_t(std::lround(canvas.size.y*io.DisplayFramebufferScale.y))};
    ImGui::GetBackgroundDrawList()->AddImage(ImTextureID(renderer->picture()),canvas.at,{canvas.at.x+canvas.size.x,canvas.at.y+canvas.size.y});
}

// Peças escondidas na vista do editor: o lote sai do desenho e da oclusão, sem sair da cena.
void Editor::applyHidden() {
    bool moved = false;
    for (const auto& o : objects) {
        if (o.loose()) continue;
        const bool off = mode == Editing && hidden.count(o.id) > 0;
        if (o.instance >= 0) {
            auto& instance = mesh.studio->instances[o.instance];
            const bool unseen = off || instance.concealed;
            if (instance.hidden != unseen) { instance.hidden = unseen; moved = true; }
        }
        for (uint32_t i = o.range.batch; i < o.range.batch+o.range.count; ++i) {
            auto& flags = mesh.batches[i].flags;
            const uint32_t next = off ? flags|Batch::Hidden : flags&~Batch::Hidden;
            if (next != flags) { flags = next; moved = true; }
        }
    }
    if (moved) mesh.studio->changed = true;
}

// Acertos do raio, do mais perto ao mais longe, um por objeto. Parede e lote sem dono param o raio;
// sem `all`, o primeiro lote também para, como num clique comum.
std::vector<Editor::Hit> Editor::sceneHits(vec3 eye, vec3 ray, bool all) const {
    std::vector<Hit> out;
    float from = .025f;
    for (;;) {
        float depth = 80.f;
        const int batch = pickAfter(mesh,eye,ray,from,depth);
        if (batch < 0) break;
        from = depth+1e-3f;
        const int owner = owners[batch];
        if (owner >= 0 && locked.count(objects[owner].id)) continue;
        out.push_back({owner,batch,depth});
        if (owner < 0 || !all) break;
    }
    float cap = 80.f;
    if (!out.empty() && (!all || out.back().object < 0)) cap = out.back().depth;
    for (size_t i = bakedCount; i < objects.size(); ++i) {
        const Object& o = objects[i];
        if (hidden.count(o.id) || locked.count(o.id)) continue;
        // Lâmpada e som ficam dentro do objeto que os emite: vale o clique até 30 cm atrás da superfície.
        float depth = cap+(o.point() ? .3f : 0.f);
        if (intersects(extent(o),eye,ray,depth)) out.push_back({int(i),-1,depth});
    }
    std::stable_sort(out.begin(),out.end(),[](const Hit& a, const Hit& b) { return a.depth < b.depth; });
    std::vector<Hit> kept;
    for (const Hit& h : out) {
        auto same = std::find_if(kept.begin(),kept.end(),[&](const Hit& k) { return h.object >= 0 && k.object == h.object; });
        if (same == kept.end()) kept.push_back(h);
        else if (same->batch < 0) same->batch = h.batch;
    }
    return kept;
}

// Clique comum: alça sob o mouse tem prioridade; senão escolhe o objeto ou a superfície.
void Editor::press(const View& view, vec3 ray) {
    const auto& io = ImGui::GetIO();
    if (grip >= 0) {
        startGrip(view.eye,ray);
        return;
    }
    const auto found = sceneHits(view.eye,ray,false);
    if (found.empty()) {
        select(-1);
        return;
    }
    const Hit top = found.front();
    if (top.object < 0) {
        chooseSurface(top.batch,view.eye,ray,top.depth);
        return;
    }
    select(top.object,io.KeyCtrl);
    const std::string& id = objects[top.object].id;
    if (ImGui::IsMouseDoubleClicked(0) && draft.contains("bindings") && draft.at("bindings").contains(id)) {
        openBlueprint(id);
        return;
    }
    if (selected < 0 || io.KeyCtrl || objects[selected].isSwitch) return;
    grip = 5;
    dragging = true;
    anchor = view.eye+ray*top.depth;
    start = objects[selected].pose;
}

// Solta um item da biblioteca onde o raio cai. Material e blueprint pedem superfície ou objeto.
void Editor::drop(const ImGuiPayload& payload, const View& view, vec3 ray) {
    const auto found = sceneHits(view.eye,ray,false);
    const auto surface = std::find_if(found.begin(),found.end(),[](const Hit& h) { return h.batch >= 0; });
    const float depth = surface == found.end() ? 2.f : surface->depth;
    const std::string name = static_cast<const char*>(payload.Data);
    const vec3 at = view.eye+ray*depth;
    if (payload.IsDataType("VENN_MODEL") || payload.IsDataType("VENN_PREFAB")) {
        arrange({{"op",payload.IsDataType("VENN_MODEL") ? "place" : "instantiate"},{"name",name}},at);
    } else if (payload.IsDataType("VENN_SOUND")) {
        arrange({{"op","create_sound"},{"position",Json::array({at.x,at.y,at.z})},{"clip",name}},at);
    } else if (payload.IsDataType("VENN_MATERIAL")) {
        if (surface == found.end() || surface->object >= 0) notify("O material se solta em parede, piso ou teto.");
        else paint(surface->batch,view.eye,ray,surface->depth,name);
    } else if (payload.IsDataType("VENN_BLUEPRINT") || payload.IsDataType("VENN_READY")) {
        if (payload.IsDataType("VENN_READY") && offerRule(name)) return;
        if (found.empty() || found.front().object < 0) notify("Solte o blueprint sobre um objeto.");
        else if (payload.IsDataType("VENN_READY")) useReady(objects[found.front().object].id,name);
        else bindBlueprint(objects[found.front().object].id,name);
    } else if (payload.IsDataType("VENN_SPECIES")) placeCreature(name,at);
    else if (payload.IsDataType("VENN_CHARACTER")) placeCharacter(name,at,view);
}

void Editor::overview(View& view) {
    auto volumes = lots.volumes(district);
    if (const auto region = district.find("preview"); region != district.end()) {
        const auto [x,z,radius] = region->get<std::array<float,3>>();
        std::erase_if(volumes,[&](const Bounds& box) {
            const float dx = std::max(0.f,std::abs(box.center.x-x)-box.half.x);
            const float dz = std::max(0.f,std::abs(box.center.z-z)-box.half.z);
            return dx*dx+dz*dz > radius*radius;
        });
    }
    if (volumes.empty()) return;
    constexpr float slope = .75f, fill = .46f; // Inclinação em radianos e parcela do quadro para cada lado do centro.
    const auto size = canvas.size.x > 1 && canvas.size.y > 1 ? canvas.size : ImGui::GetIO().DisplaySize;
    const vec3 flat = normalize(vec3(view.forward.x,0,view.forward.z)+vec3(0,0,-1e-4f));
    const vec3 forward = flat*std::cos(slope)-vec3(0,std::sin(slope),0);
    const vec3 right = normalize(cross(forward,vec3(0,1,0))), up = cross(right,forward);
    const float focal = size.y*.5f/std::tan(glm::radians(mesh.fov)*.5f);
    vec3 low = volumes.front().center, high = low;
    for (const auto& box : volumes) low = glm::min(low,box.center-box.half), high = glm::max(high,box.center+box.half);
    const vec3 middle = (low+high)*.5f;
    float distance = 0;
    for (const auto& box : volumes) for (int i = 0; i < 8; ++i) {
        const vec3 q = box.center+box.half*vec3(i&1 ? 1 : -1,i&2 ? 1 : -1,i&4 ? 1 : -1)-middle;
        distance = std::max(distance,std::max(std::abs(dot(q,right))/size.x,std::abs(dot(q,up))/size.y)*focal/fill-dot(q,forward));
    }
    view.forward = forward;
    view.eye = middle-forward*distance;
}

// Enquadra o objeto escolhido, o elemento, a superfície ou o lote; sem nada, o bairro aberto.
void Editor::focus(View& view) {
    Bounds box;
    if (selected >= 0) box = extent(objects[selected]);
    else if (const auto bounds = elementBounds()) box = *bounds;
    else if (surface.layer >= 0) box = {surface.point,vec3(.25f)};
    else if (const auto* lot = lots.chosenBounds()) box = *lot;
    else {
        if (area()) overview(view);
        return;
    }
    // A esfera da caixa cabe em 35% do menor lado da área.
    const float side = std::max(1.f,std::min(canvas.size.x,canvas.size.y));
    const float distance = glm::length(box.half)*canvas.size.y*.5f/(std::tan(glm::radians(mesh.fov)*.5f)*side*.35f);
    view.eye = box.center-view.forward*std::max(.6f,distance);
}

// O ponto cai dentro da área da cena, com a mesma projeção de `project`; `margin` é a parcela descontada de cada lado.
static bool framed(const View& view, const Area& area, float fov, vec3 p, float margin) {
    const vec3 right = normalize(cross(view.forward,vec3(0,1,0))), up = cross(right,view.forward);
    const float focal = area.size.y*.5f/std::tan(glm::radians(fov)*.5f);
    const vec3 q = p-view.eye;
    const float z = dot(q,view.forward);
    if (z < .5f) return false;
    const float x = area.middle().x+dot(q,right)*focal/z;
    const float y = area.middle().y-dot(q,up)*focal/z;
    return x >= area.at.x+margin*area.size.x && x <= area.at.x+(1.f-margin)*area.size.x &&
           y >= area.at.y+margin*area.size.y && y <= area.at.y+(1.f-margin)*area.size.y;
}

// Ponto de criação: o raio central da câmera cruza o piso do cômodo; se a câmera olha para o
// horizonte, testa distâncias horizontais de 2,2 a 6 m. Aceita o primeiro ponto que está num
// cômodo e cai na faixa visível da tela.
bool Editor::spawnPoint(const View& view, vec3& out) const {
    auto onScreen = [&](const vec3& p) { return framed(view,canvas,mesh.fov,p,.1f); };
    auto tryPoint = [&](vec3 p) {
        const auto* zone = mesh.room->zone(vec3(p.x,view.eye.y,p.z));
        if (!zone) return false;
        p.y = zone->floor;
        if (!onScreen(p)) return false;
        out = p;
        return true;
    };
    // Sem zonas (vista de área): a peça atingida pelo raio para baixo ou à frente.
    if (mesh.room->zones.empty()) {
        for (const vec3 ray : {vec3(0,-1,0), normalize(view.forward)}) {
            float depth = 80.f;
            if (pick(mesh,view.eye,ray,depth) < 0) continue;
            out = view.eye+ray*depth;
            return true;
        }
        return false;
    }
    const vec3 fwd = normalize(view.forward);
    if (fwd.y < -.05f) {
        if (const auto* eyeZone = mesh.room->zone(view.eye))
            if (tryPoint(view.eye+fwd*((view.eye.y-eyeZone->floor)/-fwd.y))) return true;
    }
    vec3 horiz(fwd.x,0.f,fwd.z);
    const float len = glm::length(horiz);
    horiz = len > 1e-4f ? horiz/len : vec3(0.f,0.f,1.f);
    for (float t = 2.2f; t <= 6.f; t += .4f)
        if (tryPoint(view.eye+horiz*t)) return true;
    return false;
}

// Ponto de um objeto vazio: o chão escolhido com um clique, se ainda está à vista; senão o centro da vista,
// fora de casa ou num cômodo.
bool Editor::objectPoint(const View& view, vec3& out) const {
    const auto reach = [&](vec3 ray) {
        float depth = outlook;
        pick(mesh,view.eye,ray,depth);
        return depth;
    };
    if (surface.layer >= 0 && surface.normal.y >= .5f && framed(view,canvas,mesh.fov,surface.point,0.f) &&
        unobstructed(view.eye,surface.point,reach)) {
        out = surface.point;
        return true;
    }
    const auto seen = [&](vec3 p) { return framed(view,canvas,mesh.fov,p,.1f); };
    if (const auto ground = outdoors(*mesh.room,view.eye,view.forward,reach,seen)) {
        out = *ground;
        return true;
    }
    // De fora, só o piso que se vê por uma abertura: nada nasce do outro lado da parede.
    return spawnPoint(view,out) && (mesh.room->zone(view.eye) || unobstructed(view.eye,out,reach));
}

void Editor::fly(View& view) {
    const auto& io = ImGui::GetIO();
    if (io.WantCaptureKeyboard || io.KeyCtrl || dragging || lots.interacting() || occurrences.interacting()) return;
    // Voa só com o mouse sobre a cena ou com o botão direito olhando.
    if (!over(io.MousePos) && !ImGui::IsMouseDown(1)) return;
    auto axis = [](ImGuiKey a, ImGuiKey b) { return float(ImGui::IsKeyDown(a)-ImGui::IsKeyDown(b)); };
    const vec3 right = normalize(cross(view.forward,vec3(0,1,0)));
    auto delta = right*axis(ImGuiKey_D,ImGuiKey_A) + view.forward*axis(ImGuiKey_W,ImGuiKey_S);
    delta.y += axis(ImGuiKey_E,ImGuiKey_Q);
    // Do alto, um bairro pede passos maiores que um cômodo.
    const float pace = std::max(1.f,view.eye.y/4.f)*(io.KeyShift ? 6.f : 2.f);
    view.eye += delta*(pace*std::min(io.DeltaTime,.1f)/std::max(1.f,length(delta)));
    if (ImGui::IsKeyPressed(ImGuiKey_F,false)) focus(view);
}

void Editor::viewport(View& view) {
    auto& io = ImGui::GetIO();
    if (canvas.size.x < 1 || canvas.size.y < 1) return;
    fly(view);
    if (workspace.space == Space::Test) return; // Aqui só se olha a cena.
    const Overlay overlay(view.eye,view.forward,mesh.fov,canvas);
    // Relevo do bairro: o pincel é um gesto de soltura; a grade colhe o ponto sob o mouse no raio.
    if (brushArmed()) {
        auto& t = terrainTool;
        const bool plants = worldProject && worldTool == WorldTool::Plants;
        const float radius = plants ? t.plantRadius : t.radius;
        const vec3 ray = overlay.ray(io.MousePos);
        std::optional<std::pair<vec3,GroundSample>> spot;
        // Num gesto que começou na cena o ImGui não reclama o mouse nem sobre um painel: a janela é procurada à parte.
        bool covered = io.WantCaptureMouse;
        if (!covered && t.gesture) {
            ImGuiWindow *window = nullptr, *under = nullptr;
            ImGui::FindHoveredWindowEx(io.MousePos,false,&window,&under);
            covered = window;
        }
        if (!covered && over(io.MousePos) && mesh.room && mesh.room->heightGrid) {
            // Durante o traço, o raio bate no relevo anterior a ele.
            const auto& grid = *mesh.room->heightGrid;
            const auto hit = brush.active()
                ? heightRay(grid,view.eye,ray,1e6f,[&](uint32_t i, uint32_t j) { return brush.vertex(i,j); })
                : heightRay(grid,view.eye,ray,1e6f);
            if (hit) {
                const vec3 point = view.eye + ray*hit->distance;
                if (const auto ground = mesh.room->heightGrid->sample(glm::dvec2(point.x,point.z)))
                    spot.emplace(vec3(point.x,ground->height,point.z),*ground);
            }
        }
        if (t.gesture && (ImGui::IsKeyPressed(ImGuiKey_Escape,false) || t.preview || pending)) {
            brushRevert();
            t.path.clear();
        }
        const bool armed = !t.preview && !pending;
        if (spot) {
            const auto& [point, ground] = *spot;
            const char* why = armed ? paintBlocked() : "";
            if (armed) {
                const vec3 n = ground.normal;
                const vec3 u = normalize(cross(n,std::abs(n.y) > .9f ? vec3(1,0,0) : vec3(0,1,0))), v = cross(n,u);
                overlay.ring(point,radius*u,radius*v,ImGui::GetColorU32(*why ? skin::notice : accent));
            }
            std::string text = std::format("X {:.2f}  Z {:.2f}  altura {:.2f} m  inclinação {:.1f}°  {}",
                                           point.x,point.z,point.y,ground.slope,ground.material);
            // A grade da prévia já traz os pesos propostos.
            const auto& palette = mesh.room->heightGrid->palette;
            for (size_t k = 0; k < ground.count; ++k)
                if (const double percent = ground.weights[k]*100; percent >= .05)
                    text += std::format("\n{}  {:.1f}%",palette[ground.channels[k]].id,percent);
            if (!palette.empty()) text += std::format("\nAtrito seco {:.2f}  ·  molhado {:.2f}\nSom do passo: {}",ground.dry,ground.wet,stepLabel(ground.step));
            if (*why) text += std::format("\n{}",why);
            ImGui::SetTooltip("%s",text.c_str());
        }
        // Espaçamento mínimo entre amostras do arraste: evita pontos redundantes na trajetória.
        const float gap = plants ? radius*.08f : std::min(.05f,radius*.05f);
        auto addPoint = [&](glm::vec2 xz) {
            if (t.path.empty() || glm::distance(t.path.back(),xz) >= gap) t.path.push_back(xz);
        };
        if (spot && armed && !t.gesture && ImGui::IsMouseClicked(0)) {
            if (const char* why = paintBlocked(); *why) notify(why);
            else {
                t.gesture = true;
                t.path.clear();
                addPoint(glm::vec2(spot->first.x,spot->first.z));
                if (!plants) brushBegin();
            }
        } else if (t.gesture && spot && ImGui::IsMouseDown(0)) {
            addPoint(glm::vec2(spot->first.x,spot->first.z));
        }
        // A malha acompanha o traço; ao soltar, a prévia validada pela sessão toma o lugar.
        const auto show = [&] {
            if (brush.active()) if (const auto rect = brush.extend(t.path)) renderer->preview(*rect);
        };
        if (t.gesture) show();
        if (t.gesture && (plants || t.tool == BrushStroke::Mask))
            for (size_t k = 1; k < t.path.size(); ++k) {
                const auto at = [&](glm::vec2 p) { return vec3(p.x,groundHeight(p)+.1f,p.y); };
                overlay.stroke(at(t.path[k-1]),at(t.path[k]),ImGui::GetColorU32(accent),2.f);
            }
        if (t.gesture && !ImGui::IsMouseDown(0)) {
            // Solto sobre um painel ou fora da grade, o gesto termina no último ponto colhido.
            if (spot) addPoint(glm::vec2(spot->first.x,spot->first.z));
            show();
            t.gesture = false;
            static constexpr const char* names[] = {"raise","lower","smooth","level","ramp","noise","spawn","paint","mask-paint"};
            const Json layers = t.info.value("layers",Json::array());
            if (plants) {
                Json path = Json::array();
                for (const auto& p : t.path) path.push_back({p.x,p.y});
                terrainPreview({{"op","plant"},{"models",Json::array({t.plantModel})},{"path",std::move(path)},
                                {"brush_radius",radius},{"spacing",t.plantSpacing},{"density",t.plantDensity/100.}});
            } else if (t.tool == 6) {
                terrainPreview(Json{{"op","spawn"},{"xz",Json::array({t.path.front().x,t.path.front().y})}});
            } else if (!layers.is_array() || t.layer < 0 || t.layer >= int(layers.size()) || !layers[t.layer].is_string()) {
                notify("Escolha uma camada do relevo antes de pintar.");
            } else if (const char* why = paintBlocked(); *why) {
                notify(why);
            } else if (t.tool == 4 && glm::distance(t.path.front(),t.path.back()) < gap) {
                notify("A rampa precisa de dois pontos distintos.");
            } else {
                // A rampa leva só o primeiro e o último ponto; os demais gestos levam a trajetória inteira.
                const std::vector<glm::vec2> pts = t.tool == 4 ? std::vector<glm::vec2>{t.path.front(),t.path.back()} : t.path;
                Json path = Json::array();
                for (const glm::vec2& p : pts) path.push_back(Json::array({p.x,p.y}));
                Json gesture = {{"path",path},{"radius",t.radius},{"strength",t.strength},{"softness",t.softness}};
                const bool painting = t.tool >= 7; // O traço de pintura vai sem `tool`: a operação já diz qual é.
                if (!painting) gesture["tool"] = names[t.tool];
                if (t.tool <= 1) gesture["amount"] = t.amount;
                if (t.tool == 3) {
                    if (t.capture) gesture["capture"] = Json::array({pts.front().x,pts.front().y});
                    else gesture["height"] = t.heights[0];
                }
                if (t.tool == 4) gesture["heights"] = Json::array({t.heights[0],t.heights[1]});
                if (t.tool == 5) {
                    gesture["seed"] = t.seed;
                    gesture["frequency"] = t.frequency;
                    gesture["amplitude"] = t.amplitude;
                }
                Json operation = {{"op",painting ? names[t.tool] : "stroke"},{"layer",layers[t.layer]},{"gesture",std::move(gesture)}};
                if (t.tool == 7) operation["material"] = t.info.at("surface").at("palette").at(size_t(t.paintIndex)).at("id");
                if (t.tool == 8) operation["value"] = t.maskValue;
                terrainPreview(operation);
            }
            t.path.clear();
        }
        return;
    }
    const vec3 ray = overlay.ray(io.MousePos);
    // Marcador da ocorrência pego: não testa móveis nem soltura, e não apaga a seleção dele.
    // No mundo, os da ocorrência aberta só aparecem onde se trata dela.
    const OccurrencePanel::Ground ground{[&](vec3 toward) { return groundHit(view.eye,toward); },
                                         [&](glm::vec2 at) { return groundHeight(at); }};
    const bool marker = workspace.scenic() && (!worldScene() || worldTool == WorldTool::Occurrences) &&
                        occurrences.viewport(overlay,view.eye,ground);
    if (!marker && worldViewport(view,overlay,ray)) return;
    // Mesma seleção nos dois espaços: caixa do elemento, ou anel pequeno na superfície escolhida.
    const auto showSurface = [&] {
        if (const auto box = elementBounds()) return overlay.box(*box,ImGui::GetColorU32(accent),1.8f);
        if (surface.layer < 0) return;
        const vec3 n = glm::length(surface.normal) > 1e-4f ? normalize(surface.normal) : vec3(0,1,0);
        const vec3 u = normalize(cross(n,std::abs(n.y) > .9f ? vec3(1,0,0) : vec3(0,1,0))), v = cross(n,u);
        overlay.ring(surface.point,.12f*u,.12f*v,ImGui::GetColorU32(accent));
    };
    if (workspace.space == Space::Plan) {
        showSurface();
        if (over(io.MousePos) && !io.WantCaptureMouse && ImGui::IsMouseClicked(0)) {
            float depth = 80.f;
            const int batch = pick(mesh,view.eye,ray,depth);
            if (batch >= 0 && owners[batch] >= 0) return; // Móvel: a Planta não o escolhe.
            if (batch < 0 || !chooseSurface(batch,view.eye,ray,depth)) select(-1);
        }
        return;
    }
    // A alça sob o mouse só vale fora do arraste; durante o arraste, a alça em uso fica.
    const bool inside = over(io.MousePos) && !io.WantCaptureMouse && !marker;
    if (dragging && !ImGui::IsMouseDown(0)) {
        dragging = false;
        finishEdit();
    }
    if (!dragging) grip = inside ? gripUnder(overlay) : -1;
    // No mundo, as casas e as ruas só se pegam nas categorias delas.
    const bool lotsArmed = !(worldProject && area()) || (worldScene() && (worldTool == WorldTool::Buildings ||
                           worldTool == WorldTool::Streets || worldTool == WorldTool::People));
    if (!district.empty() && lotsArmed && !ImGui::GetDragDropPayload()) {
        const bool open = inside && !dragging && grip < 0 && !io.KeyAlt;
        float reach = std::numeric_limits<float>::infinity();
        if (open && ImGui::IsMouseClicked(0))
            if (const auto found = sceneHits(view.eye,ray,false); !found.empty()) reach = found.front().depth;
        Json action;
        const bool taken = lots.scene(district,overlay,ray,open,reach,action);
        if (taken && (selected >= 0 || decal >= 0 || surface.layer >= 0 || !element.empty() || !occurrences.selection().empty())) select(-1);
        reshape(action);
        if (taken) return;
    }
    if (const auto* payload = ImGui::GetDragDropPayload(); !marker && payload && ImGui::IsMouseReleased(0) &&
        over(io.MousePos) && !ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)) {
        drop(*payload,view,ray);
    } else if (inside && ImGui::IsMouseClicked(0) && !(worldProject && area() && !lotsArmed)) {
        if (io.KeyAlt) {
            // Alt+clique passa pelas peças sob o raio; não arrasta nem pega alça.
            std::vector<int> pieces;
            for (const Hit& h : sceneHits(view.eye,ray,true)) if (h.object >= 0) pieces.push_back(h.object);
            if (pieces.empty()) {
                select(-1);
            } else {
                const auto at = std::find(pieces.begin(),pieces.end(),selected);
                select(pieces[at == pieces.end() ? 0 : (size_t(at-pieces.begin())+1) % pieces.size()]);
            }
        } else {
            press(view,ray);
        }
    }
    // Só arrasta depois do limiar do ImGui: o clique parado não mexe na peça (o ímã arredondaria o tremor).
    if (dragging && selected >= 0 && ImGui::IsMouseDragging(0)) dragGrip(view,ray);
    auto* draw = &overlay.list;
    for (size_t i = bakedCount; i < objects.size(); ++i) {
        const auto& obj = objects[i];
        if (hidden.count(obj.id) || (!symbols && obj.loose())) continue;
        const bool isSelected = int(i) == selected;
        if (obj.isSound) {
            const vec3 p(obj.pose[0],obj.pose[1],obj.pose[2]);
            const ImU32 line = isSelected ? ImGui::GetColorU32(problems.about(obj.id) ? warning : accent) : IM_COL32(150,200,240,220);
            ImVec2 at;
            if (overlay.project(p,at)) {
                draw->AddCircleFilled(at,isSelected ? 11.f : 9.f,IM_COL32(8,16,23,190));
                draw->AddCircle(at,isSelected ? 11.f : 9.f,line,0,isSelected ? 2.f : 1.2f);
                // Alto-falante com uma onda.
                draw->AddRectFilled({at.x-5,at.y-2},{at.x-2,at.y+2},line);
                draw->AddTriangleFilled({at.x-4,at.y},{at.x+1,at.y-5},{at.x+1,at.y+5},line);
                draw->PathArcTo(at,5.f,-.8f,.8f,6);
                draw->PathStroke(line,0,1.4f);
            }
            const float range = mesh.room->sounds[obj.sound].range;
            if (isSelected) overlay.ring(p,vec3(range,0,0),vec3(0,0,range),line);
            continue;
        }
        if (obj.isLight) {
            const auto& room = *mesh.room;
            const vec3 p(obj.pose[0],obj.pose[1],obj.pose[2]);
            const auto tone = room.lightColors[obj.light];
            const auto cone = room.lightCones[obj.light];
            const ImU32 line = isSelected ? ImGui::GetColorU32(problems.about(obj.id) ? warning : accent) : IM_COL32(235,225,200,200);
            ImVec2 at;
            if (overlay.project(p,at)) {
                const auto shine = glm::pow(vec3(tone),vec3(1.f/2.2f));
                draw->AddCircleFilled(at,isSelected ? 8.f : 6.f,IM_COL32(8,16,23,190));
                draw->AddCircleFilled(at,isSelected ? 5.f : 3.5f,ImGui::GetColorU32({shine.r,shine.g,shine.b,
                                      room.lights[obj.light].w > 0 ? 1.f : .25f}));
                draw->AddCircle(at,isSelected ? 8.f : 6.f,line,0,isSelected ? 2.f : 1.2f);
            }
            // O abajur principal não usa alcance nem facho.
            if (!isSelected || obj.light == room.mainLight) continue;
            const bool spot = cone.w > -1.f;
            const vec3 axis = spot ? vec3(cone) : vec3(0,1,0);
            const vec3 u = normalize(cross(axis,std::abs(axis.y) > .9f ? vec3(1,0,0) : vec3(0,1,0))), v = cross(axis,u);
            const vec3 middle = spot ? p+axis*tone.w*cone.w : p;
            const float radius = spot ? tone.w*std::sqrt(std::max(0.f,1.f-cone.w*cone.w)) : tone.w;
            overlay.ring(middle,radius*u,radius*v,line);
            if (spot) for (vec3 side : {u,v,-u,-v}) overlay.stroke(p,middle+radius*side,line);
            continue;
        }
        if (!obj.isNpc && !obj.isEmpty) continue;
        const float angle = glm::radians(obj.pose[3]);
        const vec3 facing(std::sin(angle),0.f,std::cos(angle));
        if (obj.isEmpty) {
            const ImU32 color = isSelected ? ImGui::GetColorU32(problems.about(obj.id) ? warning : accent) : IM_COL32(150,210,165,220);
            const vec3 p(obj.pose[0],obj.pose[1],obj.pose[2]);
            const vec3 center(p.x,p.y+.35f,p.z);
            const vec3 axes[3] = {{.22f,0,0},{0,.22f,0},{0,0,.22f}};
            for (const auto& ax : axes) overlay.stroke(center-ax,center+ax,color,isSelected ? 2.f : 1.5f);
            const vec3 base[4] = {p+vec3(-.22f,.02f,-.22f),p+vec3(.22f,.02f,-.22f),
                                  p+vec3(.22f,.02f,.22f),p+vec3(-.22f,.02f,.22f)};
            for (int k = 0; k < 4; ++k) overlay.stroke(base[k],base[(k+1)%4],color,isSelected ? 1.8f : 1.2f);
            overlay.arrow(p+vec3(0,.02f,0),facing,.55f,color);
            continue;
        }
        const bool hasModel = actors && !obj.npcModel.empty() && actors->findCharacter(obj.npcModel) != nullptr;
        const ImU32 color = isSelected ? ImGui::GetColorU32(problems.about(obj.id) ? warning : accent) : IM_COL32(115,212,218,220);
        if (!hasModel) {
            overlay.box(extent(obj),color,isSelected ? 1.8f : 1.2f);
            overlay.arrow({obj.pose[0],obj.pose[1]+obj.npcHeight*.65f,obj.pose[2]},facing,obj.npcRadius+.45f,color);
        } else if (isSelected) {
            const vec3 base(obj.pose[0],obj.pose[1]+.02f,obj.pose[2]);
            const float r = obj.npcRadius+.08f;
            overlay.ring(base,vec3(r,0,0),vec3(0,0,r),color);
            overlay.arrow(base,facing,r+.40f,color);
        }
    }
    if (selected < 0) return showSurface();
    const Object& o = objects[selected];
    drawGrips(overlay);
    if (!o.loose()) overlay.box(extent(o),ImGui::GetColorU32(problems.about(o.id) ? warning : accent),1.4f);
}
} // namespace venn
