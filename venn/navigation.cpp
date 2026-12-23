#include "navigation.hpp"
#include "renderer.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <utility>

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
} // namespace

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
bool segmentBox(vec3 a, vec3 b, vec3 low, vec3 high, float enter, float leave) {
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

float tread(const Room& room, vec3 p) {
    for (const auto& f : room.flights) {
        if (p.x < f.rect.x || p.x > f.rect.y) continue;
        // Um passo além das pontas ainda conta: de lá, o pé já pisa no andar.
        const float t = (p.z-f.rect.z)/(f.rect.w-f.rect.z);
        if (t < -.15f || t > 1.15f) continue;
        const float height = f.floor+3.f*std::clamp(std::floor(t*f.steps)+1.f,0.f,float(f.steps))/f.steps;
        if (std::abs(height-p.y) < .4f) return height;
    }
    return p.y;
}
float support(const Room& room, vec2 p, float maximum, const Terrain& terrain) {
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
    if (y < 0 && maximum >= 0 && inside(p,terrain.low,terrain.high) && !room.zone(point(p,0))) y = 0;
    return y;
}
Terrain surroundings(const Room& room, std::span<const vec3> points) {
    Terrain t{vec2(std::numeric_limits<float>::max()),vec2(std::numeric_limits<float>::lowest())};
    const auto extend = [&](vec2 low, vec2 high) {
        t.low = glm::min(t.low,low-1.f);
        t.high = glm::max(t.high,high+1.f);
    };
    for (const auto& zone : room.zones) extend(zone.low,zone.high);
    for (const auto& slab : room.slabs) extend(slab.low,slab.high);
    for (const auto& body : room.bodies) {
        const vec2 half = glm::abs(body.axis)*body.half.x+glm::abs(across(body.axis))*body.half.y;
        extend(body.center-half,body.center+half);
    }
    for (const auto& p : points) extend(xz(p),xz(p));
    return t;
}
void turn(float& yaw, float target, float dt) {
    const float delta = std::remainder(target-yaw,2*pi);
    yaw += std::clamp(delta,-5.f*dt,5.f*dt);
}
void face(vec3 feet, float& yaw, vec3 target, float dt) {
    const vec2 d = xz(target-feet);
    if (glm::dot(d,d) > .0004f) turn(yaw,std::atan2(d.x,d.y),dt);
}

ivec2 Navigator::index(vec2 p) const { return ivec2(glm::floor((p-origin)/cell)); }
ivec2 Navigator::bucket(vec2 p) const { return glm::clamp(ivec2(glm::floor(p-origin)),ivec2(0),bucketSize-1); }

Navigator::Navigator(Terrain terrain, vec2 low, vec2 high) : terrain(terrain), gridLow(low), gridHigh(high) {}

void Navigator::rebuild(const Room& geometry) {
    room = &geometry;
    bodyCount = room->bodies.size();
    slabCount = room->slabs.size();
    flightCount = room->flights.size();
    zoneCount = room->zones.size();
    movingCount = std::clamp(room->rug(),0,int(std::min(moving.size(),bodyCount)));
    origin = gridLow;
    vec2 high = gridHigh;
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
        if (inside(p,terrain.low,terrain.high) && !room->zone(point(p,0))) add(0);
        for (const auto& f : room->flights) if (onFlight(f,p)) add(ramp(f,p));
        if (room->hasNavigation) {
            for (const auto& s : room->slabs) if (inside(p,s.low,s.high)) add(s.top);
        } else {
            for (const auto& z : room->zones)
                if (inside(p,z.low,z.high)) add(support(*room,p,z.floor+.001f,terrain));
        }
        range.end = int(nodes.size());
    }
    heap.reserve(nodes.size());
    reverse.reserve(nodes.size());
}

bool Navigator::updateGeometry(const View& view) {
    const bool rebuilt = bodyCount != room->bodies.size() || slabCount != room->slabs.size() ||
        flightCount != room->flights.size() || zoneCount != room->zones.size();
    if (rebuilt) rebuild(*room);
    for (int i = 0; i < movingCount; ++i) moving[i] = posed(*room,view,i);
    return rebuilt;
}

