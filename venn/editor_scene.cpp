#include "editor.hpp"
#include "editor_ui.hpp"
#include "overlay.hpp"
#include "renderer.hpp"
#include <algorithm>
#include <cmath>
#include <string_view>

namespace venn {
using glm::vec2;
using glm::vec3;
using namespace ui;

// Inclui os lotes da arquitetura. A parede mais próxima também ganha o teste,
// mas não tem dono editável: não selecionar móveis através dela.
int pick(const EditMesh& mesh, vec3 eye, vec3 ray, float& depth) {
    int closest = -1;
    uint32_t begin = 0;
    for (size_t i = 0; i < mesh.batches.size(); ++i) {
        const Batch& box = mesh.batches[i];
        uint32_t first = begin;
        begin = box.end;
        if (box.removed()) continue;
        float near = .025f, far = depth;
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
            if (hit >= .025f && hit < depth) {
                depth = hit;
                closest = int(i);
            }
        }
    }
    return closest;
}

static bool intersects(const Bounds& box, vec3 eye, vec3 ray, float& depth) {
    float enter = .025f, leave = depth;
    for (int i = 0; i < 3; ++i) {
        float d = box.center[i]-eye[i];
        if (std::abs(ray[i]) < 1e-7f) {
            if (std::abs(d) > box.half[i]) return false;
        } else {
            float t = d/ray[i], r = box.half[i]/std::abs(ray[i]);
            enter = std::max(enter,t-r);
            leave = std::min(leave,t+r);
        }
    }
    if (enter > leave) return false;
    depth = enter;
    return true;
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

void Editor::focus(View& view) const {
    auto box = extent(objects[selected]);
    view.eye = box.center-view.forward*std::max(.6f,glm::length(box.half)*2.3f);
}

// Ponto de criação: o raio central da câmera cruza o piso do cômodo; se a câmera olha para o
// horizonte, testa distâncias horizontais de 2,2 a 6 m. Aceita o primeiro ponto que está num
// cômodo e cai na faixa visível da tela, com a mesma projeção de `project`.
bool Editor::spawnPoint(const View& view, vec3& out) const {
    const auto& io = ImGui::GetIO();
    const vec3 right = normalize(cross(view.forward,vec3(0,1,0))), up = cross(right,view.forward);
    const float focal = io.DisplaySize.y*.5f/std::tan(glm::radians(mesh.fov)*.5f);
    auto onScreen = [&](const vec3& p) {
        const vec3 q = p-view.eye;
        const float z = dot(q,view.forward);
        if (z < .5f) return false;
        const float x = io.DisplaySize.x*.5f+dot(q,right)*focal/z;
        const float y = io.DisplaySize.y*.5f-dot(q,up)*focal/z;
        // Área livre da cena: fora da lista à esquerda, do inspetor à direita e da barra de status embaixo.
        return x >= .25f*io.DisplaySize.x && x <= .75f*io.DisplaySize.x &&
               y >= .2f*io.DisplaySize.y && y <= .8f*io.DisplaySize.y;
    };
    auto tryPoint = [&](vec3 p) {
        const auto* zone = mesh.room->zone(vec3(p.x,view.eye.y,p.z));
        if (!zone) return false;
        p.y = zone->floor;
        if (!onScreen(p)) return false;
        out = p;
        return true;
    };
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

void Editor::fly(View& view) {
    const auto& io = ImGui::GetIO();
    if (io.WantCaptureKeyboard || io.KeyCtrl || dragging || occurrences.interacting()) return;
    auto axis = [](ImGuiKey a, ImGuiKey b) { return float(ImGui::IsKeyDown(a)-ImGui::IsKeyDown(b)); };
    const vec3 right = normalize(cross(view.forward,vec3(0,1,0)));
    auto delta = right*axis(ImGuiKey_D,ImGuiKey_A) + view.forward*axis(ImGuiKey_W,ImGuiKey_S);
    delta.y += axis(ImGuiKey_E,ImGuiKey_Q);
    view.eye += delta*((io.KeyShift ? 6.f : 2.f)*std::min(io.DeltaTime,.1f)/std::max(1.f,length(delta)));
    if (panel != Occurrences && selected >= 0 && ImGui::IsKeyPressed(ImGuiKey_F,false)) focus(view);
}

void Editor::viewport(View& view) {
    auto& io = ImGui::GetIO();
    fly(view);
    const Overlay overlay(view.eye,view.forward,mesh.fov);
    if (panel == Occurrences) {
        occurrences.viewport(overlay,view.eye);
        return;
    }
    const vec3 ray = overlay.ray(io.MousePos);
    if (const auto* drop = ImGui::GetDragDropPayload(); drop && ImGui::IsMouseReleased(0) &&
        !ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow) &&
        (drop->IsDataType("VENN_MODEL") || drop->IsDataType("VENN_PREFAB"))) {
        float depth = 80.f;
        if (pick(mesh,view.eye,ray,depth) < 0) depth = 2.f;
        arrange({{"op",drop->IsDataType("VENN_MODEL") ? "place" : "instantiate"},
                 {"name",static_cast<const char*>(drop->Data)}},view.eye+ray*depth);
    } else if (!io.WantCaptureMouse && ImGui::IsMouseClicked(0)) {
        float depth = 80.f;
        int batch = pick(mesh,view.eye,ray,depth);
        int hit = batch < 0 ? -1 : owners[batch];
        for (size_t i = bakedCount; i < objects.size(); ++i) {
            // Lâmpada e som ficam dentro do objeto que os emite: vale o clique até 30 cm atrás da superfície.
            float reach = depth+(objects[i].point() ? .3f : 0.f);
            if (!intersects(extent(objects[i]),view.eye,ray,reach)) continue;
            hit = int(i);
            depth = reach;
        }
        select(hit,io.KeyCtrl);
        if (selected >= 0 && !objects[selected].isSwitch && !io.KeyCtrl) {
            dragging = true;
            anchor = view.eye+ray*depth;
            start = objects[selected].pose;
        }
    }
    auto* draw = &overlay.list;
    for (size_t i = bakedCount; i < objects.size(); ++i) {
        const auto& obj = objects[i];
        const bool isSelected = int(i) == selected;
        if (obj.isSound) {
            const vec3 p(obj.pose[0],obj.pose[1],obj.pose[2]);
            const ImU32 line = isSelected ? ImGui::GetColorU32(error ? warning : amber) : IM_COL32(150,200,240,220);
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
            const ImU32 line = isSelected ? ImGui::GetColorU32(error ? warning : amber) : IM_COL32(235,225,200,200);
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
            const ImU32 color = isSelected ? ImGui::GetColorU32(error ? warning : amber) : IM_COL32(150,210,165,220);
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
        const ImU32 color = isSelected ? ImGui::GetColorU32(error ? warning : amber) : IM_COL32(115,212,218,220);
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
    if (selected < 0) return;
    auto& o = objects[selected];
    if (dragging) {
        if (!ImGui::IsMouseDown(0)) {
            dragging = false;
            finishEdit();
        } else if (ImGui::IsMouseDragging(0) && (o.point() || std::abs(ray.y) > .02f)) {
            // Móvel anda no piso. Luz e som ficam no ar, perto da altura do olho, onde o plano do
            // piso foge para longe: andam no plano da tela e acompanham o cursor.
            float t = o.point() ? dot(anchor-view.eye,view.forward) : (anchor.y-view.eye.y)/ray.y;
            if (t > 0 && t < 80) {
                auto d = view.eye+ray*t-anchor;
                auto pose = start;
                for (int axis : {0,1,2}) {
                    if (axis == 1 && !o.point()) continue;
                    pose[axis] += d[axis];
                    if (snap) pose[axis] = std::round(pose[axis]*10.f)*.1f;
                }
                transform(o,pose);
            }
        }
    }
    if (!o.loose()) overlay.box(extent(o),ImGui::GetColorU32(error ? warning : amber),1.4f);
}
} // namespace venn
