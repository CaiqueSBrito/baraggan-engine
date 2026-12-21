#include "behavior.hpp"
#include "exploration.hpp"
#include "occurrence.hpp"
#include "renderer.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <optional>
#include <utility>
#include <vector>

namespace venn {
namespace {
using glm::ivec2;
using glm::vec2;
using glm::vec3;
using glm::vec4;
constexpr float pi = std::numbers::pi_v<float>;
constexpr float cell = .16f;
constexpr float missing = -std::numeric_limits<float>::infinity();
constexpr float step = .18f;
constexpr float startMinute = 20.5f*60, clockRate = 12.f;
// OccurrenceThreatAuthoring.cs: jejum ao deitar e entre saídas; limite de 04h30.
constexpr float nightLimit = 4.5f*60, mealDelay = 2.5f*3600/clockRate;
constexpr vec3 sofa{.65f,0,.89f};
// O cano do caso fica em XZ (5.31, 11.32), sob a cama. A curva leva até
// a borda livre aos pés da cama; só a criatura percorre o interior oculto.
constexpr vec3 pipeTop{5.31f,3,10.85f}, pipeLowerBend{5.31f,2.76f,11.32f}, pipeBottom{5.31f,0,11.32f};
constexpr float pipeBendDistance = .52773f, pipeLength = pipeBendDistance+pipeLowerBend.y;
constexpr vec3 laundry{5.36f,0,11.61f}, shelter{4.30f,0,12.71f};
constexpr std::array<vec3,4> evacuation{{{3.38f,0,-3.1f},{4.24f,0,-3.4f},{5.12f,0,-3.f},{3.72f,0,-2.45f}}};
struct Profile { float radius, height, speed, hearing, memory, doorClearance = 0; };
constexpr std::array<Profile,ActorCount> profiles{{
    {.19f,1.61f,1.03f,.25f,4.6f}, {.21f,1.75f,.88f,.39f,2.8f},
    {.17f,1.52f,1.13f,.18f,6.5f}, {.14f,1.17f,1.05f,.13f,8.f},
    {.052f,.095f,1.36f,0,0,.012f}
}};
struct Agenda {
    vec3 home, activity, rest;
    int bedtime, wakes;
    float homeYaw, activityYaw, pauseHome, pauseActivity;
};
// Horários dos moradores em venn_resident.gd; esta planta usa os pontos junto
// ao tanque, à bancada, à escrivaninha e ao rádio no sistema XYZ da engine.
constexpr std::array<Agenda,4> agendas{{
    {{4.12f,0,1.07f},{.64f,0,10.6f},{4.04f,3,11.96f},22*60+15,5*60+45,pi,0,14,8},
    {{6.21f,0,9.84f},{4.88f,0,10.55f},{5.22f,3,10.73f},21*60+50,5*60+10,pi,.3f,18,9},
    {{1.00f,3,11.54f},{.36f,3,5.48f},{-.94f,3,11.85f},23*60+35,7*60+10,pi,0,16,6},
    {{.37f,0,4.87f},{.06f,3,1.65f},{.03f,3,.27f},21*60+25,6*60+40,pi,-pi*.5f,12,7}
}};

vec2 xz(vec3 p) { return {p.x,p.z}; }
vec3 point(vec2 x, float y) { return {x.x,y,x.y}; }
vec2 across(vec2 x) { return {-x.y,x.x}; }
float norm2(vec3 v) { return glm::dot(v,v); }
float norm2(vec2 v) { return glm::dot(v,v); }
bool inside(vec2 p, vec2 lo, vec2 hi) {
    return p.x >= lo.x && p.y >= lo.y && p.x <= hi.x && p.y <= hi.y;
}
bool active(const Room& room, int i) {
    return i != room.rug() && (size_t(i) >= room.removed.size() || !room.removed[i]);
}
Body posed(const Room& room, const View& view, int i) {
    Body b = room.bodies[i];
    if (i < room.rug() && size_t(i) < view.motion.size()) {
        vec4 motion = view.motion[i];
        if (motion.x == 0 && motion.y == 0) motion.x = 1;
        const vec2 axis(motion);
        const glm::mat2 rotation(axis,across(axis));
        b.center = rotation*b.center+vec2(motion.z,motion.w);
        b.axis = rotation*b.axis;
    }
    return b;
}
vec2 local(const Body& b, vec3 p) {
    const vec2 d = xz(p)-b.center;
    return {glm::dot(d,b.axis),glm::dot(d,across(b.axis))};
}
bool segmentBox(vec3 a, vec3 b, vec3 low, vec3 high, float enter = 0, float leave = 1) {
    const vec3 delta = b-a;
    for (int i = 0; i < 3; ++i) {
        if (std::abs(delta[i]) < 1e-6f) {
            if (a[i] < low[i] || a[i] > high[i]) return false;
        } else {
            const float t = (low[i]-a[i])/delta[i], u = (high[i]-a[i])/delta[i];
            enter = std::max(enter,std::min(t,u));
            leave = std::min(leave,std::max(t,u));
            if (enter > leave) return false;
        }
    }
    return true;
}
float ramp(const StairFlight& f, vec2 p) { return f.floor+3.f*(p.y-f.rect.z)/(f.rect.w-f.rect.z); }
bool onFlight(const StairFlight& f, vec2 p) { return inside(p,{f.rect.x,f.rect.z},{f.rect.y,f.rect.w}); }
bool insideLot(vec2 p) { return inside(p,{-7,-7},{12,20}); }

float support(const Room& room, vec2 p, float maximum) {
    float y = missing;
    for (const auto& flight : room.flights) {
        if (!onFlight(flight,p)) continue;
        const float h = ramp(flight,p);
        if (h <= maximum) y = std::max(y,h);
    }
    if (room.hasNavigation) {
        for (const auto& slab : room.slabs)
            if (slab.top > y && slab.top <= maximum && inside(p,slab.low,slab.high)) y = slab.top;
    } else {
        for (const auto& zone : room.zones) {
            if (zone.floor <= y || zone.floor > maximum || !inside(p,zone.low,zone.high)) continue;
            if (std::ranges::none_of(room.flights,[&](const auto& f) {
                return zone.floor == f.floor+3.f && onFlight(f,p);
            })) y = zone.floor;
        }
    }
    if (y < 0 && maximum >= 0 && insideLot(p) && !room.zone(point(p,0))) y = 0;
    return y;
}
void turn(Actor& actor, float yaw, float dt) {
    const float delta = std::remainder(yaw-actor.yaw,2*pi);
    actor.yaw += std::clamp(delta,-5.f*dt,5.f*dt);
}
void face(Actor& actor, vec3 target, float dt) {
    const vec2 d = xz(target-actor.feet);
    if (glm::dot(d,d) > .0004f) turn(actor,std::atan2(d.x,d.y),dt);
}
bool asleepAt(const Agenda& a, float minute) { return minute >= a.bedtime || minute < a.wakes; }
float audible(const Room& room, const View& view, vec3 ears, vec3 origin, float strength) {
    const float distance = glm::length(ears-origin);
    if (distance >= 10.f) return 0;
    return strength*(lineOfSight(room,view,ears,origin) ? 1.f : .38f)/(1.f+.19f*distance);
}
vec3 pipePosition(float progress) {
    if (progress <= pipeBendDistance) return pipeTop+(pipeLowerBend-pipeTop)*(progress/pipeBendDistance);
    return {pipeBottom.x,pipeLength-progress,pipeBottom.z};
}
float pipeCoordinate(vec3 position) {
    const vec3 bend = pipeLowerBend-pipeTop;
    const float diagonal = std::clamp(glm::dot(position-pipeTop,bend)/norm2(bend),0.f,1.f)*pipeBendDistance;
    const float vertical = std::clamp(pipeLength-position.y,pipeBendDistance,pipeLength);
    return norm2(position-pipePosition(diagonal)) < norm2(position-pipePosition(vertical)) ? diagonal : vertical;
}
bool atSofa(vec3 feet) {
    const auto horizontal = xz(feet-sofa);
    return feet.y >= -.05f && feet.y < .62f && glm::dot(horizontal,horizontal) < .40f*.40f;
}
} // namespace

bool lineOfSight(const Room& room, const View& view, const vec3& from, const vec3& to) {
    if (norm2(from-to) < 1e-10f) return true;
    for (const auto& slab : room.slabs)
        if (segmentBox(from,to,point(slab.low,slab.bottom),point(slab.high,slab.top),1e-4f,.9999f)) return false;
    for (int i = 0; i < int(room.bodies.size()); ++i) {
        if (!active(room,i)) continue;
        const auto b = posed(room,view,i);
        if (segmentBox({local(b,from),from.y},{local(b,to),to.y},
                       {-b.half,b.bottom},{b.half,b.top},1e-4f,.9999f)) return false;
    }
    // Pacotes sem NAV1 só descrevem a área dos setores e os rasgos da escada.
    if (!room.hasNavigation && from.y != to.y) {
        for (const auto& zone : room.zones) {
            const float t = (zone.floor-from.y)/(to.y-from.y);
            if (t <= 1e-4f || t >= .9999f) continue;
            const vec2 p = xz(from+(to-from)*t);
            if (inside(p,zone.low,zone.high) && std::ranges::none_of(room.flights,[&](const auto& f) {
                return zone.floor == f.floor+3.f && onFlight(f,p);
            })) return false;
        }
    }
    return true;
}

struct Behavior::State {
    struct Node {
        vec3 p;
        int column, parent = -1, heapIndex = -1;
        unsigned search = 0;
        float cost{}, rank{};
    };
    struct Column { int begin{}, end{}; };
    struct Waypoint { vec3 p; bool climb; };
    struct Route {
        std::vector<Waypoint> points;
        vec3 goal{};
        size_t next{};
        float retry{};
        bool assigned{};
        void clear() { points.clear(); next = 0; retry = 0; assigned = false; }
    };
    struct Memory {
        vec3 cue{}, hide{};
        float heard{}, startled{}, wait{};
        bool nextTask{}, resting{}, sofa{};
        float falling{};
    };
    enum class Phase { Host, Leaving, ToPipe, DownPipe, Forage, Retreat, UpPipe, Returning, Free, Hidden };
    const Room* room{};
    std::array<Route,ActorCount> routes;
    std::array<Memory,4> memory{};
    std::vector<Node> nodes;
    std::vector<Column> columns;
    std::vector<int> heap, reverse;
    // Índice métrico para obstáculos estáticos. Folhas e os dois móveis
    // manipuláveis usam sempre a pose de View, fora desse índice.
    std::vector<std::vector<int>> buckets;
    std::array<Body,32> moving{};
    vec2 origin{};
    ivec2 dimensions{}, bucketSize{};
    size_t bodyCount{}, slabCount{}, flightCount{}, zoneCount{};
    unsigned search{};
    int movingCount{};
    float elapsed{}, observed{}, huntAfter{}, phaseTime{}, alarm{}, pipeProgress{};
    float creatureMemory{}, creatureHurt{}, creatureFall{};
    vec3 creatureCue{}, refuge{};
    bool restArmed{}, mealCompleted{}, noiseHigh{}, feedbackHigh{}, fleeing{}, externalClock{};
    Phase phase = Phase::Host;

