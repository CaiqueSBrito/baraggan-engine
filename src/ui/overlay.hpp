#pragma once

#include "../render/mesh.hpp"
#include "workspace.hpp"
#include <glm/geometric.hpp>
#include <glm/trigonometric.hpp>
#include <imgui.h>
#include <algorithm>
#include <cmath>

namespace venn {
// Entrada do raio na caixa, se vier antes de `depth`.
inline bool intersects(const Bounds& box, glm::vec3 eye, glm::vec3 ray, float& depth) {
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
// Projeção da câmera do editor e traços desenhados sobre a cena 3D. A cena ocupa `area` na
// tela; os traços são recortados a ela.
struct Overlay {
    static constexpr float nearest = .025f;
    glm::vec3 eye, forward, right, up;
    ImVec2 center;
    float focal;
    ImDrawList& list;
    Area area;

    Overlay(glm::vec3 from, glm::vec3 direction, float fov, Area shown)
        : eye(from), forward(direction), right(glm::normalize(glm::cross(direction,glm::vec3(0,1,0)))),
          up(glm::cross(right,direction)), center(shown.middle()),
          focal(shown.size.y*.5f/std::tan(glm::radians(fov)*.5f)), list(*ImGui::GetBackgroundDrawList()),
          area(shown) {
        list.PushClipRect(area.at,{area.at.x+area.size.x,area.at.y+area.size.y},true);
    }
    ~Overlay() { list.PopClipRect(); }
    Overlay(const Overlay&) = delete;
    Overlay& operator=(const Overlay&) = delete;

    // Dentro da cena visível: o mouse sobre ela pode olhar, escolher e arrastar.
    bool over(ImVec2 mouse) const { return area.contains(mouse); }

    // Raio do cursor com componente 1 ao longo da câmera.
    glm::vec3 ray(ImVec2 cursor) const {
        return forward+(right*(cursor.x-center.x)-up*(cursor.y-center.y))/focal;
    }
    bool project(glm::vec3 world, ImVec2& out) const {
        const glm::vec3 p = world-eye;
        const float z = glm::dot(p,forward);
        if (z <= nearest) return false;
        out = {center.x+glm::dot(p,right)*focal/z,center.y-glm::dot(p,up)*focal/z};
        return true;
    }
    // O trecho atrás da câmera é cortado.
    void stroke(glm::vec3 from, glm::vec3 to, ImU32 color, float width = 1.6f) const {
        constexpr float cut = 2*nearest;
        const float start = glm::dot(from-eye,forward), end = glm::dot(to-eye,forward);
        if (start < cut && end >= cut) from += (to-from)*((cut-start)/(end-start));
        else if (end < cut && start >= cut) to += (from-to)*((cut-end)/(start-end));
        ImVec2 a,b;
        if (!project(from,a) || !project(to,b)) return;
        list.AddLine(a,b,IM_COL32(8,16,23,150),width+1.4f);
        list.AddLine(a,b,color,width);
    }
    void ring(glm::vec3 middle, glm::vec3 u, glm::vec3 v, ImU32 color) const {
        constexpr int segments = 40;
        auto rim = [&](int k) {
            const float a = 6.2831853f*float(k)/float(segments);
            return middle+std::cos(a)*u+std::sin(a)*v;
        };
        for (int k = 0; k < segments; ++k) stroke(rim(k),rim(k+1),color);
    }
    void arrow(glm::vec3 origin, glm::vec3 facing, float length, ImU32 color) const {
        const glm::vec3 side = glm::normalize(glm::cross(glm::vec3(0,1,0),facing)), tip = origin+facing*length;
        stroke(origin,tip,color);
        stroke(tip,tip-facing*.16f+side*.1f,color);
        stroke(tip,tip-facing*.16f-side*.1f,color);
    }
    void box(const Bounds& bounds, ImU32 color, float width) const {
        const auto corner = [&](int k) { return bounds.center+bounds.half*glm::vec3(k&1 ? 1:-1,k&2 ? 1:-1,k&4 ? 1:-1); };
        for (int k = 0; k < 8; ++k) for (int bit : {1,2,4}) if (!(k&bit)) stroke(corner(k),corner(k|bit),color,width);
    }
};
} // namespace venn
