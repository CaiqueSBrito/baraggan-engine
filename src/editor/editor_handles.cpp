#include "editor.hpp"
#include "../ui/editor_ui.hpp"
#include "../ui/overlay.hpp"
#include "../render/renderer.hpp"
#include <algorithm>
#include <cmath>

namespace venn {
using glm::vec3;
using namespace ui;

namespace {
constexpr float tau = 6.2831853f;

vec3 axisOf(int k) { return k == 0 ? vec3(1,0,0) : k == 1 ? vec3(0,1,0) : vec3(0,0,1); }

// Tamanho da alça constante em tela: a alça cresce com a distância para continuar do mesmo tamanho.
bool gizmo(const Overlay& overlay, vec3 origin, float& length) {
    const float z = glm::dot(origin-overlay.eye,overlay.forward);
    if (z <= .05f) return false;
    length = z*px(80)/overlay.focal;
    return true;
}

// Distância, em tela, do cursor ao segmento a-b; infinita se algum ponto está atrás da câmera.
float across(const Overlay& overlay, ImVec2 mouse, vec3 a, vec3 b) {
    ImVec2 p, q;
    if (!overlay.project(a,p) || !overlay.project(b,q)) return INFINITY;
    const float dx = q.x-p.x, dy = q.y-p.y, mx = mouse.x-p.x, my = mouse.y-p.y;
    const float len = dx*dx+dy*dy;
    const float t = len > 0 ? std::clamp((mx*dx+my*dy)/len,0.f,1.f) : 0.f;
    return std::hypot(mx-dx*t,my-dy*t);
}

// Distância ao anel do giro, no plano XZ em volta da origem; cada segmento conta à parte.
float ringDistance(const Overlay& overlay, ImVec2 mouse, vec3 middle, float radius) {
    constexpr int segments = 40;
    auto rim = [&](int k) {
        const float a = tau*float(k)/float(segments);
        return middle+vec3(std::cos(a)*radius,0,std::sin(a)*radius);
    };
    float best = INFINITY;
    for (int k = 0; k < segments; ++k) best = std::min(best,across(overlay,mouse,rim(k),rim(k+1)));
    return best;
}

// Parâmetro s, ao longo de `axis` a partir de `origin`, da reta mais próxima do raio da câmera.
// Falso quando o raio é quase paralelo ao eixo: aí o arraste não tem como medir.
bool axisParam(vec3 origin, vec3 axis, vec3 eye, vec3 ray, float& s) {
    const float b = glm::dot(axis,ray), c = glm::dot(ray,ray);
    if (std::abs(b) > .995f*std::sqrt(c)) return false;
    const vec3 w = origin-eye;
    s = (b*glm::dot(ray,w)-c*glm::dot(axis,w))/(c-b*b);
    return true;
}
} // namespace

bool Editor::gripAllowed(int index) const {
    if (selected < 0) return false;
    const Object& o = objects[selected];
    if (o.isSwitch || hidden.count(o.id) || locked.count(o.id)) return false;
    if (index == 3) return !o.point();
    if (index == 4) return !o.loose();
    return index < 3;
}

int Editor::gripUnder(const Overlay& overlay) const {
    if (selected < 0) return -1;
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const Object& o = objects[selected];
    const vec3 origin(o.pose[0],o.pose[1],o.pose[2]);
    float length = 0;
    if (!gizmo(overlay,origin,length)) return -1;
    if (handle == Handle::Move) {
        for (int k = 0; k < 3; ++k)
            if (gripAllowed(k) && across(overlay,mouse,origin,origin+axisOf(k)*length) < px(8)) return k;
    }
    if (handle == Handle::Turn && gripAllowed(3) && ringDistance(overlay,mouse,origin,length) < px(8)) return 3;
    if (handle == Handle::Scale && gripAllowed(4) && across(overlay,mouse,origin,origin+vec3(0,length,0)) < px(8))
        return 4;
    return -1;
}

void Editor::drawGrips(const Overlay& overlay) const {
    if (selected < 0 || handle == Handle::None) return;
    const Object& o = objects[selected];
    const vec3 origin(o.pose[0],o.pose[1],o.pose[2]);
    float length = 0;
    if (!gizmo(overlay,origin,length)) return;
    const ImU32 hot = ImGui::GetColorU32(accent);
    const ImU32 colors[3] = {IM_COL32(235,90,90,235),IM_COL32(120,220,120,235),IM_COL32(100,160,245,235)};
    const char* names[3] = {"X","Y","Z"};
    if (handle == Handle::Move) {
        for (int k = 0; k < 3; ++k) {
            if (!gripAllowed(k)) continue;
            const vec3 tip = origin+axisOf(k)*length;
            const bool active = grip == k;
            overlay.stroke(origin,tip,active ? hot : colors[k],active ? 3.f : 2.f);
            ImVec2 at;
            if (overlay.project(tip,at)) overlay.list.AddText({at.x+px(6),at.y-px(6)},active ? hot : colors[k],names[k]);
        }
    }
    if (handle == Handle::Turn && gripAllowed(3))
        overlay.ring(origin,vec3(length,0,0),vec3(0,0,length),grip == 3 ? hot : IM_COL32(245,200,90,220));
    if (handle == Handle::Scale && gripAllowed(4)) {
        const ImU32 color = grip == 4 ? hot : IM_COL32(240,240,240,235);
        const vec3 knob = origin+vec3(0,length,0);
        overlay.stroke(origin,knob,color,grip == 4 ? 3.f : 2.f);
        ImVec2 at;
        if (overlay.project(knob,at)) overlay.list.AddCircleFilled(at,px(5),color);
    }
}

void Editor::startGrip(vec3 eye, vec3 ray) {
    if (selected < 0) return;
    const Object& o = objects[selected];
    const vec3 origin(o.pose[0],o.pose[1],o.pose[2]);
    start = o.pose;
    dragging = true;
    if (grip < 3) {
        float s = 0;
        if (axisParam(origin,axisOf(grip),eye,ray,s)) anchor.x = s;
        else dragging = false;
        return;
    }
    if (grip == 3) {
        // Raio quase horizontal, ou ponto no piso atrás da câmera: o giro segue o arraste horizontal do mouse.
        // De cima, segue o ângulo no piso.
        const float t = (origin.y-eye.y)/ray.y;
        anchor.y = std::abs(ray.y) < .2f || !(t > 0) ? 1.f : 0.f;
        if (anchor.y == 0.f) {
            const vec3 hit = eye+ray*t;
            anchor.x = std::atan2(hit.x-origin.x,hit.z-origin.z);
        }
    }
}

void Editor::dragGrip(const View& view, vec3 ray) {
    if (selected < 0) return;
    Object& o = objects[selected];
    const auto& io = ImGui::GetIO();
    const float dx = io.MousePos.x-io.MouseClickedPos[0].x;
    auto pose = start;
    if (grip == 5) {
        // Móvel anda no piso. Luz e som ficam no ar, perto da altura do olho, onde o piso foge para longe.
        if (!o.point() && std::abs(ray.y) <= .02f) return;
        const float t = o.point() ? glm::dot(anchor-view.eye,view.forward) : (anchor.y-view.eye.y)/ray.y;
        if (!(t > 0 && t < 80)) return;
        const vec3 d = view.eye+ray*t-anchor;
        for (int axis : {0,1,2}) if (axis != 1 || o.point()) pose[axis] += d[axis];
    } else if (grip < 3) {
        float s = 0;
        if (!axisParam(vec3(start[0],start[1],start[2]),axisOf(grip),view.eye,ray,s)) return;
        pose[grip] = start[grip]+std::clamp(s-anchor.x,-80.f,80.f);
    } else if (grip == 3) {
        if (anchor.y != 0.f) pose[3] = start[3]+dx*.5f;
        else {
            if (std::abs(ray.y) < .02f) return;
            const vec3 origin(start[0],start[1],start[2]);
            const float t = (origin.y-view.eye.y)/ray.y;
            if (!(t > 0)) return;
            const vec3 hit = view.eye+ray*t;
            pose[3] = start[3]+glm::degrees(std::remainder(std::atan2(hit.x-origin.x,hit.z-origin.z)-anchor.x,tau));
        }
    } else {
        pose[4] = start[4]*std::exp(dx/px(120));
    }
    constrain(pose,start);
    if (pose != o.pose) transform(o,pose);
}

// Ímã só nos eixos que o gesto mexeu; limites dos campos valem sempre.
void Editor::constrain(Pose& pose, const Pose& from) const {
    const bool magnet = snap && !ImGui::GetIO().KeyAlt;
    for (uint32_t k = 0; k < pose.size(); ++k) {
        if (pose[k] == from[k]) continue;
        float& v = pose[k];
        if (magnet) {
            if (k == 3) v = std::round(v/15.f)*15.f;
            else if (k == 4) v = std::max(.1f,std::round(v*10.f)*.1f);
            else v = std::round(v*10.f)*.1f;
        }
        for (const Field& f : fields)
            if (f.offset <= k && k < f.offset+f.count && f.low < f.high) v = std::clamp(v,f.low,f.high);
    }
}

} // namespace venn