    int column(ivec2 i) const { return i.x+i.y*dimensions.x; }
    ivec2 index(vec2 p) const { return ivec2(glm::floor((p-origin)/cell)); }
    bool contains(ivec2 i) const { return i.x >= 0 && i.y >= 0 && i.x < dimensions.x && i.y < dimensions.y; }
    ivec2 bucket(vec2 p) const { return glm::clamp(ivec2(glm::floor(p-origin)),ivec2(0),bucketSize-1); }
    void rebuild(const Room& geometry) {
        room = &geometry;
        bodyCount = room->bodies.size();
        slabCount = room->slabs.size();
        flightCount = room->flights.size();
        zoneCount = room->zones.size();
        movingCount = std::clamp(room->rug(),0,int(std::min(moving.size(),bodyCount)));
        origin = {-7.04f,-7.04f};
        vec2 high{12.16f,20.16f};
        auto extend = [&](vec2 lo, vec2 hi) {
            origin = glm::min(origin,lo-vec2(cell));
            high = glm::max(high,hi+vec2(cell));
        };
        for (const auto& z : room->zones) extend(z.low,z.high);
        for (const auto& s : room->slabs) extend(s.low,s.high);
        for (const auto& f : room->flights) extend({f.rect.x,f.rect.z},{f.rect.y,f.rect.w});
        dimensions = ivec2(glm::ceil((high-origin)/cell));
        bucketSize = ivec2(glm::ceil(high-origin))+1;
        buckets.resize(size_t(bucketSize.x)*bucketSize.y);
        for (auto& entries : buckets) entries.clear();
        for (int i = movingCount; i < int(bodyCount); ++i) {
            const auto& b = room->bodies[i];
            const vec2 half = glm::abs(b.axis)*b.half.x+glm::abs(across(b.axis))*b.half.y;
            const auto lo = bucket(b.center-half), hi = bucket(b.center+half);
            for (int y = lo.y; y <= hi.y; ++y)
                for (int x = lo.x; x <= hi.x; ++x) buckets[x+y*bucketSize.x].push_back(i);
        }
        columns.resize(size_t(dimensions.x)*dimensions.y);
        nodes.clear();
        for (int i = 0; i < int(columns.size()); ++i) {
            const vec2 p = origin+cell*(vec2(i%dimensions.x,i/dimensions.x)+.5f);
            auto& range = columns[i];
            range.begin = int(nodes.size());
            auto add = [&](float y) {
                if (y == missing) return;
                for (int j = range.begin; j < int(nodes.size()); ++j)
                    if (std::abs(nodes[j].p.y-y) < .025f) return;
                nodes.push_back({point(p,y),i});
            };
            if (insideLot(p) && !room->zone(point(p,0))) add(0);
            for (const auto& f : room->flights) if (onFlight(f,p)) add(ramp(f,p));
            if (room->hasNavigation) {
                for (const auto& s : room->slabs) if (inside(p,s.low,s.high)) add(s.top);
            } else {
                for (const auto& z : room->zones)
                    if (inside(p,z.low,z.high)) add(support(*room,p,z.floor+.001f));
            }
            range.end = int(nodes.size());
        }
        heap.reserve(nodes.size());
        reverse.reserve(nodes.size());
        for (auto& route : routes) {
            route.points.reserve(nodes.size()*2+1);
            route.clear();
        }
    }

