#include "exploration.hpp"
#include "audio.hpp"
#include "renderer.hpp"
#include <algorithm>
#include <cmath>
#include <numbers>

namespace venn {
namespace {
using glm::vec2;
using glm::vec3;
constexpr float radius = .25f;
constexpr float reach = 1.85f;
constexpr float pi = std::numbers::pi_v<float>;

vec2 across(vec2 x) { return {-x.y,x.x}; }
vec2 xz(vec3 v) { return {v.x,v.z}; }
vec2 local(const Body& box, vec2 v) { return {dot(v,box.axis),dot(v,across(box.axis))}; }
vec2 separation(const Body& box, vec2 p) {
    vec2 d = local(box,p-box.center);
    vec2 delta = d - glm::clamp(d,-box.half,box.half);
    return box.axis * delta.x + across(box.axis) * delta.y;
}

// Eixos separadores das duas caixas orientadas; as alturas vêm dos GLBs.
bool overlap(const Body& a, const Body& b) {
    if (a.bottom >= b.top || a.top <= b.bottom) return false;
    auto gap = [&](vec2 axis) {
        return std::abs(dot(b.center-a.center,axis)) >= dot(glm::abs(local(a,axis)),a.half) +
                                                     dot(glm::abs(local(b,axis)),b.half);
    };
    return !gap(a.axis) && !gap(across(a.axis)) && !gap(b.axis) && !gap(across(b.axis));
}

float hit(const Body& b, const View& view) {
    vec3 origin(local(b,xz(view.eye)-b.center),view.eye.y);
    vec3 dir(local(b,xz(view.forward)),view.forward.y);
    vec3 low(-b.half,b.bottom), high(b.half,b.top);
    float enter = 0, leave = reach;
    for (int i = 0; i < 3; ++i) {
        if (std::abs(dir[i]) < 1e-6f) {
            if (origin[i] < low[i] || origin[i] > high[i]) return reach;
        } else {
            float a = (low[i]-origin[i])/dir[i], c = (high[i]-origin[i])/dir[i];
            enter = std::max(enter,std::min(a,c));
            leave = std::min(leave,std::max(a,c));
            if (enter > leave) return reach;
        }
    }
    return enter;
}
} // namespace

Exploration::Exploration(const Room& scene, const View& start)
    : room(scene), position(xz(start.eye)), standing(start.eye.y) {
    std::copy_n(scene.bodies.begin(),moving.size(),moving.begin());
    aim(start);
}

bool Exploration::clear(int index, const Body& candidate, vec2 player) const {
    vec2 d = separation(candidate,player);
    if (dot(d,d) < radius*radius - 1e-6f) return false;
    for (int i = 0; i < int(room.bodies.size()); ++i)
        if (i != index && i != Room::Rug && overlap(candidate,body(i))) return false;
    return true;
}

void Exploration::swing(View& view, int index, float dt) {
    auto& door = doors[index];
    float goal = door.open ? pi*.5f : 0.f;
    if (door.angle == goal) return;
    const auto& closed = room.bodies[index];
    const float sign = index == Room::SideDoor ? 1.f : -1.f;
    const vec2 hinge = closed.center - closed.axis*closed.half.x + across(closed.axis)*(sign*closed.half.y);
    // Nunca saltar o jogador ou um móvel, mesmo no limite manual de 10 FPS.
    float end = door.angle + std::clamp(goal-door.angle,-2.3f*dt,2.3f*dt);
    while (door.angle != end) {
        float angle = std::clamp(end,door.angle-.014f,door.angle+.014f);
        vec2 axis(std::cos(angle),sign*std::sin(angle));
        glm::mat2 rotation(axis,across(axis));
        vec2 offset = hinge - rotation*hinge;
        auto leaf = closed;
        leaf.center = rotation*closed.center + offset;
        leaf.axis = rotation*closed.axis;
        door.blocked = !clear(index,leaf,position);
        if (door.blocked) break;
        door.angle = angle;
        moving[index] = leaf;
        view.motion[index] = {axis,offset};
    }
}

void Exploration::walk(View& view, vec2 delta) {
    int steps = int(std::ceil(length(delta)/.025f));
    if (!steps) return;
    delta /= float(steps);
    for (int step = 0; step < steps; ++step) {
        vec2 next = position + delta;
        // Projetar para fora na normal de contato, conservando a componente tangente.
        for (int pass = 0; pass < 4; ++pass) {
            bool free = true;
            for (int i = 0; i < int(room.bodies.size()); ++i) {
                if (i == Room::Rug || i == held) continue;
                vec2 d = separation(body(i),next);
                float d2 = dot(d,d);
                if (d2 >= radius*radius - 1e-6f) continue;
                if (d2 == 0 || pass == 3) return;
                next += d*(radius/std::sqrt(d2)-1.f);
                free = false;
            }
            if (free) break;
        }
        if (held >= 0) {
            Body candidate = moving[held];
            candidate.center += next-position;
            if (!clear(held,candidate,next)) return;
            moving[held] = candidate;
            view.motion[held] = {1,0,candidate.center-room.bodies[held].center};
        }
        position = next;
    }
}

vec3 Exploration::clue(int index) const {
    vec3 point = room.clues[index];
    if (index < 2) {
        vec2 offset = body(Room::Table).center-room.bodies[Room::Table].center;
        point += vec3(offset.x,0,offset.y);
    }
    return point;
}

void Exploration::aim(const View& view) {
    float nearest = reach;
    target = evidence = -1;
    oldDirection = view.forward;
    for (int i = 0; i < int(room.bodies.size()); ++i) {
        if (i == Room::Rug) continue;
        float distance = hit(body(i),view);
        if (distance < nearest) {
            nearest = distance;
            target = i;
        }
    }
    if (target != Room::Table && target != Room::Radiogram) return;
    constexpr float sizes[] = {.15f,.095f,.17f};
    for (int i = 0; i < int(room.clues.size()); ++i) {
        if ((i == 2) != (target == Room::Radiogram)) continue;
        vec3 to = clue(i)-view.eye;
        if (dot(to,to) > reach*reach) continue;
        vec3 miss = to - view.forward*dot(to,view.forward);
        if (dot(miss,miss) <= sizes[i]*sizes[i]) {
            evidence = i;
            break;
        }
    }
}

void Exploration::interact() {
    if (inspecting()) inspection = -1;
    else if (!focused() && held < 0) {
        if (evidence >= 0) {
            inspection = evidence;
            examined |= 1u << evidence;
        } else if (target == Room::SideDoor || target == Room::RearDoor) {
            auto& door = doors[target];
            door.open = !door.open;
            door.blocked = false;
        }
    }
}

void Exploration::advance(View& view, Movement input, float dt, Audio& audio) {
    swing(view,Room::SideDoor,dt);
    swing(view,Room::RearDoor,dt);
    vec2 forward = normalize(xz(view.forward)), right = across(forward);
    const vec2 before = position;
    if (!focused()) {
        aim(view);
        if (!input.grab) held = -1;
        else if (held < 0 && (target == Room::Table || target == Room::Chair)) held = target;
        lowered += std::clamp(float(input.crouch)-lowered,-dt*3.7f,dt*3.7f);
        vec2 dir = right*input.direction.x + forward*input.direction.y;
        if (dot(dir,dir) > 0) {
            float speed = lowered > 0 ? .82f : input.sprint ? 3.75f : 1.55f;
            if (held >= 0) {
                speed = held == Room::Table ? .73f : .54f;
                if (separation(body(Room::Rug),body(held).center) == vec2(0)) speed *= .78f;
            }
            walk(view,normalize(dir)*(dt*speed));
        }
    }
    float moved = distance(before,position);
    float speed = dt > 0 ? moved/dt : 0;
    float strength = std::min(1.f,speed*.44f)*(1.f-.45f*lowered);
    effort += (strength-effort)*(1.f-std::exp(-13.f*dt));
    float oldGait = gait;
    gait += moved / (.62f + .065f*speed - .20f*lowered);
    if (int(oldGait) != int(gait)) {
        if (gait >= 2) gait -= 2;
        vec2 foot = position + right*(gait < 1 ? -.105f : .105f);
        audio.step({foot.x,0,foot.y},separation(body(Room::Rug),foot) == vec2(0),strength);
    }
    vec2 head = position + right*(.024f*effort*std::sin(pi*gait));
    float y = standing - .70f*glm::smoothstep(0.f,1.f,lowered) + .004f*std::sin(1.64f*float(view.time))
              - .024f*effort*std::cos(2*pi*gait);
    view.eye = {head.x,y,head.y};
    if (focused()) {
        focus += std::clamp(float(inspecting())-focus,-dt*4.f,dt*4.f);
        float t = glm::smoothstep(0.f,1.f,focus);
        view.zoom = 1 + 1.85f*t;
        view.forward = normalize(glm::mix(oldDirection,normalize(clue(evidence)-view.eye),t));
    }
    if (!focused() && held < 0) aim(view);
}

const char* Exploration::action() const {
    if (inspecting()) return "[E] Voltar";
    if (focused()) return nullptr;
    if (held >= 0) return "[WASD] Arrastar   Solte G para largar";
    if (target == Room::SideDoor || target == Room::RearDoor) {
        const auto& door = doors[target];
        if (door.blocked) return "Passagem obstruída   [E] Inverter";
        return door.open ? "[E] Fechar porta" : "[E] Abrir porta";
    }
    if (evidence == 0) return "[E] Examinar revista   [G] Mover mesa";
    if (evidence == 1) return "[E] Examinar café   [G] Mover mesa";
    if (evidence == 2) return "[E] Examinar disco";
    if (target == Room::Table) return "[G] Segure para mover a mesa";
    if (target == Room::Chair) return "[G] Segure para mover a poltrona";
    return nullptr;
}

const char* Exploration::observation() const {
    constexpr const char* notes[] = {
        "Revista de música. Um LP de selo vermelho na capa.",
        "Café esquecido. Os óculos ainda estão sobre a mesa.",
        "O mesmo selo vermelho da capa. A agulha está em repouso."
    };
    if (inspection == 2 && !(examined & 1u)) return "Um LP de selo vermelho. A agulha está em repouso.";
    return inspecting() ? notes[inspection] : nullptr;
}
} // namespace venn