bool Navigator::clear(vec3 a, vec3 b, const Traveler& traveler, bool stairs) const {
    const float radius = traveler.radius, height = traveler.height;
    const float y0 = std::min(a.y,b.y), y1 = std::max(a.y,b.y);
    // As lajes definem o apoio e o teto. Não alargar a laje no plano:
    // o patamar toca a lateral do lance, não o centro dos pés.
    for (const auto& s : room->slabs)
        if (s.top > y0+.026f && s.bottom < y1+height &&
            segmentBox(a,b,point(s.low,s.bottom-height),point(s.high,s.top-.026f))) return false;
    auto hits = [&](int i, const Body& box) {
        // Só o viajante que se comprime (climbs) usa a folga física sob as folhas.
        const float clearance = i < room->doors && traveler.doorClearance > 0 ? traveler.doorClearance : height;
        if (box.top <= y0+underfoot || box.bottom >= y1+clearance || !active(*room,i)) return false;
        const vec2 half = box.half+radius;
        if (!segmentBox({local(box,a),a.y},{local(box,b),b.y},
                        {-half,box.bottom-clearance},{half,box.top-underfoot})) return false;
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

bool Navigator::walk(vec3 a, vec3 b, const Traveler& traveler) const {
    if (std::abs(a.y-b.y) > step+.001f || !clear(a,b,traveler,true)) return false;
    const int samples = std::max(1,int(std::ceil(glm::length(xz(b-a))/.075f)));
    for (int i = 0; i <= samples; ++i) {
        const vec3 p = a+(b-a)*(float(i)/samples);
        if (support(*room,xz(p),p.y+.091f,terrain) < p.y-.105f) return false;
    }
    return true;
}

// Em um recorte real da laje, o viajante pode se prender à borda e
// descer/subir pelo vão. Os dois segmentos têm de caber na geometria.
bool Navigator::gap(vec3 a, vec3 b, const Traveler& traveler) const {
    if (std::abs(a.y-b.y) < .6f || std::abs(a.y-b.y) > 3.25f) return false;
    if (a.y < b.y) std::swap(a,b);
    const vec3 lip{b.x,a.y,b.z};
    const float there = support(*room,xz(lip),lip.y+.01f,terrain);
    return there < lip.y-.25f && clear(a,lip,traveler) && clear(lip,b,traveler);
}

int Navigator::nearest(vec3 at, const Traveler& traveler, bool start) const {
    const auto center = index(xz(at));
    const auto* zone = room->zone(at+vec3(0,.04f,0));
    const bool connect = start || walk(at,at,traveler);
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
                (connect ? walk(at,p,traveler) : (!zone || room->zone(p+vec3(0,.04f,0)) == zone) && clear(p,p,traveler,true))) {
                best = i;
                distance = d;
            }
        }
    }
    return best;
}

void Navigator::promote(int position) {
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

int Navigator::pop() {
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

void Navigator::plan(Route& route, vec3 from, vec3 goal, const Traveler& traveler) {
    route.points.clear(); route.next = 0;
    if (walk(from,goal,traveler)) {
        route.points.push_back({goal,false});
        return;
    }
    const int start = nearest(from,traveler,true), end = nearest(goal,traveler,false);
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
            if (walk(nodes[end].p,goal,traveler)) route.points.push_back({goal,false});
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
                if (h <= step ? walk(n.p,m.p,traveler) : traveler.climbs && gap(n.p,m.p,traveler)) queue(j,i,cost);
            }
        }
    }
}

Navigator::Progress Navigator::follow(Route& route, vec3& feet, float& yaw, vec3 goal, float dt, float speed,
                                      const Traveler& traveler, float redirect) {
    route.retry = std::max(0.f,route.retry-dt);
    if (!route.assigned || norm2(goal-route.goal) > redirect*redirect) {
        route.clear(); route.assigned = true; route.goal = goal;
    }
    if (route.points.empty() && route.retry == 0) {
        plan(route,feet,goal,traveler);
        route.retry = .85f;
    }
    float budget = speed*dt, traveled = 0;
    while (route.next < route.points.size()) {
        const auto waypoint = route.points[route.next];
        const vec3 d = waypoint.p-feet;
        const float length = glm::length(d);
        if (length < .001f) { ++route.next; continue; }
        if (budget <= 0) break;
        const float amount = std::min({length,budget,.08f});
        const vec3 p = feet+d*(amount/length);
        if (!(waypoint.climb ? clear(feet,p,traveler) : walk(feet,p,traveler))) {
            route.points.clear(); route.next = 0; route.retry = .25f;
            break;
        }
        face(feet,yaw,p,amount/speed);
        feet = p;
        budget -= amount;
        traveled += amount;
    }
    const bool arrived = (!route.points.empty() && route.next == route.points.size()) || norm2(feet-goal) < .0064f;
    return {arrived,traveled};
}
} // namespace venn