    void updateGeometry(const View& view) {
        if (bodyCount != room->bodies.size() || slabCount != room->slabs.size() ||
            flightCount != room->flights.size() || zoneCount != room->zones.size()) rebuild(*room);
        for (int i = 0; i < movingCount; ++i) moving[i] = posed(*room,view,i);
    }

    bool clear(vec3 a, vec3 b, const Profile& profile, bool stairs = false) const {
        const float radius = profile.radius, height = profile.height;
        const float y0 = std::min(a.y,b.y), y1 = std::max(a.y,b.y);
        // As lajes definem o apoio e o teto. Não alargar a laje no plano:
        // o patamar toca a lateral do lance, não o centro dos pés.
        for (const auto& s : room->slabs)
            if (s.top > y0+.026f && s.bottom < y1+height &&
                segmentBox(a,b,point(s.low,s.bottom-height),point(s.high,s.top-.026f))) return false;
        auto hits = [&](int i, const Body& box) {
            // Só a criatura se comprime na folga física sob as folhas.
            const float clearance = i < room->doors && profile.doorClearance > 0 ? profile.doorClearance : height;
            if (box.top <= y0+.026f || box.bottom >= y1+clearance || !active(*room,i)) return false;
            const vec2 half = box.half+radius;
            if (!segmentBox({local(box,a),a.y},{local(box,b),b.y},
                            {-half,box.bottom-clearance},{half,box.top-.026f})) return false;
            // Espelho final: o raio alcança sua borda antes do centro do pé.
            return !stairs || std::ranges::none_of(room->flights,[&](const auto& f) {
                if (box.top >= f.floor+3 || box.top < f.floor+2.55f ||
                    box.center.y-box.half.y < f.rect.w-.16f) return false;
                const vec3 lower = a.y < b.y ? a : b;
                const vec2 p = xz(lower);
                if (!onFlight(f,p) || std::abs(lower.y-ramp(f,p)) > .08f) return false;
                const float front = std::min(p.y+radius,f.rect.w);
                return ramp(f,{p.x,front})+.026f >= box.top;
            });
        };
        for (int i = 0; i < movingCount; ++i) if (hits(i,moving[i])) return false;
        const auto lo = bucket(glm::min(xz(a),xz(b))-radius), hi = bucket(glm::max(xz(a),xz(b))+radius);
        for (int y = lo.y; y <= hi.y; ++y)
            for (int x = lo.x; x <= hi.x; ++x)
                for (int i : buckets[x+y*bucketSize.x]) if (hits(i,room->bodies[i])) return false;
        return true;
    }

