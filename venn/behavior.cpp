#include "behavior.hpp"
#include "acoustics.hpp"
#include "exploration.hpp"
#include "occurrence.hpp"
#include "renderer.hpp"
#include "trace.hpp"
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
        // VennFamilyReactions.cs: alerta/urgência e luto/choque por morador.
        float alert{}, urgency{}, shock{}, treatTimer{}, grief{}, distrust{};
        vec3 protectionGoal{};
        int protectionLevel{};
        std::array<bool,4> knownDead{};
        bool emptyGoal{};
    };
    enum class Phase { Host, Leaving, ToPipe, DownPipe, Forage, Retreat, UpPipe, Returning, Free, Hidden, Gone };
    // Um ruído se espalha uma vez e serve a todos os ouvidos.
    struct Heard {
        static constexpr float range = 10.f;
        Acoustics::Field field;
        vec3 origin{};
        float strength{};
        bool due{}, fresh{};
    };
    explicit State(const Acoustics& paths) : acoustics(paths) {}
    const Acoustics& acoustics;
    Heard noise, squeal;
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
    // VennHunt.cs / VennP03Combat.cs (P03Damage, Threat/Lunge/Recoil, Escape).
    bool alerted{}, grave{}, shotNotified{}, fleeThroughPipe{};
    float bodyDamage{}, panic{}, counter{}, instinctTime{}, attackProgress{}, fleeRetry{};
    float nodeLastY{}; int nodeStill{}; bool nodeAirborne{};
    int attackTarget = -1, leftDamage{}, rightDamage{}, limp{};
    vec3 attackOrigin{}, attackEnd{}, danger{}, attackPoint{};
    enum class Instinct { Still, Threat, Lunge, Recoil };
    Instinct instinct = Instinct::Still;
    float savedAlert{}, savedUrgency{}, savedShock{};

    int column(ivec2 i) const { return i.x+i.y*dimensions.x; }
    ivec2 index(vec2 p) const { return ivec2(glm::floor((p-origin)/cell)); }
    bool contains(ivec2 i) const { return i.x >= 0 && i.y >= 0 && i.x < dimensions.x && i.y < dimensions.y; }
    ivec2 bucket(vec2 p) const { return glm::clamp(ivec2(glm::floor(p-origin)),ivec2(0),bucketSize-1); }
    // O ruído chega no quadro seguinte ao que o causou, já com os caminhos que ele abriu.
    void spread(Heard& heard) const {
        if (!heard.due) return;
        acoustics.start(heard.field,heard.origin,Heard::range);
        acoustics.expand(heard.field,std::numeric_limits<int>::max());
        heard.due = false;
        heard.fresh = true;
    }
    void emit(Heard& heard, vec3 origin, float strength) const {
        heard.origin = origin;
        heard.strength = strength;
        heard.due = true;
    }
    float audible(Heard& heard, vec3 ears) const {
        const float distance = glm::length(ears-heard.field.origin);
        if (!heard.fresh || distance >= Heard::range) return 0;
        return heard.strength*acoustics.hear(heard.field,heard.field.origin,ears).gain/(1.f+.19f*distance);
    }
    void rebuild(const Room& geometry) {
        Span span(Slice::Navigation);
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
        // Quem estava a caminho refaz a rota nos quadros seguintes, um por vez.
        float wait = .03f;
        for (auto& route : routes) {
            route.points.reserve(nodes.size()*2+1);
            route.points.clear();
            route.next = 0;
            route.retry = wait;
            wait += .02f;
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
        Span span(Slice::Navigation);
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

    // O morador não divide o espaço com quem joga: para, encara e recua se ficar perto demais.
    bool giveWay(Actor& actor, int id, const View& view, float dt) {
        constexpr float personal = 1.10f, crowded = .90f;
        const float height = view.eye.y-actor.feet.y;
        const vec2 apart = xz(actor.feet-view.eye);
        const float distance = glm::length(apart);
        if (height < .3f || height > 2.f || distance >= personal) return false;
        actor.speed = 0;
        routes[id].clear();
        if (distance < crowded) {
            const auto& profile = profiles[id];
            const vec2 away = distance > .01f ? apart/distance : vec2(-std::sin(actor.yaw),-std::cos(actor.yaw));
            const float amount = std::min(profile.speed*dt,crowded-distance);
            // Encurralado, sai de lado.
            for (const vec2 way : {away,across(away),-across(away)}) {
                const vec3 p = actor.feet+vec3(way.x,0,way.y)*amount;
                if (!walk(actor.feet,p,profile)) continue;
                actor.feet = p;
                actor.speed = amount/dt;
                break;
            }
        }
        face(actor,view.eye,dt);
        return true;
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
            if (!down && fleeThroughPipe) {
                fleeThroughPipe = false;
                bug.visible = false;
                bug.speed = 0;
                transition(Phase::Gone);
            } else {
                bug.visible = true;
                transition(down ? Phase::Forage : Phase::Returning);
            }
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

    void reset(GameState& game) {
        memory = {};
        for (auto& route : routes) route.clear();
        elapsed = observed = game.elapsed;
        huntAfter = phaseTime = alarm = creatureMemory = creatureFall = 0;
        restArmed = game.elapsed >= (24.f*60-startMinute)*60/clockRate;
        mealCompleted = noiseHigh = feedbackHigh = fleeing = externalClock = false;
        alerted = grave = shotNotified = fleeThroughPipe = false;
        bodyDamage = panic = counter = instinctTime = attackProgress = fleeRetry = 0;
        attackTarget = -1; leftDamage = rightDamage = limp = 0;
        instinct = Instinct::Still;
        savedAlert = savedUrgency = savedShock = 0;
        auto& bug = game.actors[Parasite];
        const auto& host = game.actors[Daren];
        creatureHurt = bug.hurt;
        nodeStill = 0; nodeLastY = bug.feet.y; nodeAirborne = false;
        for (int i = Mara; i < Parasite; ++i) {
            lastPhysical[i] = game.physical[i];
            for (int j = Mara; j < Parasite; ++j)
                memory[i].knownDead[j] = game.physical[j] == Physical::Dead || !game.actors[j].alive;
        }
        if (game.creatureFled) { phase = Phase::Gone; bug.visible = false; }
        else if (game.expelled) phase = Phase::Free;
        else if (bug.visible) phase = Phase::Forage;
        else if (norm2(bug.feet-host.feet) < .025f) phase = Phase::Host;
        else {
            pipeProgress = pipeCoordinate(bug.feet);
            phase = norm2(bug.feet-pipePosition(pipeProgress)) < 1e-5f
                ? (host.feet.y > 2.75f ? Phase::UpPipe : Phase::DownPipe) : Phase::Hidden;
        }
    }

    static bool hardOrMore(const GameState& game) {
        return game.difficulty == Difficulty::Hard || game.difficulty == Difficulty::Extreme;
    }
    static bool deadOrAway(const GameState& game, int id) {
        return game.carried == id || game.physical[id] == Physical::Dead || !game.actors[id].alive;
    }
    static bool canWalk(const GameState& game, int id) {
        const auto& a = game.actors[id];
        if (!a.alive || a.hurt >= 1.f) return false;
        if (game.carried == id || game.support[id] != -1 || game.physical[id] == Physical::Dead ||
            game.physical[id] == Physical::Critical || game.physical[id] == Physical::Stabilized) return false;
        return !(id == Daren && game.critical && !game.rescued);
    }
    void hit(GameState& game, vec3 at, int victim, Cause cause, bool piercing = false) {
        if (game.hitCount >= game.hits.size()) return;
        game.hits[game.hitCount++] = {at,victim,cause,piercing};
    }
    float jumpReach() const {
        return 2.2f/(1.f+.19f*float(limp))/(1.f+.23f*float(leftDamage+rightDamage));
    }
    vec3 threatPoint(const GameState& game, const View& view, int target) const {
        if (target == 4) return view.eye-vec3(0,.62f,0);
        const auto& a = game.actors[target];
        return a.feet+vec3(0,memory[target].resting ? .65f : .90f,0);
    }
    int closeThreat(GameState& game, const View& view) const {
        if (!alerted || counter > 0 || grave || game.baneAway) return -1;
        // Unity exige regra de ataque; no nativo a criatura só é ameaça quando livre.
        if (phase != Phase::Forage && phase != Phase::Free) return -1;
        const auto& bug = game.actors[Parasite];
        const vec3 origin = bug.feet+vec3(0,.09f,0);
        const float best = std::min(panic > 0 ? 1.45f : 2.2f,jumpReach());
        int chosen = -1; float distance = best*best;
        for (int id = Mara; id < Parasite; ++id) {
            if (deadOrAway(game,id) || game.support[id] != -1) continue;
            const vec3 p = threatPoint(game,view,id);
            const float d = norm2(p-origin);
            if (d >= distance || !lineOfSight(*room,view,origin,p)) continue;
            distance = d; chosen = id;
        }
        if (!game.baneAway) {
            const vec3 p = threatPoint(game,view,4);
            const float d = norm2(p-origin);
            if (d < distance && lineOfSight(*room,view,origin,p)) chosen = 4;
        }
        return chosen;
    }
    void startFlight(vec3 dangerPoint, float cooldown) {
        alerted = true;
        panic = 5.5f;
        counter = cooldown;
        danger = dangerPoint;
        instinct = Instinct::Still;
        attackTarget = -1; attackProgress = 0;
        routes[Parasite].clear();
    }
    void emitAttack(GameState& game, int victim, vec3 contact, bool piercing) {
        const auto& bug = game.actors[Parasite];
        attackEnd = contact;
        hit(game,contact,victim,Cause::Creature,piercing);
        attackTarget = -1; instinct = Instinct::Recoil;
        attackProgress = 0;
        if (phase == Phase::Free) refuge = chooseRefuge(bug.feet,danger);
    }
    bool shootImpl(GameState& game, float body, int leftHits, int rightHits, bool nodule) {
        auto& bug = game.actors[Parasite];
        if (!bug.alive || phase == Phase::Gone || phase == Phase::Host) return false;
        const int prevLeft = leftDamage, prevRight = rightDamage;
        leftDamage = std::min(2,leftDamage+std::max(0,leftHits));
        rightDamage = std::min(2,rightDamage+std::max(0,rightHits));
        (void)prevLeft; (void)prevRight;
        bodyDamage = std::clamp(bodyDamage+body,0.f,1.f);
        limp = std::max(limp,int(std::floor(bodyDamage*5.f)));
        grave = bodyDamage >= .56f;
        if (nodule || bodyDamage >= 1.f) {
            bug.alive = false; bug.speed = 0; bug.hurt = 0;
            phase = Phase::Gone;
            instinct = Instinct::Still; attackTarget = -1;
            return true;
        }
        if (instinct == Instinct::Lunge) {
            attackProgress = 0; instinct = Instinct::Recoil;
            if (phase == Phase::Free) refuge = chooseRefuge(bug.feet,danger);
        } else {
            startFlight(viewDanger,grave ? 8.f : 1.15f);
            if (phase == Phase::Free) refuge = chooseRefuge(bug.feet,viewDanger);
        }
        return false;
    }
    vec3 viewDanger{};
    std::array<Physical,4> lastPhysical{};

    bool reachable(vec3 from, vec3 goal, int id) {
        if (norm2(from-goal) < .0064f) return true;
        Route probe;
        plan(probe,from,goal,id);
        return !probe.points.empty();
    }
    vec3 safeGoal(const GameState& game, int id, bool crisis) {
        const auto& a = agendas[id];
        const std::array<vec3,4> choices = crisis
            ? std::array<vec3,4>{sofa,a.rest,a.home,agendas[Daren].activity}
            : std::array<vec3,4>{a.home,agendas[Daren].activity,a.rest,sofa};
        for (const auto& p : choices)
            if (reachable(game.actors[id].feet,p,id)) return p;
        return a.home;
    }
    float injuredPace(const GameState& game, const View& view, int id) const {
        for (int other = Mara; other < Parasite; ++other) {
            if (other == id || !canWalk(game,other) || memory[other].shock > 0) continue;
            if (norm2(game.actors[other].feet-game.actors[id].feet) <= 1.05f*1.05f &&
                lineOfSight(*room,view,game.actors[other].feet+vec3(0,.8f,0),
                             game.actors[id].feet+vec3(0,.8f,0))) return .91f;
        }
        return .68f;
    }
    // O caso publica a microfonia medida na criatura ou no hospedeiro.
    // Sem posição da caixa no estado compartilhado, esse ponto é o foco audível.
    static vec3 resonance(const GameState& game) {
        const auto& bug = game.actors[Parasite];
        return bug.visible ? bug.feet+vec3(0,.05f,0) : game.actors[Daren].feet+vec3(0,.70f,0);
    }
    void resident(GameState& game, const View& view, int id, float minute, float dt) {
        auto& actor = game.actors[id];
        if (!actor.alive || !actor.visible) return;
        actor.speed = 0;
        auto& m = memory[id];
        const auto& a = agendas[id];
        const auto& p = profiles[id];
        // P06CanWalk: abrigo da F-1000, carregado, morto, crítico ou estabilizado não andam.
        if (game.support[id] != -1 || game.carried == id || game.physical[id] == Physical::Dead ||
            game.physical[id] == Physical::Critical || game.physical[id] == Physical::Stabilized)
            return;
        // Luto/descoberta de corpos: testemunhas próximas entram em choque e desconfiam.
        for (int other = Mara; other < Parasite; ++other) {
            if (other == id) continue;
            const bool dead = game.physical[other] == Physical::Dead || !game.actors[other].alive;
            if (!dead || m.knownDead[other]) continue;
            m.knownDead[other] = true;
            if (m.shock > 0 || m.grief > 0) continue;
            const float d2 = norm2(actor.feet-game.actors[other].feet);
            if (d2 > 7.f*7.f) continue;
            if (d2 > .36f && !lineOfSight(*room,view,actor.feet+vec3(0,.9f,0),
                                           game.actors[other].feet+vec3(0,.45f,0))) continue;
            m.grief = 1.f; m.distrust = std::min(1.f,m.distrust+.6f);
            m.shock = 1800.f; m.alert = 1.f; m.urgency = 1.f;
            m.protectionLevel = 0;
        }
        m.heard = std::max(0.f,m.heard-dt);
        m.startled = std::max(0.f,m.startled-dt);
        m.alert = std::max(0.f,m.alert-dt*.085f);
        m.urgency = std::max(0.f,m.urgency-dt*.11f);
        m.shock = std::max(0.f,m.shock-dt*clockRate);
        m.treatTimer = std::max(0.f,m.treatTimer-dt);
        const vec3 eyes = actor.feet+vec3(0,p.height-.12f,0);
        const auto& bug = game.actors[Parasite];
        const vec3 bugPoint = bug.feet+vec3(0,.05f,0);
        const vec3 look{std::sin(actor.yaw),0,std::cos(actor.yaw)};
        const vec3 direction = bugPoint-eyes;
        const float range = norm2(direction);
        const bool saw = bug.alive && bug.visible && range < 25.f &&
            glm::dot(look,direction) > .34f*std::sqrt(range) && lineOfSight(*room,view,eyes,bugPoint);
        const bool heardFeedback = audible(squeal,eyes) > p.hearing;
        const bool heardNoise = audible(noise,eyes) > p.hearing;
        // VennFamilyReactions.cs: criatura a até 7 m com linha de visão gera alerta/urgência.
        if (saw && bug.visible) {
            const float d = std::sqrt(range);
            if (d < 7.f && glm::dot(look,direction) > .1f*std::max(1.f,glm::length(direction))) {
                m.alert = std::max(m.alert,.64f);
                m.urgency = std::max(m.urgency,d < 2.5f ? .92f : .68f);
            }
        }
        if (heardFeedback || (heardNoise && noise.strength >= .5f))
            m.alert = std::max(m.alert,heardFeedback ? .55f : .40f);
        // Tiros/ferimentos recentes de outro morador aumentam a desconfiança de quem vê.
        for (int other = Mara; other < Parasite; ++other) {
            if (other == id) continue;
            const bool wounded = game.actors[other].hurt >= 1.f &&
                lastPhysical[other] != Physical::Dead;
            if (wounded && m.alert > 0 && norm2(actor.feet-game.actors[other].feet) < 7.f*7.f &&
                lineOfSight(*room,view,eyes,game.actors[other].feet+vec3(0,.9f,0)))
                m.distrust = std::min(1.f,m.distrust+.25f*dt);
        }
        if (saw || heardFeedback || heardNoise) {
            if (m.heard == 0) {
                m.startled = id == Daren ? .65f : .32f;
                m.hide = id == Nilo && std::abs(actor.feet.y-a.rest.y) > 1.f ? agendas[Daren].activity : a.rest;
            }
            m.cue = saw ? bugPoint : heardFeedback ? squeal.field.origin : noise.field.origin;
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
        // P06FamilyGoal: choque congela a rotina; não anda sozinho.
        if (m.shock > 0) { m.resting = false; m.protectionLevel = 0; return; }
        // VennFamilyDecision.cs: proteção urgente vence rotina/ordem; alerta ou crise.
        if (m.urgency >= .18f) {
            const int level = m.urgency >= .62f ? 2 : 1;
            if (m.protectionLevel != level) {
                m.protectionGoal = safeGoal(game,id,level == 2);
                m.protectionLevel = level;
            }
            m.resting = false;
            if (norm2(actor.feet-m.protectionGoal) > .04f*.04f)
                move(actor,id,m.protectionGoal,dt,level == 2 ? 1.18f : 1.08f);
            else turn(actor,actor.yaw,dt);
            return;
        } else m.protectionLevel = 0;
        if (!lying && !onSofa && giveWay(actor,id,view,dt)) { m.resting = false; return; }
        // P06FamilyGoal: ferido (needsRest) vai ao abrigo seguro e anda mais devagar.
        const bool injuredRest = game.physical[id] == Physical::Injured;
        if (injuredRest) {
            const vec3 goal = safeGoal(game,id,true);
            m.resting = false;
            if (norm2(actor.feet-goal) > .04f*.04f)
                move(actor,id,goal,dt,injuredPace(game,view,id));
            return;
        }
        // P06FamilyGoal: luto persistente procura companhia/abrigo seguro.
        if (m.grief > 0) {
            const vec3 goal = safeGoal(game,id,true);
            m.resting = false;
            if (norm2(actor.feet-goal) > .04f*.04f) move(actor,id,goal,dt,.82f);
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

    void parasite(GameState& game, const View& view, float minute, float dt) {
        auto& bug = game.actors[Parasite];
        const auto& host = game.actors[Daren];
        if (!bug.alive) return;
        bug.speed = 0;
        viewDanger = view.eye;
        if (phase == Phase::Gone) {
            bug.visible = false;
            if (bug.alive && game.creatureFled) return;
            game.creatureFled = true;
            return;
        }
        if (phase != Phase::Gone && game.creatureFled) {
            phase = Phase::Gone;
            bug.visible = false;
            bug.speed = 0;
            return;
        }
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
        // Golpe direto do Case (V = .29 de dano corporal em VennPlayer.Strike) sem chamar shoot.
        const bool shellHurt = bug.hurt >= .8f && bug.hurt <= .95f;
        if (bug.hurt < .5f) shotNotified = false;
        if (shellHurt && !shotNotified) {
            shotNotified = true;
            shootImpl(game,.29f,0,0,false);
        }
        if ((alarm > 0 && !wasAlarmed) || (lit && !fleeing)) {
            fleeing = true;
            creatureMemory = 4.f;
            startFlight(view.eye,8.f);
            if (phase == Phase::Free) refuge = chooseRefuge(bug.feet,view.eye);
        } else if (injured) {
            fleeing = true;
            creatureMemory = 4.f;
            if (!shotNotified) startFlight(view.eye,grave ? 8.f : 1.15f);
            if (phase == Phase::Free) refuge = chooseRefuge(bug.feet,view.eye);
        } else if (!fleeing && audible(noise,ears) > .16f) {
            creatureCue = {view.eye.x,bug.feet.y,view.eye.z};
            creatureMemory = 3.5f;
        }
        if (creatureMemory == 0 && alarm == 0) fleeing = false;
        bool frightened = alarm > 0 || lit || fleeing;
        const bool upstairs = host.feet.y > 2.75f;
        const bool lower = bug.feet.y < .4f;
        const auto& profile = profiles[Parasite];
        // Caça (VennHunt.cs): cooldown, fuga, bote em três estados (Threat/Lunge/Recoil).
        counter = std::max(0.f,counter-dt);
        panic = std::max(0.f,panic-dt);
        fleeRetry = std::max(0.f,fleeRetry-dt);
        if (phase == Phase::Forage || phase == Phase::Free) {
            if (instinct == Instinct::Still && attackTarget < 0) {
                const int target = closeThreat(game,view);
                if (target >= 0) {
                    attackTarget = target;
                    attackOrigin = bug.feet;
                    attackPoint = threatPoint(game,view,target);
                    attackEnd = attackPoint;
                    instinct = Instinct::Threat;
                    instinctTime = .29f;
                }
            }
            if (instinct == Instinct::Threat && attackTarget >= 0) {
                const vec3 point = threatPoint(game,view,attackTarget);
                const vec3 delta = point-(attackOrigin+vec3(0,.09f,0));
                const float reach = jumpReach();
                if (norm2(delta) > reach*reach ||
                    !lineOfSight(*room,view,attackOrigin+vec3(0,.09f,0),point)) {
                    startFlight(point,8.f);
                    attackTarget = -1;
                    attackProgress = 0;
                    instinct = Instinct::Still;
                    fleeing = true;
                    creatureMemory = 4.f;
                    frightened = true;
                } else {
                face(bug,point,dt);
                instinctTime -= dt;
                if (instinctTime <= 0) {
                    attackEnd = point;
                    attackOrigin = bug.feet;
                    attackProgress = 0;
                    instinct = Instinct::Lunge;
                }
                return;
                }
            }
            if (instinct == Instinct::Lunge) {
                const vec3 from = bug.feet;
                attackProgress = std::min(1.f,attackProgress+dt/.32f);
                const float t = attackProgress;
                bug.feet = glm::mix(attackOrigin,attackEnd,t)+vec3(0,.85f*t*(1.f-t),0);
                bug.speed = glm::length(bug.feet-from)/dt;
                const vec3 dir = attackEnd-attackOrigin;
                const float dirLength = glm::length(dir);
                const vec3 normal = dirLength > 1e-4f ? dir/dirLength : vec3(0,0,1);
                int victim = -1; float bestT = 2.f; vec3 contact{};
                auto test = [&](vec3 p, int id) {
                    const vec3 segment = bug.feet-from;
                    const float len2 = norm2(segment);
                    const float s = len2 > 1e-8f ? std::clamp(glm::dot(p-from,segment)/len2,0.f,1.f) : 1.f;
                    const vec3 at = from+segment*s;
                    const float radius = id == 4 ? .37f : .34f;
                    if (norm2(at-p) <= radius*radius && s < bestT) {
                        bestT = s; victim = id; contact = at+(p-at)*.5f;
                    }
                };
                for (int id = Mara; id < Parasite; ++id) {
                    if (deadOrAway(game,id) || game.support[id] != -1) continue;
                    test(threatPoint(game,view,id),id);
                }
                if (!game.baneAway) test(threatPoint(game,view,4),4);
                if (victim >= 0) {
                    const bool piercing = glm::dot(normal,glm::normalize(attackEnd-attackOrigin+vec3(1e-4f))) > .78f;
                    emitAttack(game,victim,contact,piercing);
                    return;
                }
                if (attackProgress >= 1.f) {
                    // Fim da investida sem contato: StartFlight(danger,0,8) e recuo.
                    startFlight(attackEnd,8.f);
                    attackTarget = -1;
                    instinct = Instinct::Still;
                    attackProgress = 0;
                    fleeing = true;
                    creatureMemory = 4.f;
                    frightened = true;
                }
                return;
            }
            if (instinct == Instinct::Recoil) {
                attackProgress = std::min(1.f,attackProgress+dt/.45f);
                if (attackProgress >= 1.f) {
                    startFlight(attackEnd,8.f);
                    if (phase == Phase::Free) refuge = chooseRefuge(bug.feet,attackEnd);
                    instinct = Instinct::Still;
                    attackTarget = -1;
                    attackProgress = 0;
                }
                return;
            }
            // VennHunt.cs 646: fuga por escolha de saída, Difícil+, noite, alertada.
            const bool night = minute >= 21.f*60 || minute < 6.f*60;
            if (fleeing && hardOrMore(game) && night && alerted && !grave && fleeRetry <= 0) {
                // ChooseExit: cano sob a cama (saída usada pela criatura no caso).
                creatureMemory = std::max(creatureMemory,1.f);
                const vec3 exit = pipeBottom;
                if (norm2(xz(bug.feet-exit)) < .04f && std::abs(bug.feet.y-exit.y) < .25f &&
                    mouthOpen(pipeBottom) && mouthOpen(pipeTop)) {
                    bug.visible = true;
                    bug.feet = pipeBottom;
                    fleeThroughPipe = true;
                    enterPipe(bug,false);
                    return;
                }
                move(bug,Parasite,exit,dt,1.45f);
                face(bug,exit,dt);
                return;
            }
        }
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
        case Phase::Hidden: case Phase::Gone:
            break;
        }
    }
};

Behavior::Behavior(const Room& room, const Acoustics& acoustics, GameState& game)
    : state(std::make_unique<State>(acoustics)) {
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
        // VennP03Trap.cs: StartFlight(s.bug,0,8) ao ser expulsa.
        s.transition(State::Phase::Free);
        s.fleeing = true;
        s.alarm = 0;
        s.creatureMemory = 4.f;
        s.alerted = true;
        s.counter = 8.f;
        s.panic = 5.5f;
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
    s.spread(s.noise);
    s.spread(s.squeal);
    const bool noise = game.noise >= .10f, feedback = game.feedback > 0;
    if (noise && !s.noiseHigh) s.emit(s.noise,view.eye,game.noise);
    if (feedback && !s.feedbackHigh) s.emit(s.squeal,s.resonance(game),game.feedback);
    s.noiseHigh = noise;
    s.feedbackHigh = feedback;
    for (int i = 0; i < substeps; ++i) {
        s.elapsed = std::min(deadline,start+interval*(i+1));
        const float minute = std::fmod(startMinute+s.elapsed*clockRate/60,24.f*60);
        for (int id = Mara; id < Parasite; ++id) {
            s.resident(game,view,id,minute,interval);
            s.lastPhysical[id] = game.physical[id];
        }
        if (!justExpelled) s.parasite(game,view,minute,interval);
        s.noise.fresh = s.squeal.fresh = false;
    }
    const auto& bug = game.actors[Parasite];
    // Unity: exposed = p03Impact > 0 (janela após a queda), nunca em voo.
    if (std::abs(bug.feet.y-s.nodeLastY) > .002f) s.nodeStill = 0;
    else if (s.nodeStill < 3) ++s.nodeStill;
    s.nodeAirborne = game.expelled && s.nodeStill < 2;
    s.nodeLastY = bug.feet.y;
    game.nodeExposed = s.phase != State::Phase::Gone && bug.alive && bug.visible &&
        game.expelled && bug.hurt >= .99f && !s.nodeAirborne;
    float distrust = 0, grief = 0;
    for (const auto& m : s.memory) {
        distrust = std::max(distrust,m.distrust);
        grief = std::max(grief,m.grief);
    }
    game.distrust = std::max(game.distrust,distrust);
    game.grief = std::max(game.grief,grief);
}

bool Behavior::shoot(GameState& game, float bodyDamage, int leftWingHits, int rightWingHits, bool nodule) {
    auto& s = *state;
    const bool killed = s.shootImpl(game,bodyDamage,leftWingHits,rightWingHits,nodule);
    s.shotNotified = true;
    auto& bug = game.actors[Parasite];
    if (!killed && bug.alive) bug.hurt = std::max(bug.hurt,.88f);
    game.nodeExposed = !killed && s.phase != State::Phase::Gone && bug.alive && bug.visible &&
        game.expelled && bug.hurt >= .99f && !s.nodeAirborne;
    return killed;
}
} // namespace venn