    bool walk(vec3 a, vec3 b, const Profile& profile) const {
        if (std::abs(a.y-b.y) > step+.001f || !clear(a,b,profile,true)) return false;
        const int samples = std::max(1,int(std::ceil(glm::length(xz(b-a))/.075f)));
        for (int i = 0; i <= samples; ++i) {
            const vec3 p = a+(b-a)*(float(i)/samples);
            if (support(*room,xz(p),p.y+.091f) < p.y-.105f) return false;
        }
        return true;
    }

    // Em um recorte real da laje, a criatura pode se prender à borda e
    // descer/subir pelo vão. Os dois segmentos têm de caber na geometria.
    bool gap(vec3 a, vec3 b, const Profile& profile) const {
        if (std::abs(a.y-b.y) < .6f || std::abs(a.y-b.y) > 3.25f) return false;
        if (a.y < b.y) std::swap(a,b);
        const vec3 lip{b.x,a.y,b.z};
        const float there = support(*room,xz(lip),lip.y+.01f);
        return there < lip.y-.25f && clear(a,lip,profile) && clear(lip,b,profile);
    }

    int nearest(vec3 at, const Profile& profile, bool start) const {
        const auto center = index(xz(at));
        const auto* zone = room->zone(at+vec3(0,.04f,0));
        const bool connect = start || walk(at,at,profile);
        int best = -1;
        float distance = start ? .50f*.50f : 1.28f*1.28f;
        const int extent = start ? 4 : 8;
        for (int z = -extent; z <= extent; ++z) for (int x = -extent; x <= extent; ++x) {
            const auto pos = center+ivec2(x,z);
            if (!contains(pos)) continue;
            const auto [begin,end] = columns[column(pos)];
            for (int i = begin; i < end; ++i) {
                const auto p = nodes[i].p;
                if (const float d = norm2(at-p); d < distance && std::abs(at.y-p.y) <= step &&
                    (connect ? walk(at,p,profile) : (!zone || room->zone(p+vec3(0,.04f,0)) == zone) && clear(p,p,profile,true))) {
                    best = i;
                    distance = d;
                }
            }
        }
        return best;
    }

    void promote(int position) {
        const int i = heap[position];
        while (position) {
            const int parent = (position-1)/2;
            if (nodes[heap[parent]].rank <= nodes[i].rank) break;
            nodes[heap[parent]].heapIndex = position;
            heap[position] = heap[parent];
            position = parent;
        }
        heap[position] = i;
        nodes[i].heapIndex = position;
    }
    int pop() {
        const int result = heap.front(), last = heap.back();
        heap.pop_back();
        if (!heap.empty()) {
            int pos = 0;
            for (int left = 1; left < int(heap.size()); left = 2*pos+1) {
                const int right = left+1;
                const int child = right < int(heap.size()) && nodes[heap[right]].rank < nodes[heap[left]].rank ? right : left;
                if (nodes[heap[child]].rank >= nodes[last].rank) break;
                heap[pos] = heap[child];
                nodes[heap[pos]].heapIndex = pos;
                pos = child;
            }
            heap[pos] = last;
            nodes[last].heapIndex = pos;
        }
        nodes[result].heapIndex = -1;
        return result;
    }

    void plan(Route& route, vec3 from, vec3 goal, int actor) {
        route.points.clear(); route.next = 0;
        const auto& profile = profiles[actor];
        if (walk(from,goal,profile)) {
            route.points.push_back({goal,false});
            return;
        }
        const int start = nearest(from,profile,true), end = nearest(goal,profile,false);
        if (start < 0 || end < 0) return;
        heap.clear();
        if (++search == 0) {
            for (auto& n : nodes) n.search = 0;
            ++search;
        }
        auto queue = [&](int i, int parent, float cost) {
            auto& n = nodes[i];
            if (n.search != search || n.heapIndex < 0) {
                n.heapIndex = int(heap.size());
                heap.push_back(i);
            }
            n.search = search;
            n.parent = parent;
            n.cost = cost;
            n.rank = cost+glm::length(n.p-nodes[end].p);
            promote(n.heapIndex);
        };
        queue(start,-1,0);
        while (!heap.empty()) {
            const int i = pop();
            const auto& n = nodes[i];
            if (i == end) {
                reverse.clear();
                for (int j = i; j >= 0; j = nodes[j].parent) reverse.push_back(j);
                vec3 previous = nodes[start].p;
                for (auto k = reverse.rbegin(); k != reverse.rend(); ++k) {
                    const vec3 q = nodes[*k].p;
                    const bool climb = std::abs(previous.y-q.y) > step;
                    if (climb) route.points.push_back({previous.y > q.y ? vec3(q.x,previous.y,q.z) : vec3(previous.x,q.y,previous.z),true});
                    route.points.push_back({q,climb});
                    previous = q;
                }
                if (walk(nodes[end].p,goal,profile)) route.points.push_back({goal,false});
                return;
            }
            const ivec2 center{n.column%dimensions.x,n.column/dimensions.x};
            for (int z = -1; z <= 1; ++z) for (int x = -1; x <= 1; ++x) {
                if (!x && !z) continue;
                const auto pos = center+ivec2(x,z);
                if (!contains(pos)) continue;
                const auto [first,last] = columns[column(pos)];
                for (int j = first; j < last; ++j) {
                    const auto& m = nodes[j];
                    const float h = std::abs(n.p.y-m.p.y);
                    const float cost = n.cost+(h <= step ? glm::length(n.p-m.p) : glm::length(xz(n.p-m.p))+h);
                    if (m.search == search && cost >= m.cost) continue;
                    if (h <= step ? walk(n.p,m.p,profile) : actor == Parasite && gap(n.p,m.p,profile)) queue(j,i,cost);
                }
            }
        }
    }

    bool move(Actor& actor, int id, vec3 goal, float dt, float pace = 1) {
        auto& route = routes[id];
        route.retry = std::max(0.f,route.retry-dt);
        const float redirect = id == Parasite ? .05f : .26f;
        if (!route.assigned || norm2(goal-route.goal) > redirect*redirect) {
            route.clear(); route.assigned = true; route.goal = goal;
        }
        if (route.points.empty() && route.retry == 0) {
            plan(route,actor.feet,goal,id);
            route.retry = .85f;
        }
        const auto& profile = profiles[id];
        const float speed = profile.speed*pace/(1.f+std::max(0.f,actor.hurt)*.75f);
        float budget = speed*dt, traveled = 0;
        while (route.next < route.points.size()) {
            const auto waypoint = route.points[route.next];
            const vec3 d = waypoint.p-actor.feet;
            const float length = glm::length(d);
            if (length < .001f) { ++route.next; continue; }
            if (budget <= 0) break;
            const float amount = std::min({length,budget,.08f});
            const vec3 p = actor.feet+d*(amount/length);
            if (!(waypoint.climb ? clear(actor.feet,p,profile) : walk(actor.feet,p,profile))) {
                route.points.clear(); route.next = 0; route.retry = .25f;
                break;
            }
            face(actor,p,amount/speed);
            actor.feet = p;
            budget -= amount;
            traveled += amount;
        }
        actor.speed = traveled/dt;
        return (!route.points.empty() && route.next == route.points.size()) || norm2(actor.feet-goal) < .0064f;
    }

    bool mouthOpen(vec3 mouth) const { return walk(mouth,mouth,profiles[Parasite]); }

    bool enterPipe(Actor& bug, bool down) {
        const vec3 mouth = down ? pipeTop : pipeBottom;
        if (norm2(bug.feet-mouth) > 1e-6f || !mouthOpen(mouth)) return false;
        pipeProgress = down ? 0.f : pipeLength;
        bug.visible = false;
        transition(down ? Phase::DownPipe : Phase::UpPipe);
        return true;
    }

    void traversePipe(Actor& bug, bool down, float dt) {
        // Enquanto oculto, uma alteração externa de pose/visibilidade prevalece.
        if (bug.visible || norm2(bug.feet-pipePosition(pipeProgress)) > 1e-5f) {
            transition(bug.visible ? Phase::Returning : Phase::Hidden);
            return;
        }
        const float next = std::clamp(pipeProgress+(down ? 1.f : -1.f)*profiles[Parasite].speed*dt,0.f,pipeLength);
        const bool exit = down ? next == pipeLength : next == 0.f;
        if (exit && !mouthOpen(down ? pipeBottom : pipeTop)) {
            if (mouthOpen(down ? pipeTop : pipeBottom)) transition(down ? Phase::UpPipe : Phase::DownPipe);
            return;
        }
        const vec3 destination = pipePosition(next);
        face(bug,destination,dt);
        bug.feet = destination;
        bug.speed = std::abs(next-pipeProgress)/dt;
        pipeProgress = next;
        if (exit) {
            bug.visible = true;
            transition(down ? Phase::Forage : Phase::Returning);
        }
    }

    bool fall(Actor& actor, int id, float& velocity, float dt) {
        const float floor = support(*room,xz(actor.feet),actor.feet.y+.025f);
        if (floor >= actor.feet.y-.045f || !std::isfinite(floor)) { velocity = 0; return false; }
        const vec3 p{actor.feet.x,std::max(floor,actor.feet.y-(velocity+4.9f*dt)*dt),actor.feet.z};
        velocity += 9.8f*dt;
        if (clear(actor.feet,p,profiles[id])) actor.feet = p;
        else velocity = 0;
        routes[id].clear();
        return true;
    }

    void reset(const GameState& game) {
        memory = {};
        for (auto& route : routes) route.clear();
        elapsed = observed = game.elapsed;
        huntAfter = phaseTime = alarm = creatureMemory = creatureFall = 0;
        restArmed = game.elapsed >= (24.f*60-startMinute)*60/clockRate;
        mealCompleted = noiseHigh = feedbackHigh = fleeing = externalClock = false;
        const auto& bug = game.actors[Parasite];
        const auto& host = game.actors[Daren];
        creatureHurt = bug.hurt;
        if (game.expelled) phase = Phase::Free;
        else if (bug.visible) phase = Phase::Forage;
        else if (norm2(bug.feet-host.feet) < .025f) phase = Phase::Host;
        else {
            pipeProgress = pipeCoordinate(bug.feet);
            phase = norm2(bug.feet-pipePosition(pipeProgress)) < 1e-5f
                ? (host.feet.y > 2.75f ? Phase::UpPipe : Phase::DownPipe) : Phase::Hidden;
        }
    }

    void resident(GameState& game, const View& view, int id, float minute, float dt, bool freshNoise, bool freshFeedback) {
        auto& actor = game.actors[id];
        if (!actor.alive || !actor.visible) return;
        actor.speed = 0;
        auto& m = memory[id];
        const auto& a = agendas[id];
        const auto& p = profiles[id];
        m.heard = std::max(0.f,m.heard-dt);
        m.startled = std::max(0.f,m.startled-dt);
        const vec3 eyes = actor.feet+vec3(0,p.height-.12f,0);
        const auto& bug = game.actors[Parasite];
        const vec3 bugPoint = bug.feet+vec3(0,.05f,0);
        const vec3 look{std::sin(actor.yaw),0,std::cos(actor.yaw)};
        const vec3 direction = bugPoint-eyes;
        const float range = norm2(direction);
        const bool saw = bug.alive && bug.visible && range < 25.f &&
            glm::dot(look,direction) > .34f*std::sqrt(range) && lineOfSight(*room,view,eyes,bugPoint);
        // O caso publica a microfonia medida na criatura ou no hospedeiro.
        // Sem posição da caixa no estado compartilhado, esse ponto é o foco audível.
        const vec3 resonance = bug.visible ? bugPoint : game.actors[Daren].feet+vec3(0,.70f,0);
        const bool heardFeedback = freshFeedback && audible(*room,view,eyes,resonance,game.feedback) > p.hearing;
        if (saw || heardFeedback || (freshNoise && audible(*room,view,eyes,view.eye,game.noise) > p.hearing)) {
            if (m.heard == 0) {
                m.startled = id == Daren ? .65f : .32f;
                m.hide = id == Nilo && std::abs(actor.feet.y-a.rest.y) > 1.f ? agendas[Daren].activity : a.rest;
            }
            m.cue = saw ? bugPoint : heardFeedback ? resonance : view.eye;
            m.heard = p.memory;
        }
        const bool lying = asleepAt(a,minute);
        const bool onSofa = id == Daren && atSofa(actor.feet);
        if (actor.hurt >= 1.f || (id == Daren && game.critical && !game.rescued)) { m.resting = false; return; }
        if (onSofa) m.sofa = true;
        if (!(onSofa && lying && !game.evacuated && actor.feet.y > .045f) && fall(actor,id,m.falling,dt)) {
            m.resting = false;
            if (m.sofa && actor.feet.y < .62f && m.falling == 0)
                if (const auto access = sofaAccess(actor.feet,p))
                    crawl(actor,{access->x,actor.feet.y,access->z},p,dt);
            return;
        }
        if (!lying) m.resting = false;
        if (minute >= a.wakes && minute < a.wakes+1) m.sofa = false;
        if (game.speaking == id || actor.talk > .01f) { face(actor,view.eye,dt); return; }
        if (game.evacuated) {
            m.resting = false;
            move(actor,id,evacuation[id],dt,1.25f);
            return;
        }
        if (m.heard > 0) {
            m.resting = false;
            if (m.startled > 0 || id == Daren) { face(actor,m.cue,dt); return; }
            if (id == Mara) {
                vec3 source{m.cue.x,actor.feet.y,m.cue.z};
                const vec3 d = source-actor.feet;
                if (norm2(d) > 1.8f && std::abs(m.cue.y-actor.feet.y) < 2.6f)
                    move(actor,id,source-.80f*glm::normalize(d),dt,1.12f);
                face(actor,m.cue,dt);
                return;
            }
            if (id == Lia) {
                vec3 back = actor.feet-m.cue;
                back.y = 0;
                if (norm2(back) < 2.3f*2.3f && norm2(back) > .01f) {
                    if (m.startled == 0 && norm2(m.hide-a.rest) < .01f) m.hide = actor.feet+.85f*glm::normalize(back);
                    move(actor,id,m.hide,dt,1.12f);
                }
                face(actor,m.cue,dt);
                return;
            }
            move(actor,id,m.hide,dt,1.20f);
            return;
        }
        if (lying) {
            const vec3 rest = m.sofa ? sofa : a.rest;
            if (m.resting && norm2(actor.feet-rest) > .55f*.55f) m.resting = false;
            if (!m.resting) m.resting = (onSofa && actor.feet.y > .045f) || move(actor,id,rest,dt,.77f);
            if (m.resting) turn(actor,m.sofa ? pi : 0.f,dt);
            return;
        }
        const bool lastTask = minute >= a.bedtime-10 && minute < a.bedtime;
        const bool activity = lastTask ? id == Daren || id == Mara : m.nextTask;
        if (move(actor,id,activity ? a.activity : a.home,dt)) {
            turn(actor,activity ? a.activityYaw : a.homeYaw,dt);
            m.wait += dt;
            if (!lastTask && m.wait >= (activity ? a.pauseActivity : a.pauseHome)) {
                m.wait = 0;
                m.nextTask = !m.nextTask;
            }
        } else m.wait = 0;
    }

    void transition(Phase next) {
        phase = next;
        phaseTime = 0;
        routes[Parasite].clear();
    }
    std::optional<vec3> sofaAccess(vec3 perch, const Profile& profile) const {
        auto safe = [&](vec3 floor) {
            const vec3 edge{floor.x,perch.y,floor.z};
            return walk(floor,floor,profile) && clear(floor,edge,profile) && clear(edge,perch,profile);
        };
        const vec3 floor = point(xz(perch),0.f);
        if (safe(floor)) return floor;
        for (const float distance : {.24f,.48f,.72f})
            for (const vec2 direction : std::array{vec2(0,1),vec2(1,0),vec2(-1,0),vec2(0,-1),
                    vec2(.7071f,.7071f),vec2(-.7071f,.7071f),vec2(.7071f,-.7071f),vec2(-.7071f,-.7071f)}) {
                const vec3 edge = floor+point(distance*direction,0.f);
                if (safe(edge)) return edge;
            }
        return std::nullopt;
    }

    bool crawl(Actor& actor, vec3 target, const Profile& profile, float dt) const {
        const vec3 delta = target-actor.feet;
        const float length = glm::length(delta);
        if (length < .001f) return true;
        const float amount = std::min(length,profile.speed*dt);
        const vec3 next = actor.feet+delta*(amount/length);
        if (!clear(actor.feet,next,profile)) return false;
        face(actor,next,dt);
        actor.feet = next;
        actor.speed = amount/dt;
        return amount == length;
    }

    bool dropCreature(Actor& bug, float dt) {
        const auto& route = routes[Parasite];
        return (route.next == route.points.size() || !route.points[route.next].climb) &&
            fall(bug,Parasite,creatureFall,dt);
    }

    vec3 chooseRefuge(vec3 from, vec3 danger) {
        constexpr std::array choices{shelter, vec3(3.35f,0,9.8f), vec3(6.14f,0,11.48f),
            vec3(-.06f,0,.84f), vec3(-1.95f,0,5.4f), vec3(4.75f,3,9.52f), vec3(-1.6f,3,7.f),
            vec3(5.25f,0,-1.65f), vec3(6.21f,0,14.64f)};
        std::array<std::pair<float,vec3>,choices.size()> candidates;
        size_t count = 0;
        for (const auto& p : choices) {
            const float distance = norm2(p-from);
            if (std::abs(p.y-from.y) > .5f || distance < .25f || !mouthOpen(p)) continue;
            const float score = std::min(25.f,norm2(p-danger))-.85f*distance;
            size_t slot = count++;
            while (slot && candidates[slot-1].first < score) {
                candidates[slot] = candidates[slot-1];
                --slot;
            }
            candidates[slot] = {score,p};
        }
        auto& route = routes[Parasite];
        for (size_t i = 0; i < count; ++i) {
            const auto p = candidates[i].second;
            plan(route,from,p,Parasite);
            if (route.points.empty()) continue;
            route.assigned = true;
            route.goal = p;
            return p;
        }
        route.clear();
        return from;
    }

    void parasite(GameState& game, const View& view, float minute, float dt, bool freshNoise) {
        auto& bug = game.actors[Parasite];
        const auto& host = game.actors[Daren];
        if (!bug.alive) return;
        bug.speed = 0;
        if (phase != Phase::Free && !host.alive) { bug.visible = false; return; }
        if (bug.hurt >= 1.f) return;
        const bool insidePipe = phase == Phase::DownPipe || phase == Phase::UpPipe;
        if (!bug.visible && !insidePipe && phase != Phase::Host) return;
        if (phase == Phase::Hidden) transition(Phase::Returning);
        if (phase == Phase::Host && bug.visible) transition(Phase::Returning);
        const bool resting = host.visible && memory[Daren].resting && game.speaking != Daren && host.talk <= .01f;
        if (resting && !restArmed) {
            huntAfter = elapsed+mealDelay;
            restArmed = true;
        }
        phaseTime += dt;
        creatureMemory = std::max(0.f,creatureMemory-dt);
        const bool wasAlarmed = alarm > 0;
        alarm = game.feedback > 0 ? .85f : std::max(0.f,alarm-dt);
        const vec3 ears = bug.feet+vec3(0,.06f,0);
        const vec3 beam = ears-view.eye;
        const bool lit = view.flashlight && bug.visible && norm2(beam) < 36.f &&
            glm::dot(view.forward,beam) > .87f*glm::length(beam) && lineOfSight(*room,view,view.eye,ears);
        const bool injured = bug.hurt > creatureHurt;
        creatureHurt = bug.hurt;
        if ((alarm > 0 && !wasAlarmed) || injured || (lit && !fleeing)) {
            fleeing = true;
            creatureMemory = 4.f;
            if (phase == Phase::Free) refuge = chooseRefuge(bug.feet,view.eye);
        } else if (freshNoise && !fleeing && audible(*room,view,ears,view.eye,game.noise) > .16f) {
            creatureCue = {view.eye.x,bug.feet.y,view.eye.z};
            creatureMemory = 3.5f;
        }
        if (creatureMemory == 0 && alarm == 0) fleeing = false;
        const bool frightened = alarm > 0 || lit || fleeing;
        const bool upstairs = host.feet.y > 2.75f;
        const bool lower = bug.feet.y < .4f;
        const auto& profile = profiles[Parasite];
        switch (phase) {
        case Phase::Host:
            bug.feet = host.feet;
            if (resting && !game.critical && !game.evacuated && minute < nightLimit &&
                elapsed >= huntAfter && !frightened) {
                bug.visible = true;
                mealCompleted = false;
                transition(Phase::Leaving);
            }
            break;
        case Phase::Leaving:
            if (frightened || !resting) { transition(Phase::Returning); break; }
            if (atSofa(host.feet) && host.feet.y > .045f && std::abs(bug.feet.y-host.feet.y) < .001f) {
                const auto access = sofaAccess(host.feet,profile);
                if (!access || !crawl(bug,{access->x,host.feet.y,access->z},profile,dt)) break;
                transition(Phase::Forage);
                break;
            }
            if (fall(bug,Parasite,creatureFall,dt)) break;
            transition(upstairs && mouthOpen(pipeTop) && mouthOpen(pipeBottom) ? Phase::ToPipe : Phase::Forage);
            break;
        case Phase::ToPipe:
            if (frightened || !resting) transition(Phase::Returning);
            else if (phaseTime > 5.f || !mouthOpen(pipeTop) || !mouthOpen(pipeBottom)) transition(Phase::Forage);
            else if (move(bug,Parasite,pipeTop,dt,1.1f)) enterPipe(bug,true);
            break;
        case Phase::DownPipe:
            if (frightened && mouthOpen(pipeTop)) transition(Phase::UpPipe);
            else traversePipe(bug,true,dt);
            break;
        case Phase::Forage:
            if (frightened || phaseTime > 17.f || !resting) {
                mealCompleted = phaseTime > 17.f;
                transition(Phase::Retreat);
            } else if (dropCreature(bug,dt)) {
                break;
            } else if (creatureMemory > 0) {
                move(bug,Parasite,creatureCue,dt,.82f);
                face(bug,creatureCue,dt);
            } else move(bug,Parasite,phaseTime < 9.f ? laundry : shelter,dt);
            break;
        case Phase::Retreat:
            if (!upstairs || !lower || phaseTime > 6.f || !mouthOpen(pipeBottom) || !mouthOpen(pipeTop))
                transition(Phase::Returning);
            else if (move(bug,Parasite,pipeBottom,dt,1.36f)) enterPipe(bug,false);
            break;
        case Phase::UpPipe:
            traversePipe(bug,false,dt);
            break;
        case Phase::Returning: {
            if (!host.visible) break;
            const bool perched = atSofa(host.feet) && host.feet.y > .045f;
            if (perched) {
                if (norm2(bug.feet-host.feet) >= .0025f) {
                    const auto access = sofaAccess(host.feet,profile);
                    if (!access) break;
                    const vec3 edge{access->x,host.feet.y,access->z};
                    if (std::abs(bug.feet.y-host.feet.y) < .001f && clear(bug.feet,host.feet,profile))
                        crawl(bug,host.feet,profile,dt);
                    else if (norm2(xz(bug.feet-*access)) < 1e-6f) crawl(bug,edge,profile,dt);
                    else move(bug,Parasite,*access,dt,1.28f);
                }
            } else move(bug,Parasite,host.feet,dt,1.28f);
            if (norm2(bug.feet-host.feet) < .0025f &&
                (perched ? clear(bug.feet,host.feet,profile) : walk(bug.feet,host.feet,profile))) {
                bug.visible = false;
                bug.feet = host.feet;
                huntAfter = elapsed+(mealCompleted ? mealDelay : 20.f);
                transition(Phase::Host);
            }
            break;
        }
        case Phase::Free:
            if (dropCreature(bug,dt)) break;
            if (frightened) move(bug,Parasite,refuge,dt,1.5f);
            else if (creatureMemory > 0) move(bug,Parasite,creatureCue,dt,.82f);
            else move(bug,Parasite,std::fmod(phaseTime,21.f) < 12.f ? shelter : vec3(3.35f,0,9.8f),dt);
            break;
        case Phase::Hidden:
            break;
        }
    }
};

Behavior::Behavior(const Room& room, GameState& game) : state(std::make_unique<State>()) {
    rebuild(room);
    for (int id = Mara; id < Parasite; ++id) {
        auto& a = game.actors[id];
        if (a.alive && a.visible && a.feet == vec3(0) && game.elapsed == 0) {
            a.feet = agendas[id].home;
            a.yaw = agendas[id].homeYaw;
        }
    }
    auto& bug = game.actors[Parasite];
    if (!game.expelled && bug.alive && bug.feet == vec3(0) && game.elapsed == 0) {
        bug.feet = game.actors[Daren].feet;
        bug.visible = false;
    }
    state->reset(game);
}
Behavior::~Behavior() = default;

void Behavior::rebuild(const Room& room) { state->rebuild(room); }

void Behavior::advance(GameState& game, const View& view, float dt) {
    if (!(dt > 0) || !std::isfinite(dt)) return;
    auto& s = *state;
    s.updateGeometry(view);
    if (game.elapsed < s.observed) s.reset(game);
    const bool justExpelled = game.expelled && s.phase != State::Phase::Free;
    if (justExpelled) {
        // O caso aplica o impulso e pode conter a criatura neste mesmo quadro.
        s.transition(State::Phase::Free);
        s.fleeing = false;
        s.alarm = s.creatureMemory = 0;
    }
    float seconds = 0;
    if (game.elapsed > s.observed) {
        s.externalClock = true;
        s.observed = game.elapsed;
        seconds = std::max(0.f,game.elapsed-s.elapsed);
    } else if (!s.externalClock) seconds = dt;
    const float deadline = s.elapsed+seconds;
    const int substeps = std::max(1,int(std::ceil(seconds/.25f)));
    const float interval = seconds > 0 ? seconds/substeps : std::min(dt,.25f);
    const float start = s.elapsed;
    const bool noise = game.noise >= .10f, feedback = game.feedback > 0;
    const bool freshNoise = noise && !s.noiseHigh;
    const bool freshFeedback = feedback && !s.feedbackHigh;
    s.noiseHigh = noise;
    s.feedbackHigh = feedback;
    for (int i = 0; i < substeps; ++i) {
        s.elapsed = std::min(deadline,start+interval*(i+1));
        const float minute = std::fmod(startMinute+s.elapsed*clockRate/60,24.f*60);
        for (int id = Mara; id < Parasite; ++id)
            s.resident(game,view,id,minute,interval,freshNoise && i == 0,freshFeedback && i == 0);
        if (!justExpelled) s.parasite(game,view,minute,interval,freshNoise && i == 0);
    }
}
} // namespace venn
