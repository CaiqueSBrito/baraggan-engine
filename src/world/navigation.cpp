#include "navigation.hpp"
#include "../render/renderer.hpp"
#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <unordered_set>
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
constexpr int wholeTiles = 64;       // Até aqui a grade inteira nasce em rebuild.
constexpr size_t nodeLimit = 400000; // De um terreno grande; acima disso, recomeça.
constexpr float farAway = 24;        // m: daqui em diante a rota anda a passos largos onde o chão é livre.
constexpr int stride = 8;            // Colunas de um passo largo.
constexpr float farHaste = 1.5f;     // Quanto a procura longa confia na linha reta.
constexpr float turnRate = 3.6f;      // rad/s: gira antes de andar e para encarar o trinco.
constexpr float sightAhead = .9f;     // m do caminho olhados à frente em busca de folha fechada.
constexpr float reachDistance = .62f; // m entre a folha e o ponto de espera, do lado de quem chega.
constexpr float turnFrom = 50*pi/180; // Parada, só vira para um ponto mais longe que isso da frente.
constexpr float turnDone = 25*pi/180; // Para de virar ao ficar a menos que isso.
constexpr float aimed = 30*pi/180;    // Virada para o trinco o bastante para empurrar.
constexpr float opened = 75*pi/180;   // Folha além disso já está aberta o bastante.
constexpr float walkFor = 1.f;        // s para chegar ao ponto de espera antes de parar onde está.
constexpr float holdFor = 1.6f;       // s empurrando a folha antes de desistir.
} // namespace

bool active(const RoomGeometry& room, int i) {
    return i != room.floorLayer() && (size_t(i) >= room.removed.size() || !room.removed[i]);
}
Body posed(const RoomGeometry& room, const View& view, int i) {
    Body b = room.bodies[i];
    if (i < room.movingEnd() && size_t(i) < view.motion.size()) {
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

float tread(const RoomGeometry& room, vec3 p) {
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
float support(const RoomGeometry& room, vec2 p, float maximum, const Terrain& terrain) {
    float y = missing;
    for (const auto& flight : room.flights) {
        if (!onFlight(flight,p)) continue;
        const float h = ramp(flight,p);
        if (h <= maximum) y = std::max(y,h);
    }
    if (room.hasNavigation) {
        room.slabsAlong(p,p,0,[&](int i) {
            const auto& slab = room.slabs[i];
            if (slab.top > y && slab.top <= maximum && inside(p,slab.low,slab.high)) y = slab.top;
            return false;
        });
    } else {
        room.zonesAt(p,[&](int i) {
            const auto& zone = room.zones[i];
            if (zone.floor <= y || zone.floor > maximum || !inside(p,zone.low,zone.high)) return false;
            if (std::ranges::none_of(room.flights,[&](const auto& f) {
                return zone.floor == f.floor+3.f && onFlight(f,p);
            })) y = zone.floor;
            return false;
        });
    }
    if (room.heightGrid) {
        if (const auto s = room.heightGrid->sample(room.terrainXZ(p)); s && s->height > y && s->height <= maximum && room.heightGrid->waterDepth(room.terrainXZ(p),s->height) <= .45) y = s->height;
    } else if (y < 0 && maximum >= 0 && inside(p,terrain.low,terrain.high) && !room.zone(point(p,0))) y = 0;
    return y;
}
Terrain surroundings(const RoomGeometry& room, std::span<const vec3> points) {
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
void turn(float& yaw, float target, float dt, float rate) {
    const float delta = std::remainder(target-yaw,2*pi);
    yaw += std::clamp(delta,-rate*dt,rate*dt);
}
void face(vec3 feet, float& yaw, vec3 target, float dt, float rate) {
    const vec2 d = xz(target-feet);
    if (glm::dot(d,d) > .0004f) turn(yaw,std::atan2(d.x,d.y),dt,rate);
}

ivec2 Navigator::index(vec2 p) const { return ivec2(glm::floor((p-origin)/cell)); }
ivec2 Navigator::bucket(vec2 p) const { return glm::clamp(ivec2(glm::floor((p-origin)/bucketSide)),ivec2(0),bucketSize-1); }

Navigator::Navigator(Terrain terrain, vec2 low, vec2 high) : terrain(terrain), gridLow(low), gridHigh(high) {}

void Navigator::rebuild(const RoomGeometry& geometry) {
    room = &geometry;
    room->reindex();
    bodyCount = room->bodies.size();
    slabCount = room->slabs.size();
    flightCount = room->flights.size();
    zoneCount = room->zones.size();
    shifted = room->shifted;
    movingCount = std::clamp(room->movingEnd(),0,int(std::min(moving.size(),bodyCount)));
    origin = gridLow;
    vec2 high = gridHigh;
    auto extend = [&](vec2 lo, vec2 hi) {
        origin = glm::min(origin,lo-vec2(cell));
        high = glm::max(high,hi+vec2(cell));
    };
    for (const auto& z : room->zones) extend(z.low,z.high);
    for (const auto& s : room->slabs) extend(s.low,s.high);
    for (const auto& f : room->flights) extend({f.rect.x,f.rect.z},{f.rect.y,f.rect.w});
    // Grade presa ao mundo: aumentar o bairro não muda por onde se passa numa escada.
    // Na base zero vale a conta direta; com base deslocada, alinha no mundo em double e volta à base local.
    const glm::dvec2 base{room->frame.global().x,room->frame.global().z};
    if (base == glm::dvec2(0)) origin = glm::floor(origin/cell)*cell;
    else origin = glm::vec2(glm::floor((glm::dvec2(origin)+base)/double(cell))*double(cell)-base);
    dimensions = ivec2(glm::ceil((high-origin)/cell));
    // O índice de colisão é só uma fase ampla. Limitar seu custo não muda a malha de passos.
    const vec2 span = high-origin;
    bucketSide = std::max(1.f,std::max(span.x,span.y)/256.f);
    bucketSize = ivec2(glm::ceil(span/bucketSide))+1;
    buckets.resize(size_t(bucketSize.x)*bucketSize.y);
    for (auto& entries : buckets) entries.clear();
    for (int i = movingCount; i < int(bodyCount); ++i) {
        const auto& b = room->bodies[i];
        const vec2 half = glm::abs(b.axis)*b.half.x+glm::abs(across(b.axis))*b.half.y;
        const auto lo = bucket(b.center-half), hi = bucket(b.center+half);
        for (int y = lo.y; y <= hi.y; ++y)
            for (int x = lo.x; x <= hi.x; ++x) buckets[x+y*bucketSize.x].push_back(i);
    }
    tileCount = (dimensions+tileSide-1)/tileSide;
    const size_t total = size_t(tileCount.x)*tileCount.y;
    whole = total <= wholeTiles;
    tiles.resize(whole ? total : 0);
    forget();
    if (whole) for (int y = 0; y < dimensions.y; y += tileSide)
        for (int x = 0; x < dimensions.x; x += tileSide) column({x,y});
    heap.reserve(nodes.size());
    reverse.reserve(nodes.size());
    ++revision;
}

void Navigator::forget() {
    nodes.clear();
    columns.clear();
    sparseTiles.clear();
    std::ranges::fill(tiles,-1);
}

void Navigator::build(ivec2 at, int& tile) const {
    tile = int(columns.size())/(tileSide*tileSide);
    columns.resize(columns.size()+tileSide*tileSide);
    const size_t first = columns.size()-tileSide*tileSide;
    std::vector<int> slabs;
    for (int k = 0; k < tileSide*tileSide; ++k) {
        const ivec2 pos = at*tileSide+ivec2(k%tileSide,k/tileSide);
        if (!contains(pos)) continue;
        const vec2 p = origin+cell*(vec2(pos)+.5f);
        auto& range = columns[first+size_t(k)];
        range.begin = int(nodes.size());
        auto add = [&](float y) {
            if (y == missing) return;
            for (int j = range.begin; j < int(nodes.size()); ++j)
                if (std::abs(nodes[j].p.y-y) < .025f) return;
            nodes.push_back({point(p,y),pos});
        };
        if (room->heightGrid) {
            if (inside(p,terrain.low,terrain.high))
                if (const auto s = room->heightGrid->sample(room->terrainXZ(p)); s && s->slope <= 45.f && room->heightGrid->waterDepth(room->terrainXZ(p),s->height) <= .45) add(s->height);
        } else if (inside(p,terrain.low,terrain.high) && !room->zone(point(p,0))) add(0);
        for (const auto& f : room->flights) if (onFlight(f,p)) add(ramp(f,p));
        if (room->hasNavigation) {
            slabs.clear();
            room->slabsAlong(p,p,0,[&](int s) { slabs.push_back(s); return false; });
            for (const int s : slabs) if (inside(p,room->slabs[s].low,room->slabs[s].high)) add(room->slabs[s].top);
        } else {
            for (const auto& z : room->zones)
                if (inside(p,z.low,z.high)) add(support(*room,p,z.floor+.001f,terrain));
        }
        range.end = int(nodes.size());
    }
}

bool Navigator::updateGeometry(const View& view, std::optional<Body> obstacle) {
    obstacle_ = obstacle;
    const bool rebuilt = bodyCount != room->bodies.size() || slabCount != room->slabs.size() ||
        flightCount != room->flights.size() || zoneCount != room->zones.size() || shifted != room->shifted;
    if (rebuilt) rebuild(*room);
    for (int i = 0; i < movingCount; ++i) moving[i] = posed(*room,view,i);
    return rebuilt;
}

namespace {
// Corpo que o trecho a-b atravessa, com `clearance` de folga sob ele.
bool crosses(const Body& box, vec3 a, vec3 b, const Traveler& traveler, float clearance) {
    const float y0 = std::min(a.y,b.y), y1 = std::max(a.y,b.y);
    if (box.top <= y0+traveler.tread || box.bottom >= y1+clearance) return false;
    const vec2 half = box.half+traveler.radius;
    return segmentBox({local(box,a),a.y},{local(box,b),b.y},
                      {-half,box.bottom-clearance},{half,box.top-traveler.tread});
}
} // namespace

bool Navigator::clear(vec3 a, vec3 b, const Traveler& traveler, bool stairs) const {
    const float radius = traveler.radius, height = traveler.height;
    const float y0 = std::min(a.y,b.y), y1 = std::max(a.y,b.y);
    if (obstacle_ && crosses(*obstacle_,a,b,traveler,height)) return false;
    // As lajes definem o apoio e o teto. Não alargar a laje no plano:
    // o patamar toca a lateral do lance, não o centro dos pés.
    if (room->slabsAlong(xz(a),xz(b),0,[&](int i) {
        const auto& s = room->slabs[i];
        return s.top > y0+.026f && s.bottom < y1+height &&
            segmentBox(a,b,point(s.low,s.bottom-height),point(s.high,s.top-.026f));
    })) return false;
    auto hits = [&](int i, const Body& box) {
        if (!active(*room,i) || !crosses(box,a,b,traveler,clearance(i,traveler))) return false;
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
    for (int i = 0; i < movingCount; ++i) if (!openable(i,traveler) && hits(i,moving[i])) return false;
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
        const float y = support(*room,xz(p),p.y+.091f,terrain);
        if (y < p.y-.105f) return false;
        if (room->heightGrid)
            if (const auto s = room->heightGrid->sample(room->terrainXZ(xz(p))); s && std::abs(y-s->height) < .001f) {
                if (b.y > a.y && s->slope > 45.f) return false;
                if (!room->heightGrid->waters.empty() && room->heightGrid->waterDepth(room->terrainXZ(xz(p)),s->height) > .45) return false;
            }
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
        const auto [begin,end] = column(pos);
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
    route.points.clear(); route.next = 0; route.partial = false;
    if (walk(from,goal,traveler)) {
        route.points.push_back({goal,false});
        return;
    }
    if (!whole && nodes.size() > nodeLimit) forget();
    const int start = nearest(from,traveler,true), end = nearest(goal,traveler,false);
    if (start < 0 || end < 0) return;
    heap.clear();
    if (++search == 0) {
        for (auto& n : nodes) n.search = 0;
        ++search;
    }
    const vec3 aim = nodes[end].p;
    const bool far = !whole && norm2(nodes[start].p-aim) > farAway*farAway;
    const float haste = far ? farHaste : 1;
    int effort = farEffort << std::min(route.trials,farTrials), closest = start;
    float least = glm::length(nodes[start].p-aim)-.5f;
    const auto finish = [&](int last) {
        reverse.clear();
        for (int j = last; j >= 0; j = nodes[j].parent) reverse.push_back(j);
        vec3 previous = nodes[start].p;
        for (auto k = reverse.rbegin(); k != reverse.rend(); ++k) {
            const vec3 q = nodes[*k].p;
            const bool climb = std::abs(previous.y-q.y) > step;
            if (climb) route.points.push_back({previous.y > q.y ? vec3(q.x,previous.y,q.z) : vec3(previous.x,q.y,previous.z),true});
            route.points.push_back({q,climb});
            previous = q;
        }
    };
    auto queue = [&](int i, int parent, float cost) {
        auto& n = nodes[i];
        if (n.search != search || n.heapIndex < 0) {
            n.heapIndex = int(heap.size());
            heap.push_back(i);
        }
        n.search = search;
        n.parent = parent;
        n.cost = cost;
        n.rank = cost+haste*glm::length(n.p-aim);
        promote(n.heapIndex);
    };
    queue(start,-1,0);
    while (!heap.empty()) {
        const int i = pop();
        if (i == end) {
            finish(i);
            if (walk(aim,goal,traveler)) route.points.push_back({goal,false});
            return;
        }
        const Node n = nodes[i]; // Um ladrilho novo pode mover o vetor.
        const float left = glm::length(n.p-aim);
        if (left < least) least = left, closest = i;
        if (!whole && --effort < 0) {
            route.partial = closest != start;
            ++route.trials;
            if (route.partial) finish(closest);
            return;
        }
        const ivec2 center = n.column;
        // Verdadeiro se há passagem no mesmo nível.
        const auto reach = [&](ivec2 pos, bool level) {
            bool free = false;
            if (!contains(pos)) return free;
            const auto [first,last] = column(pos);
            for (int j = first; j < last; ++j) {
                const auto& m = nodes[j];
                const float h = std::abs(n.p.y-m.p.y);
                const float cost = n.cost+(h <= step ? glm::length(n.p-m.p) : glm::length(xz(n.p-m.p))+h);
                if (m.search == search && cost >= m.cost) { free |= h <= step; continue; }
                if (h <= step ? walk(n.p,m.p,traveler) : !level && traveler.climbs && gap(n.p,m.p,traveler)) {
                    queue(j,i,cost);
                    free = true;
                }
            }
            return free;
        };
        // Longe de tudo, os passos largos bastam; ao lado de um obstáculo ou do destino, também os miúdos.
        bool open = far;
        if (far) for (int z = -1; z <= 1; ++z) for (int x = -1; x <= 1; ++x)
            if (x || z) open &= reach(center+stride*ivec2(x,z),true);
        if (open && left > 2*stride*cell) continue;
        for (int z = -1; z <= 1; ++z) for (int x = -1; x <= 1; ++x)
            if (x || z) reach(center+ivec2(x,z),false);
    }
}

bool Navigator::seek(Route& route, vec3 from, vec3 goal, const Traveler& traveler) {
    int before;
    do {
        before = route.trials;
        plan(route,from,goal,traveler);
        // Sem outra tentativa contada, a procura viu tudo o que alcança: mais fôlego não muda a resposta.
    } while (route.points.empty() && route.trials > before && route.trials <= farTrials);
    return !route.points.empty() && (route.partial || norm2(xz(route.points.back().p)-xz(goal)) <= .3f*.3f);
}

void Navigator::bar(std::span<const uint8_t> bolted) { locks.assign(bolted.begin(),bolted.end()); }
void Navigator::seal(std::span<const uint8_t> sealed) { seals.assign(sealed.begin(),sealed.end()); }
float Navigator::clearance(int i, const Traveler& traveler) const {
    const bool under = i >= 0 && i < room->doors && traveler.doorClearance > 0 && !(size_t(i) < seals.size() && seals[i]);
    return under ? std::min(traveler.doorClearance,traveler.height) : traveler.height;
}
bool Navigator::locked(int i) const { return size_t(i) < locks.size() && locks[i] != 0; }
// Mesmo eixo do cômodo: a folha está fechada.
bool Navigator::shut(int i) const { return glm::dot(moving[i].axis,room->bodies[i].axis) > 1-1e-5f; }
float Navigator::leafAngle(int i) const {
    return std::acos(std::clamp(glm::dot(moving[i].axis,room->bodies[i].axis),-1.f,1.f));
}
bool Navigator::openable(int i, const Traveler& traveler) const {
    return traveler.opens && i < room->doors && shut(i) && !locked(i);
}
int Navigator::doorAhead(const Route& route, vec3 feet, const Traveler& traveler) const {
    float reach = 0;
    vec3 from = feet;
    for (size_t k = route.next; k < route.points.size() && reach < sightAhead; ++k) {
        const vec3 to = route.points[k].p;
        for (int i = 0; i < room->doors; ++i)
            if (active(*room,i) && shut(i) && !locked(i) && crosses(moving[i],from,to,traveler,traveler.height)) return i;
        reach += glm::length(to-from);
        from = to;
    }
    return -1;
}
void Navigator::beginDoor(Route& route, vec3 feet, int door, const Traveler& traveler) const {
    const Body& leaf = moving[door];
    const vec2 knob = leaf.center+leaf.axis*leaf.half.x, hinge = leaf.center-leaf.axis*leaf.half.x;
    const vec2 normal = across(leaf.axis);
    const float side = glm::dot(xz(feet)-knob,normal) < 0 ? -1.f : 1.f;
    vec2 spot = knob+normal*(side*reachDistance);
    // O ponto de espera não pode cair no arco que a folha varre em torno da dobradiça.
    const float arc = 2*leaf.half.x+traveler.radius;
    if (glm::length(spot-hinge) < arc) spot = hinge+glm::normalize(spot-hinge)*arc;
    // Só anda até o ponto de espera se o caminho até ele está livre; senão, para onde está.
    if (!walk(feet,point(spot,feet.y),traveler)) spot = xz(feet);
    route.points.assign(1,Waypoint{point(spot,feet.y),false});
    route.next = 0; route.partial = false;
    route.door = door; route.holding = route.turning = false; route.clock = 0;
}
// Parada, vira para o próximo ponto antes de andar: começa a partir de `turnFrom` e vai até `turnDone`.
bool Navigator::turnFirst(Route& route, vec3 feet, float& yaw, float dt) const {
    if (route.next >= route.points.size()) return false;
    const vec2 d = xz(route.points[route.next].p-feet);
    if (glm::dot(d,d) <= .0004f) return false;
    const float heading = std::atan2(d.x,d.y);
    const float off = std::abs(std::remainder(heading-yaw,2*pi));
    if (route.turning ? off < turnDone : (route.moved || off < turnFrom)) {
        route.turning = false;
        return false;
    }
    route.turning = true;
    turn(yaw,heading,dt,turnRate);
    return true;
}
int Navigator::doorStep(Route& route, vec3 feet, float& yaw, float dt) const {
    const int i = route.door;
    route.clock += dt;
    const vec2 knob = moving[i].center+moving[i].axis*moving[i].half.x;
    const float angle = leafAngle(i);
    if (route.holding) {
        if (angle > opened || route.clock > holdFor) {
            route.retry = angle > opened ? 0 : .25f; // Abriu: replaneja já; não abriu: espera antes de tentar de novo.
            route.door = -1; route.holding = false; route.clock = 0;
            route.points.clear(); route.next = 0;
            return -1;
        }
        face(feet,yaw,point(knob,feet.y),dt,turnRate);
        return i;
    }
    if (route.next < route.points.size()) {
        // Se não chega ao ponto de espera a tempo, para onde está.
        if (route.clock > walkFor) { route.points.assign(1,Waypoint{feet,false}); route.next = 0; }
        return -1;
    }
    face(feet,yaw,point(knob,feet.y),dt,turnRate);
    const vec2 d = knob-xz(feet);
    if (std::abs(std::remainder(std::atan2(d.x,d.y)-yaw,2*pi)) < aimed) {
        route.holding = true; route.clock = 0;
        return i;
    }
    return -1;
}

Navigator::Progress Navigator::follow(Route& route, vec3& feet, float& yaw, vec3 goal, float dt, float speed,
                                      const Traveler& traveler, float redirect, float rootBudget) {
    route.retry = std::max(0.f,route.retry-dt);
    if (!route.assigned || norm2(goal-route.goal) > redirect*redirect) {
        route.clear(); route.assigned = true; route.goal = goal;
    }
    if (route.partial && route.next == route.points.size()) route.points.clear();
    if (route.door < 0 && route.points.empty() && route.retry == 0) {
        plan(route,feet,goal,traveler);
        route.retry = whole || !route.points.empty() ? .85f : 3.f; // Uma procura longa sem saída custa caro.
    }
    // Quem abre portas para diante da folha fechada que o caminho cruza; criaturas seguem direto.
    if (traveler.opens && route.door < 0) {
        if (const int ahead = doorAhead(route,feet,traveler); ahead >= 0) beginDoor(route,feet,ahead,traveler);
    }
    // Parada neste passo: virando antes de andar, até para o ponto de espera da porta.
    const bool stays = traveler.opens && turnFirst(route,feet,yaw,dt);
    const int door = route.door >= 0 ? doorStep(route,feet,yaw,dt) : -1;
    // Já andando, quem precisa mudar muito de rumo desacelera e vira antes de seguir.
    float pace = 1;
    if (traveler.opens && !stays && !route.holding && route.next < route.points.size()) {
        const vec2 d = xz(route.points[route.next].p-feet);
        if (glm::dot(d,d) > .0004f) {
            const float heading = std::atan2(d.x,d.y);
            pace = facingPace(std::abs(std::remainder(heading-yaw,2*pi)));
            if (pace < 1) turn(yaw,heading,dt,turnRate);
        }
    }
    const bool driven = rootBudget >= 0.f;
    float budget = driven ? rootBudget*pace : speed*dt*pace, traveled = 0, rootUsed = 0;
    while (!stays && !route.holding && route.next < route.points.size()) {
        const auto waypoint = route.points[route.next];
        const vec3 d = waypoint.p-feet;
        const float length = glm::length(d);
        if (length < .001f) { ++route.next; continue; }
        if (budget <= 0) break;
        float unit = driven && !waypoint.climb ? glm::length(xz(d))/length : 1.f;
        if (unit < .001f) unit = 1.f;
        const float amount = std::min({length,driven ? budget/unit : budget,.08f});
        const float cost = amount*unit;
        const vec3 p = feet+d*(amount/length);
        if (!(waypoint.climb ? clear(feet,p,traveler) : walk(feet,p,traveler))) {
            route.points.clear(); route.next = 0; route.retry = .25f;
            break;
        }
        face(feet,yaw,p,driven ? cost*dt/rootBudget : amount/speed);
        feet = p;
        budget -= cost;
        traveled += amount;
        if (driven) rootUsed += cost;
    }
    route.moved = traveled > 0;
    const bool arrived = (route.door < 0 && !route.partial && !route.points.empty() && route.next == route.points.size()) || norm2(feet-goal) < .0064f;
    return {arrived,traveled,door,rootUsed};
}

float Navigator::displaceRoot(vec3& feet, vec2 world, Traveler traveler) const {
    traveler.opens = false;
    const float distance = glm::length(world);
    if (distance == 0) return 0;
    const vec2 direction = world/distance;
    float traveled = 0;
    while (traveled < distance) {
        const float amount = std::min(.08f,distance-traveled);
        const vec2 next = xz(feet)+direction*amount;
        const float height = support(*room,next,feet.y+step+.001f,terrain);
        if (height < feet.y-step-.001f) break;
        const vec3 to = point(next,height);
        if (!walk(feet,to,traveler)) {
            const float rise = to.y-feet.y;
            const auto onSlab = [&](vec3 end) {
                return room->slabsAlong(xz(end),xz(end),0,[&](int i) {
                    const auto& slab = room->slabs[i];
                    return inside(xz(end),slab.low,slab.high) && std::abs(slab.top-end.y) < .001f;
                });
            };
            if (rise == 0 || std::abs(rise) >= step+.001f || !(onSlab(feet) || onSlab(to))) break;
            const vec3 corner = rise > 0 ? point(xz(feet),to.y) : point(xz(to),feet.y);
            if (!clear(feet,corner,traveler) || !clear(corner,to,traveler) || !walk(to,to,traveler)) break;
        }
        feet = to;
        traveled += amount;
    }
    return traveled;
}

// Escalada e voo. Nada abaixo roda nem ocupa memória enquanto só há quem ande no chão.
namespace {
constexpr float patch = .2f;    // Passo dos pontos sobre uma superfície.
constexpr float lattice = .25f; // Passo da malha de voo, fixa no mundo.
constexpr float bin = .5f;      // Lado do índice dos pontos.
constexpr float cube = .5f;     // Lado do cubo do guia de busca.
constexpr float haste = 1.3f;   // Quanto a busca confia no guia: a rota sai pouco mais lenta e a conta, bem menor.
constexpr float skin = .004f;   // Encostar não é bater.
constexpr vec3 upward{0,1,0};

Medium mediumOf(vec3 up) { return up.y > .7f ? Medium::Floor : up.y < -.7f ? Medium::Ceiling : Medium::Wall; }
float side(float cosine) { return std::sqrt(std::max(0.f,1-cosine*cosine)); }

// Encontro de duas superfícies vizinhas: a aresta comum e o caminho até o outro lado.
struct Corner { vec3 edge; float length; bool convex; };
std::optional<Corner> corner(const Hold& a, const Hold& b, float radius) {
    const float c = glm::dot(a.up,b.up);
    if (std::abs(c) > .95f) return std::nullopt;
    const vec3 way = b.p-a.p;
    const float under = glm::dot(way,b.up), over = -glm::dot(way,a.up), s = side(c);
    const bool convex = under > -.002f && over > -.002f;
    if (!convex && (under > 0 || over > 0)) return std::nullopt;
    const float limit = convex ? patch : radius+1.1f*patch;
    if (std::abs(under) > limit*s || std::abs(over) > limit*s) return std::nullopt;
    const vec3 along = glm::cross(a.up,b.up)/s;
    const float shift = glm::dot(way,along);
    if (std::abs(shift) > .65f*patch) return std::nullopt;
    const vec3 edge = a.p+(b.up-c*a.up)*(under/(s*s))+along*(shift*.5f);
    return Corner{edge,convex ? glm::distance(a.p,edge)+glm::distance(edge,b.p) : glm::length(way),convex};
}
} // namespace

struct Navigator::Surfaces {
    using Link = Hold::Link;
    struct Solid { Body box; int body; }; // -1: laje ou vidro.
    struct Face { vec3 up; Medium medium; };
    struct Node { vec3 p; int face; };
    // `closed` é a ordem de fechamento, a partir de 1, ou -1 se o corpo não cabe ali; `tried`, a última já tentada como origem.
    struct Record { uint32_t key; int parent; float cost, left; int closed, tried; Link link; bool open, checked; };
    struct Entry { float rank, cost; int record; };
    // Chaves sem marca são nós de chão.
    static constexpr uint32_t startKey = 0x7fffffff, goalKey = 0x7ffffffe, airKey = 0x80000000, surfaceKey = 0x40000000;

    const Navigator* map{};
    unsigned revision{}, used{};
    // Trecho coberto, no plano: o terreno inteiro ou um quadrado em volta de quem o pediu.
    static constexpr float windowHalf = 32, windowEdge = 8;
    Terrain window{};
    bool covers(vec2 p, float margin = 0) const { return inside(p,window.low+margin,window.high-margin); }
    std::vector<uint8_t> removed;
    std::vector<Body> panes;
    std::vector<Solid> solids; // Os móveis primeiro.
    int movers{};
    std::vector<int> cellStart, cellItems;
    std::vector<Face> faces;   // Seis por sólido, na ordem deles.
    std::vector<Node> nodes, scratch;
    std::array<int,RoomGeometry::maxMotion+1> moverNodes{};
    std::vector<int> binStart;
    vec3 low{};
    glm::ivec3 bins{};
    float ceiling{};           // Até onde faz sentido voar.
    // Cubos de ar ligados aos vizinhos que se alcançam em linha reta: um bit por eixo.
    glm::ivec3 roomLow{}, roomSize{};
    std::vector<uint8_t> open;
    std::vector<uint8_t> mediums; // Superfícies ao lado de cada cubo: um bit por Medium.

    // Só valem durante uma busca.
    const Climber* climber{};
    Hold goal;
    int goalNode{};
    std::vector<Record> records;
    std::vector<int> table;
    std::vector<Entry> heap;
    std::vector<int> chain;
    std::vector<Hold> raw;
    std::vector<uint16_t> distance; // Tempo do destino a cada cubo; `stepCost` atravessa um no meio mais rápido.
    std::vector<int> toward;        // Cubo seguinte, mais perto do destino.
    static constexpr unsigned stepCost = 8, slowest = 64, waves = 128;
    std::array<std::vector<int>,waves> wave;

    void refresh(const Navigator& owner, vec2 feet) {
        map = &owner;
        const RoomGeometry& room = *map->room;
        const auto same = [](const Body& a, const Body& b) { return a.center == b.center && a.top == b.top; };
        if (map->whole) window = {vec2(-1e5f),vec2(1e5f)};
        const bool away = !covers(feet,windowEdge);
        if (away) window = {feet-windowHalf,feet+windowHalf};
        if (away || revision != map->revision || removed != room.removed || !std::ranges::equal(panes,room.panes,same)) return build();
        bool moved = false;
        for (int i = 0; i < movers; ++i) {
            const Body& now = map->moving[solids[i].body];
            Body& box = solids[i].box;
            moved |= box.center != now.center || box.axis != now.axis || box.top != now.top;
            box = now;
        }
        if (!moved) return;
        nodes.resize(moverNodes[0]);
        for (int i = 0; i < movers; ++i) emit(i);
    }

    void build() {
        const RoomGeometry& room = *map->room;
        revision = map->revision;
        removed = room.removed;
        panes = room.panes;
        solids.clear();
        const auto include = [&](const Body& b, int body) {
            const vec2 half = glm::abs(b.axis)*b.half.x+glm::abs(across(b.axis))*b.half.y;
            const vec2 lo = b.center-half, hi = b.center+half;
            if (lo.x <= window.high.x && lo.y <= window.high.y && hi.x >= window.low.x && hi.y >= window.low.y) solids.push_back({b,body});
        };
        for (int i = 0; i < int(map->bodyCount); ++i) {
            if (i == map->movingCount) movers = int(solids.size());
            if (active(room,i)) include(i < map->movingCount ? map->moving[i] : room.bodies[i],i);
        }
        if (map->movingCount == int(map->bodyCount)) movers = int(solids.size());
        for (const auto& s : room.slabs) include({(s.low+s.high)*.5f,(s.high-s.low)*.5f,{1,0},s.bottom,s.top},-1);
        for (const auto& p : panes) if (p.top > p.bottom) include(p,-1);

        const auto cells = [&](auto&& visit) {
            for (int i = movers; i < int(solids.size()); ++i) {
                const Body& b = solids[i].box;
                const vec2 half = glm::abs(b.axis)*b.half.x+glm::abs(across(b.axis))*b.half.y;
                const ivec2 lo = map->bucket(b.center-half), hi = map->bucket(b.center+half);
                for (int y = lo.y; y <= hi.y; ++y) for (int x = lo.x; x <= hi.x; ++x) visit(x+y*map->bucketSize.x,i);
            }
        };
        cellStart.assign(size_t(map->bucketSize.x)*map->bucketSize.y+1,0);
        cells([&](int at, int) { ++cellStart[at+1]; });
        for (size_t i = 1; i < cellStart.size(); ++i) cellStart[i] += cellStart[i-1];
        cellItems.resize(cellStart.back());
        std::vector<int> fill(cellStart.begin(),cellStart.end()-1);
        cells([&](int at, int i) { cellItems[fill[at]++] = i; });

        faces.assign(solids.size()*6,{});
        nodes.clear();
        ceiling = 0;
        for (int i = movers; i < int(solids.size()); ++i) {
            const size_t first = nodes.size();
            emit(i);
            // O que outro sólido cobre não é superfície.
            nodes.erase(std::remove_if(nodes.begin()+std::ptrdiff_t(first),nodes.end(),[&](const Node& n) {
                const vec3 q = n.p+faces[n.face].up*.06f;
                return (q.y < 0 && !room.zone(point(xz(q),0))) || fixed(xz(q),xz(q),[&](const Solid& s) {
                    return within(s,q,-.001f);
                });
            }),nodes.end());
            ceiling = std::max(ceiling,solids[i].box.top);
        }
        low = vec3(std::numeric_limits<float>::max());
        vec3 high(std::numeric_limits<float>::lowest());
        for (const Node& n : nodes) low = glm::min(low,n.p), high = glm::max(high,n.p);
        bins = nodes.empty() ? glm::ivec3(0) : glm::ivec3((high-low)/bin)+1;
        binStart.assign(size_t(bins.x)*bins.y*bins.z+1,0);
        const auto at = [&](const Node& n) { const glm::ivec3 b((n.p-low)/bin); return b.x+bins.x*(b.y+bins.y*b.z); };
        for (const Node& n : nodes) ++binStart[at(n)+1];
        for (size_t i = 1; i < binStart.size(); ++i) binStart[i] += binStart[i-1];
        fill.assign(binStart.begin(),binStart.end()-1);
        scratch.resize(nodes.size());
        for (const Node& n : nodes) scratch[fill[at(n)]++] = n;
        nodes.swap(scratch);
        moverNodes[0] = int(nodes.size());
        for (int i = 0; i < movers; ++i) emit(i);

        roomLow = glm::ivec3(glm::floor(low/cube))-1;
        roomSize = nodes.empty() ? glm::ivec3(0) : glm::ivec3(glm::floor((vec3(high.x,ceiling+.5f,high.z)-low)/cube))+3;
        open.assign(size_t(roomSize.x)*roomSize.y*roomSize.z,0);
        for (int i = 0; i < int(open.size()); ++i) {
            const glm::ivec3 here = cubeAt(i);
            if (inStairs(middle(here))) continue;
            for (int axis = 0; axis < 3; ++axis) {
                glm::ivec3 next = here;
                if (++next[axis] < roomSize[axis] && !inStairs(middle(next))) open[i] |= uint8_t(1<<axis);
            }
        }
        for (int k = movers; k < int(solids.size()); ++k) {
            const Body& b = solids[k].box;
            const vec2 half = glm::abs(b.axis)*b.half.x+glm::abs(across(b.axis))*b.half.y;
            const auto cubeNear = [&](vec3 p) { return glm::ivec3(glm::floor(p/cube))-roomLow; };
            const glm::ivec3 first = glm::max(cubeNear(point(b.center-half,b.bottom))-1,glm::ivec3(0));
            const glm::ivec3 last = glm::min(cubeNear(point(b.center+half,b.top))+1,roomSize-1);
            for (int z = first.z; z <= last.z; ++z) for (int y = first.y; y <= last.y; ++y) for (int x = first.x; x <= last.x; ++x) {
                auto& ways = open[cubeIndex({x,y,z})];
                for (int axis = 0; axis < 3; ++axis) {
                    glm::ivec3 next(x,y,z);
                    ++next[axis];
                    if (ways>>axis&1 && hides(solids[k],middle({x,y,z}),middle(next))) ways &= uint8_t(~(1<<axis));
                }
            }
        }
        mediums.assign(open.size(),0);
        const auto mark = [&](vec3 p, vec3 up, Medium medium) {
            const glm::ivec3 c = glm::ivec3(glm::floor((p+up*(cube*.5f))/cube))-roomLow;
            if (inRoom(c)) mediums[cubeIndex(c)] |= uint8_t(1<<int(medium));
        };
        const ivec2 from = glm::max(map->index(window.low),ivec2(0)), to = glm::min(map->index(window.high),map->dimensions-1);
        for (int y = from.y; y <= to.y; ++y) for (int x = from.x; x <= to.x; ++x) {
            const auto [first,last] = map->column({x,y});
            for (int i = first; i < last; ++i) mark(map->nodes[i].p,upward,Medium::Floor);
        }
        for (const Node& n : nodes) mark(n.p,faces[n.face].up,faces[n.face].medium);
    }

    // O guia da busca: um mapa grosseiro do ar junto às superfícies que o viajante usa, ou de todo o ar se ele
    // voa. Mostra por qual porta ou vão se sai de um cômodo. Portas e móveis soltos não contam; quem os encontra no caminho procura outro.
    int cubeIndex(glm::ivec3 c) const { return c.x+roomSize.x*(c.y+roomSize.y*c.z); }
    glm::ivec3 cubeAt(int i) const { return {i%roomSize.x,i/roomSize.x%roomSize.y,i/(roomSize.x*roomSize.y)}; }
    bool inRoom(glm::ivec3 c) const {
        return glm::all(glm::greaterThanEqual(c,glm::ivec3(0))) && glm::all(glm::lessThan(c,roomSize));
    }
    vec3 middle(glm::ivec3 c) const { return (vec3(c+roomLow)+.5f)*cube; }
    // A folga fecha frestas entre peças encostadas, por onde nenhum corpo passa.
    static constexpr float seam = .01f;
    static bool hides(const Solid& s, vec3 a, vec3 b) {
        const vec2 half = s.box.half+seam;
        return segmentBox({local(s.box,a),a.y},{local(s.box,b),b.y},{-half,s.box.bottom-seam},{half,s.box.top+seam});
    }
    bool sees(vec3 a, vec3 b) const {
        return !fixed(glm::min(xz(a),xz(b))-seam,glm::max(xz(a),xz(b))+seam,[&](const Solid& s) { return hides(s,a,b); });
    }
    // Cubo de onde se vê o ponto; -1 se nenhum dos oito em volta.
    int cubeOf(vec3 p) const {
        const vec3 at = p/cube-vec3(roomLow);
        const glm::ivec3 inside(glm::floor(at)), other = inside+glm::ivec3(glm::sign(at-vec3(inside)-.5f));
        for (int k = 0; k < 8; ++k) {
            const glm::ivec3 c(k&1 ? other.x : inside.x,k&4 ? other.y : inside.y,k&2 ? other.z : inside.z);
            if (inRoom(c) && sees(p,middle(c))) return cubeIndex(c);
        }
        return -1;
    }
    // Falso quando não acha passagem: ou não há, ou é estreita demais para o mapa.
    bool flood(vec3 from) {
        distance.assign(open.size(),0xffff);
        toward.resize(open.size());
        const int first = cubeOf(goal.p+goal.up*.1f), last = cubeOf(from);
        if (first < 0) return false;
        for (auto& w : wave) w.clear();
        distance[first] = 0;
        toward[first] = first;
        wave[0].push_back(first);
        const std::array<int,3> stride{1,roomSize.x,roomSize.x*roomSize.y};
        const float fastest = *std::ranges::max_element(climber->speeds);
        // Custo de entrar em um cubo pelas superfícies que ele tem. Sem nenhuma que sirva é caro, mas não
        // proibido: o mapa é grosseiro e pode perder um apoio estreito.
        const auto price = [&](float speed) {
            return speed > 0 ? std::min(slowest,unsigned(std::lround(stepCost*fastest/speed))) : slowest;
        };
        std::array<unsigned,8> costs;
        for (unsigned kinds = 0; kinds < costs.size(); ++kinds) {
            float best = climber->speed(Medium::Air);
            for (int m = 0; m < 3; ++m) if (kinds>>m&1) best = std::max(best,climber->speeds[size_t(m)]);
            costs[kinds] = price(best);
        }
        const unsigned dropping = climber->body.climbs ? price(climber->speed(Medium::Floor)) : slowest;
        // Depois da partida ainda vale um pouco, para contornar.
        unsigned limit = 0xfffe;
        for (unsigned d = 0, idle = 0; idle < waves && d <= limit; ++d) {
            auto& front = wave[d%waves];
            idle = front.empty() ? idle+1 : 0;
            for (size_t k = 0; k < front.size(); ++k) {
                const int i = front[k];
                if (distance[i] != d) continue;
                if (i == last) limit = std::min(limit,d+8*stepCost);
                const auto reach = [&](int j, unsigned cost) {
                    if (distance[j] <= d+cost) return;
                    distance[j] = uint16_t(d+cost);
                    toward[j] = i;
                    wave[(d+cost)%waves].push_back(j);
                };
                const auto pass = [&](int j, int way) {
                    const int axis = way>>1;
                    return way&1 ? (open[j-stride[axis]]>>axis&1) != 0 : (open[j]>>axis&1) != 0;
                };
                std::array<bool,6> free;
                const glm::ivec3 c = cubeAt(i);
                for (int way = 0; way < 6; ++way) {
                    free[way] = (way&1 ? c[way>>1] > 0 : c[way>>1]+1 < roomSize[way>>1]) && pass(i,way);
                    if (!free[way]) continue;
                    const int j = i+(way&1 ? -1 : 1)*stride[way>>1];
                    const unsigned cost = costs[mediums[j]];
                    reach(j,way>>1 == 1 ? std::min(cost,dropping) : cost);
                }
                for (int a = 0; a < 4; ++a) for (int b = (a|1)+1; b < 6; ++b) if (free[a] && free[b]) {
                    const int p = i+(a&1 ? -1 : 1)*stride[a>>1], q = i+(b&1 ? -1 : 1)*stride[b>>1];
                    if (pass(p,b) && pass(q,a)) reach(p+q-i,costs[mediums[p+q-i]]*3/2);
                }
            }
            front.clear();
        }
        return last >= 0 && distance[last] != 0xffff;
    }
    // O que falta, pelo guia ou em linha reta, o que for maior, em metros do meio mais rápido.
    float remaining(const Hold& h) const {
        const float straight = glm::distance(h.p,goal.p);
        if (straight < 2*cube) return straight;
        const int here = cubeOf(h.p+h.up*.1f);
        if (here < 0 || distance[here] == 0xffff) return straight;
        const int ahead = toward[toward[here]];
        if (distance[ahead] == 0) return straight;
        return std::max(straight,glm::distance(h.p,middle(cubeAt(ahead)))+.9f*cube/stepCost*distance[ahead]);
    }

    // Pontos das faces de um sólido, sem os topos das lajes: esses já são o chão.
    void emit(int index) {
        const auto& [b,body] = solids[index];
        const float height = b.top-b.bottom, middle = (b.top+b.bottom)*.5f;
        const auto face = [&](int k, vec3 up, vec3 center, vec3 u, float width, vec3 v, float length) {
            const int id = index*6+k;
            faces[id] = {up,mediumOf(up)};
            if (std::min(width,length) < .03f) return;
            const int nu = std::max(1,int(std::ceil(width/patch))), nv = std::max(1,int(std::ceil(length/patch)));
            for (int j = 0; j < nv; ++j) for (int i = 0; i < nu; ++i) {
                const vec3 p = center+u*(width*((i+.5f)/nu-.5f))+v*(length*((j+.5f)/nv-.5f));
                if (covers(xz(p))) nodes.push_back({p,id});
            }
        };
        for (int k = 0; k < 4; ++k) {
            const vec2 n = (k < 2 ? b.axis : across(b.axis))*(k%2 ? -1.f : 1.f);
            face(k,point(n,0),point(b.center+n*(k < 2 ? b.half.x : b.half.y),middle),point(across(n),0),
                 2*(k < 2 ? b.half.y : b.half.x),upward,height);
        }
        const vec3 u = point(b.axis,0), v = point(across(b.axis),0);
        face(4,-upward,point(b.center,b.bottom),u,2*b.half.x,v,2*b.half.y);
        if (body >= 0) face(5,upward,point(b.center,b.top),u,2*b.half.x,v,2*b.half.y);
        if (index < movers) moverNodes[index+1] = int(nodes.size());
    }

    template<class F> bool any(vec2 lo, vec2 hi, F&& test) const {
        for (int i = 0; i < movers; ++i) if (test(solids[i])) return true;
        return fixed(lo,hi,test);
    }
    template<class F> bool fixed(vec2 lo, vec2 hi, F&& test) const {
        const ivec2 first = map->bucket(lo), last = map->bucket(hi);
        for (int y = first.y; y <= last.y; ++y) for (int x = first.x; x <= last.x; ++x) {
            const int at = x+y*map->bucketSize.x;
            for (int i = cellStart[at]; i < cellStart[at+1]; ++i) if (test(solids[cellItems[i]])) return true;
        }
        return false;
    }
    static bool within(const Solid& s, vec3 q, float margin) {
        if (q.y < s.box.bottom-margin || q.y > s.box.top+margin) return false;
        const vec2 d = glm::abs(local(s.box,q));
        return d.x <= s.box.half.x+margin && d.y <= s.box.half.y+margin;
    }
    bool backed(vec3 p, vec3 up) const {
        const vec3 q = p-up*.03f;
        return any(xz(q)-.025f,xz(q)+.025f,[&](const Solid& s) { return within(s,q,.025f); });
    }
    bool standing(vec3 p) const { return support(*map->room,xz(p),p.y+.025f,map->terrain) >= p.y-.045f || backed(p,upward); }

    // Leva de a até b o cilindro do corpo, erguido em `up`. `lift` é o relevo que ele ignora.
    bool blocked(vec3 a, vec3 b, vec3 up, float lift) const {
        const Traveler& t = climber->body;
        const float radius = std::max(t.radius-skin,.001f), flat = side(up.y);
        const vec2 pad(t.height*flat+radius);
        return any(glm::min(xz(a),xz(b))-pad,glm::max(xz(a),xz(b))+pad,[&](const Solid& s) {
            const float high = map->clearance(s.body,t);
            const float first = std::min(lift,high*.5f), half = std::max((high-first)*.5f-skin,.001f);
            const vec3 p = a+up*((first+high)*.5f), q = b+up*((first+high)*.5f);
            const float tall = std::abs(up.y)*half+flat*radius;
            if (std::max(p.y,q.y) <= s.box.bottom-tall || std::min(p.y,q.y) >= s.box.top+tall) return false;
            const float x = glm::dot(xz(up),s.box.axis), z = glm::dot(xz(up),across(s.box.axis));
            const vec2 reach = s.box.half+vec2(std::abs(x)*half+side(x)*radius,std::abs(z)*half+side(z)*radius);
            return segmentBox({local(s.box,p),p.y},{local(s.box,q),q.y},{-reach,s.box.bottom-tall},{reach,s.box.top+tall});
        });
    }
    // Ao virar um canto ou decolar o corpo gira: confere só a bola que cabe nele em qualquer posição.
    bool rolls(vec3 a, vec3 b) const {
        const Traveler& t = climber->body;
        const float radius = std::max(.9f*std::min(t.radius,t.height*.5f)-skin,.001f);
        return !any(glm::min(xz(a),xz(b))-radius,glm::max(xz(a),xz(b))+radius,[&](const Solid& s) {
            if (map->clearance(s.body,t) < t.height) return false;
            const vec2 reach = s.box.half+radius;
            return segmentBox({local(s.box,a),a.y},{local(s.box,b),b.y},{-reach,s.box.bottom-radius},{reach,s.box.top+radius});
        });
    }
    vec3 center(const Hold& h) const { return h.p+h.up*(climber->body.height*.5f); }
    // Degraus são maciços do piso à rampa.
    bool inStairs(vec3 p) const {
        return std::ranges::any_of(map->room->flights,[&](const auto& f) {
            return onFlight(f,xz(p)) && p.y > f.floor-.05f && p.y < ramp(f,xz(p))-.05f;
        });
    }
    // Terreno, rampas e pisos sem laje não estão entre os sólidos.
    bool sunk(const Hold& h) const {
        const vec3 c = center(h);
        if (inStairs(h.p) || inStairs(c)) return true;
        const float tall = std::abs(h.up.y)*climber->body.height*.5f+side(h.up.y)*climber->body.radius;
        return support(*map->room,xz(c),c.y,map->terrain) > c.y-tall+.03f;
    }
    bool fits(const Hold& h) const {
        if (h.medium == Medium::Floor)
            return map->walk(h.p,h.p,climber->body) || (map->clear(h.p,h.p,climber->body,true) && backed(h.p,upward));
        if (h.medium == Medium::Air) return !blocked(h.p,h.p,upward,0) && !sunk(h);
        return backed(h.p,h.up) && !blocked(h.p,h.p,h.up,climber->body.tread) && !sunk(h);
    }
    bool turns(const Hold& a, const Hold& b) const {
        if (!fits(b)) return false;
        const auto turn = corner(a,b,climber->body.radius);
        if (!turn || !turn->convex) return rolls(center(a),center(b));
        // Contorna a quina pelo lado de fora; ela precisa existir, e não ser um vão entre dois corpos.
        const vec3 outside = turn->edge+(a.up+b.up)*(climber->body.height*.5f), inner = turn->edge-(a.up+b.up)*.03f;
        return any(xz(inner)-.025f,xz(inner)+.025f,[&](const Solid& s) { return within(s,inner,.025f); }) &&
            rolls(center(a),outside) && rolls(outside,center(b));
    }
    bool crawls(vec3 a, vec3 b, vec3 up) const {
        const bool floor = mediumOf(up) == Medium::Floor;
        if (floor && map->walk(a,b,climber->body)) return true;
        if (floor ? !map->clear(a,b,climber->body,true) : blocked(a,b,up,climber->body.tread)) return false;
        const int samples = std::max(1,int(std::ceil(glm::distance(a,b)/.1f)));
        for (int i = 1; i <= samples; ++i) {
            const vec3 p = a+(b-a)*(float(i)/samples);
            if (floor ? !standing(p) : !backed(p,up)) return false;
        }
        return true;
    }
    bool valid(const Hold& a, const Hold& b, Link link) const {
        switch (link) {
        case Link::Along: return crawls(a.p,b.p,b.up) && !(b.medium == Medium::Floor ? inStairs(b.p) : sunk(b));
        case Link::Corner: return turns(a,b);
        case Link::Drop: return map->gap(a.p,b.p,climber->body);
        default:
            if (a.medium == Medium::Air && b.medium == Medium::Air) return !blocked(a.p,b.p,upward,0) && !sunk(b);
            return fits(b) && rolls(center(a),center(b));
        }
    }

    // Pés de quem solta da superfície e fica de pé no ar, com o mesmo centro.
    vec3 released(const Hold& h) const {
        const Traveler& t = climber->body;
        const vec3 flat = point(xz(h.up),0);
        return center(h)-upward*(t.height*.5f)+flat*std::max(0.f,t.radius-t.height*.5f);
    }
    static uint32_t airAt(glm::ivec3 i) {
        i += glm::ivec3(1024,64,1024);
        if (i.x < 0 || i.y < 0 || i.z < 0 || i.x >= 2048 || i.y >= 512 || i.z >= 2048) return startKey;
        return airKey|uint32_t(i.x)|uint32_t(i.y)<<11|uint32_t(i.z)<<20;
    }
    static glm::ivec3 airCell(uint32_t key) {
        return glm::ivec3(key&2047,key>>11&511,key>>20&2047)-glm::ivec3(1024,64,1024);
    }
    Hold hold(uint32_t key) const {
        if (key == goalKey) return goal;
        if (key&airKey) return {vec3(airCell(key))*lattice,upward,Medium::Air};
        if (!(key&surfaceKey)) return {map->nodes[key].p};
        const Node& n = nodes[key&~surfaceKey];
        return {n.p,faces[n.face].up,faces[n.face].medium};
    }
    template<class F> void near(vec3 p, float reach, F&& visit) const {
        const auto each = [&](int first, int last) {
            for (int i = first; i < last; ++i) if (norm2(nodes[i].p-p) <= reach*reach) visit(uint32_t(i));
        };
        if (moverNodes[0]) {
            const glm::ivec3 lo = glm::max(glm::ivec3(glm::floor((p-reach-low)/bin)),glm::ivec3(0));
            const glm::ivec3 hi = glm::min(glm::ivec3(glm::floor((p+reach-low)/bin)),bins-1);
            for (int z = lo.z; z <= hi.z; ++z) for (int y = lo.y; y <= hi.y; ++y) {
                const int row = bins.x*(y+bins.y*z);
                if (lo.x <= hi.x) each(binStart[row+lo.x],binStart[row+hi.x+1]);
            }
        }
        for (int i = 0; i < movers; ++i) {
            const Body& b = solids[i].box;
            const float span = reach+glm::length(b.half);
            if (norm2(xz(p)-b.center) <= span*span && p.y >= b.bottom-reach && p.y <= b.top+reach) each(moverNodes[i],moverNodes[i+1]);
        }
    }

    // Vizinhos de `a`. `stranded`: caiu onde não sabe andar e só alcança o que está ao lado do corpo.
    template<class F> void around(const Hold& a, uint32_t key, bool stranded, F&& visit) const {
        const Traveler& t = climber->body;
        const bool walks = climber->speed(Medium::Floor) > 0, flies = climber->speed(Medium::Air) > 0,
            air = a.medium == Medium::Air;
        const float turn = t.radius+1.1f*patch;
        const auto beside = [&](const Hold& b, vec3 q) {
            const vec3 d = glm::abs(released(b)-q);
            return std::max({d.x,d.y,d.z}) < lattice;
        };
        const auto relate = [&](uint32_t other, const Hold& b) {
            if (other == key || climber->speed(b.medium) <= 0) return;
            const vec3 way = b.p-a.p;
            if (stranded) visit(other,b,Link::Corner,glm::length(way));
            else if (air) { if (beside(b,a.p)) visit(other,b,Link::Fly,glm::length(way)); }
            else if (glm::dot(a.up,b.up) > .999f) {
                const float rise = std::abs(glm::dot(way,a.up)), length = glm::length(way);
                if (rise <= (a.medium == Medium::Floor ? step : t.tread)+.005f && length <= 1.6f*patch)
                    visit(other,b,Link::Along,length);
            } else if (const auto met = corner(a,b,t.radius)) visit(other,b,Link::Corner,met->length);
        };
        const auto columnsNear = [&](vec3 p, float reach, auto&& each) {
            const ivec2 lo = map->index(xz(p)-reach), hi = map->index(xz(p)+reach);
            for (int z = lo.y; z <= hi.y; ++z) for (int x = lo.x; x <= hi.x; ++x) {
                if (!map->contains({x,z})) continue;
                const auto [first,last] = map->column({x,z});
                for (int i = first; i < last; ++i) each(i);
            }
        };
        const float reach = stranded ? 2*t.radius+.45f : air ? t.height+t.radius+2*lattice : std::max(1.6f*patch,1.45f*turn);
        if (key < surfaceKey) {
            const ivec2 center = map->nodes[key].column;
            for (int z = -1; z <= 1; ++z) for (int x = -1; x <= 1; ++x) {
                if ((!x && !z) || !map->contains(center+ivec2(x,z))) continue;
                const auto [first,last] = map->column(center+ivec2(x,z));
                for (int i = first; i < last; ++i) {
                    const Hold b{map->nodes[i].p};
                    const float h = std::abs(a.p.y-b.p.y);
                    if (h <= step) visit(uint32_t(i),b,Link::Along,glm::distance(a.p,b.p));
                    else if (t.climbs) visit(uint32_t(i),b,Link::Drop,glm::distance(xz(a.p),xz(b.p))+h);
                }
            }
        } else if (walks) columnsNear(a.p,stranded ? reach : air ? lattice : std::min(reach,turn),[&](int i) {
            const Hold b{map->nodes[i].p};
            if (norm2(b.p-a.p) <= reach*reach) relate(uint32_t(i),b);
        });
        near(a.p,reach,[&](uint32_t i) {
            const Face& face = faces[nodes[i].face];
            if (climber->speed(face.medium) > 0) relate(surfaceKey|i,{nodes[i].p,face.up,face.medium});
        });
        if (!flies) return;
        const auto launch = [&](glm::ivec3 cell) {
            const Hold b{vec3(cell)*lattice,upward,Medium::Air};
            const uint32_t other = airAt(cell);
            if (other == startKey || other == key || b.p.y < 0 || b.p.y > ceiling+1.5f || !inside(xz(b.p),map->terrain.low,map->terrain.high) || !covers(xz(b.p))) return;
            visit(other,b,Link::Fly,glm::distance(a.p,b.p));
        };
        if (key&airKey) {
            const glm::ivec3 cell = airCell(key);
            for (int z = -1; z <= 1; ++z) for (int y = -1; y <= 1; ++y) for (int x = -1; x <= 1; ++x)
                if (x || y || z) launch(cell+glm::ivec3(x,y,z));
        } else {
            const glm::ivec3 cell(glm::floor(released(a)/lattice));
            for (int k = 0; k < 8; ++k) launch(cell+glm::ivec3(k&1,k>>1&1,k>>2&1));
        }
    }

    int record(uint32_t key) {
        if (records.size()*2 >= table.size()) {
            table.assign(std::max<size_t>(table.size()*2,1<<14),-1);
            for (int i = 0; i < int(records.size()); ++i) table[slot(records[i].key)] = i;
        }
        int& at = table[slot(key)];
        if (at < 0) {
            at = int(records.size());
            records.push_back({key,-1,0,-1,0,0,Link::Along,false,false});
        }
        return at;
    }
    size_t slot(uint32_t key) const {
        size_t at = (key*2654435769u>>7)&(table.size()-1);
        while (table[at] >= 0 && records[table[at]].key != key) at = (at+1)&(table.size()-1);
        return at;
    }

    // Onde a rota termina: no chão, no ar ou, para quem não tem nenhum dos dois, no ponto alcançável mais próximo.
    bool aim(vec3 at) {
        goalNode = -1;
        if (climber->speed(Medium::Floor) > 0 && (goalNode = map->nearest(at,climber->body,false)) >= 0) {
            const vec3 p = map->nodes[goalNode].p;
            goal = {map->walk(p,at,climber->body) ? at : p};
            return true;
        }
        if (climber->speed(Medium::Air) > 0) {
            goal = {at,upward,Medium::Air};
            if (fits(goal)) return true;
            float best = 1.6f;
            const glm::ivec3 cell(glm::round(at/lattice));
            Hold found = goal;
            for (int z = -5; z <= 5; ++z) for (int y = -2; y <= 5; ++y) for (int x = -5; x <= 5; ++x) {
                const Hold h{vec3(cell+glm::ivec3(x,y,z))*lattice,upward,Medium::Air};
                if (const float d = glm::distance(h.p,at); d < best && fits(h) && rolls(center(h),at+upward*.3f)) best = d, found = h;
            }
            goal = found;
            return best < 1.6f;
        }
        const vec3 raised = at+upward*.3f;
        for (float reach = 1; reach <= 8 && goalNode < 0; reach *= 2) {
            float best = std::numeric_limits<float>::max();
            near(at,reach,[&](uint32_t i) {
                const Hold h{nodes[i].p,faces[nodes[i].face].up,faces[nodes[i].face].medium};
                if (const float d = norm2(h.p-at); d < best && climber->speed(h.medium) > 0 && rolls(center(h),raised) && fits(h))
                    best = d, goalNode = int(surfaceKey|i), goal = h;
            });
        }
        return goalNode >= 0;
    }

    int search(Trek& trek, Hold start, vec3 at, int effort) {
        const bool grounded = start.medium == Medium::Floor && standing(start.p);
        if (start.medium == Medium::Floor && !grounded) start.medium = Medium::Air;
        const bool stranded = climber->speed(start.medium) <= 0;
        const float fastest = *std::ranges::max_element(climber->speeds);
        // Em linha reta e pelo meio mais rápido não há o que procurar.
        if (grounded && climber->speed(Medium::Floor) == fastest && map->walk(start.p,at,climber->body)) {
            trek.points.assign({start,{at}});
            return effort-1;
        }
        if (!covers(xz(at))) {
            // O destino está além do trecho: vai até o ponto alcançável mais perto da borda, na direção dele.
            const vec2 way = xz(at-start.p);
            const vec2 span = (windowHalf-1.f)/glm::max(glm::abs(way),vec2(1e-3f));
            const float edge = std::min(span.x,span.y);
            bool found = false;
            for (float t = 1; t > .3f && !found; t -= .1f) {
                vec3 near = start.p+(at-start.p)*(edge*t);
                if (climber->speed(Medium::Floor) > 0)
                    near.y = support(*map->room,xz(near),std::max(start.p.y,at.y)+.5f,map->terrain);
                found = covers(xz(near)) && near.y != missing && aim(near);
            }
            if (!found) return effort;
            trek.partial = true;
        } else if (!aim(at)) return effort;
        if (start.medium == Medium::Air && goal.medium == Medium::Air && !stranded && valid(start,goal,Link::Fly)) {
            goal.link = Link::Fly;
            trek.points.assign({start,goal});
            return effort-1;
        }
        records.clear();
        heap.clear();
        std::ranges::fill(table,-1);
        const auto later = [](const Entry& a, const Entry& b) { return a.rank > b.rank; };
        const int spare = flood(start.p+start.up*.1f) ? 0 : effort/2;
        effort -= spare;
        const auto queue = [&](int i, const Hold& h) {
            auto& r = records[i];
            if (r.left < 0) r.left = remaining(h);
            heap.push_back({r.cost+haste*r.left/fastest,r.cost,i});
            std::ranges::push_heap(heap,later);
        };
        const auto seconds = [&](const Hold& b, Link link, float length) {
            return length/climber->speed(link == Link::Fly ? Medium::Air : b.medium);
        };
        const auto relax = [&](int from, uint32_t key, const Hold& b, Link link, float length, bool checked) {
            const int i = record(key);
            const float cost = records[from].cost+seconds(b,link,length);
            auto& r = records[i];
            if (r.closed || (r.open && r.cost <= cost)) return;
            r.parent = from;
            r.cost = cost;
            r.link = link;
            r.checked = checked;
            r.open = true;
            queue(i,b);
        };
        const auto holdOf = [&](uint32_t key) { return key == startKey ? start : hold(key); };
        int closest = record(startKey), last = -1, order = 0;
        records[closest].open = records[closest].checked = true;
        queue(closest,start);
        float nearest = records[closest].left-.3f;
        closest = -1;
        while (!heap.empty()) {
            std::ranges::pop_heap(heap,later);
            const Entry entry = heap.back();
            heap.pop_back();
            const int i = entry.record;
            if (records[i].closed || !records[i].open || entry.cost != records[i].cost) continue;
            const uint32_t key = records[i].key;
            const Hold here = holdOf(key);
            if (!records[i].checked) {
                // O trecho só é conferido quando a rota chegaria por ele; se falha, vale o melhor dos outros.
                if (effort-- <= 0) break;
                if (!valid(holdOf(records[records[i].parent].key),here,records[i].link)) {
                    if (!fits(here)) { records[i].closed = -1; continue; }
                    int parent = -1;
                    float cost = std::numeric_limits<float>::max();
                    Link link{};
                    const int failed = records[i].parent, tried = std::exchange(records[i].tried,order);
                    around(here,key,false,[&](uint32_t other, const Hold& b, Link by, float length) {
                        const size_t found = slot(other);
                        if (table[found] < 0 || table[found] == failed || records[table[found]].closed <= tried) return;
                        const float sum = records[table[found]].cost+seconds(here,by,length);
                        if (sum >= cost) return;
                        --effort;
                        if (valid(b,here,by)) parent = table[found], cost = sum, link = by;
                    });
                    records[i].open = parent >= 0;
                    if (parent < 0) continue;
                    records[i].parent = parent;
                    records[i].cost = cost;
                    records[i].link = link;
                    records[i].checked = true;
                    queue(i,here);
                    continue;
                }
            }
            records[i].closed = ++order;
            if (key == goalKey) { last = i; break; }
            if (records[i].left < nearest) nearest = records[i].left, closest = i;
            around(here,key,stranded && key == startKey,[&](uint32_t other, const Hold& b, Link link, float length) {
                relax(i,other,b,link,length,false);
            });
            if (int(key) == goalNode) relax(i,goalKey,goal,Link::Along,glm::distance(here.p,goal.p),true);
            else if (climber->speed(Medium::Air) > 0 && here.medium == Medium::Air) {
                const vec3 d = glm::abs(released(goal)-here.p);
                if (std::max({d.x,d.y,d.z}) <= lattice && valid(here,goal,Link::Fly))
                    relax(i,goalKey,goal,Link::Fly,glm::distance(here.p,goal.p),true);
            }
        }
        if (last < 0) {
            // Sem caminho não há rota; com o limite estourado, vale chegar mais perto e continuar de lá.
            if (effort > 0 || closest < 0) return std::max(0,effort)+spare;
            last = closest;
            trek.partial = true;
        }
        chain.clear();
        for (int i = last; i >= 0; i = records[i].parent) chain.push_back(i);
        raw.clear();
        for (auto k = chain.rbegin(); k != chain.rend(); ++k) {
            Hold next = holdOf(records[*k].key);
            next.link = records[*k].link;
            if (!raw.empty()) {
                const Hold before = raw.back();
                if (next.link == Link::Drop) raw.push_back({before.p.y > next.p.y ? vec3(next.p.x,before.p.y,next.p.z)
                    : vec3(before.p.x,next.p.y,before.p.z),upward,Medium::Floor,Link::Drop});
                else if (next.link == Link::Corner)
                    if (const auto turn = corner(before,next,climber->body.radius); turn && turn->convex)
                        raw.push_back({turn->edge,before.up,before.medium,Link::Corner});
            }
            raw.push_back(next);
        }
        straighten(trek.points);
        return std::max(0,effort)+spare;
    }

    // A malha anda em oito ou vinte e seis direções; estica cada trecho feito do mesmo jeito.
    void straighten(std::vector<Hold>& out) const {
        const auto same = [&](size_t a, size_t b) {
            return raw[b].link == (raw[a].medium == Medium::Air ? Link::Fly : Link::Along) &&
                raw[b].medium == raw[a].medium && glm::dot(raw[a].up,raw[b].up) > .999f;
        };
        out.assign(1,raw.front());
        int checks = 48;
        for (size_t i = 0; i+1 < raw.size();) {
            size_t last = i;
            while (last+1 < raw.size() && same(i,last+1)) ++last;
            last = std::max(last,i+1);
            while (last > i+1 && (checks-- <= 0 || !valid(raw[i],raw[last],raw[last].link))) last = i+(last-i)/2;
            i = last;
            out.push_back(raw[i]);
        }
    }
};

Navigator::~Navigator() = default;
void Navigator::translate(vec3 d) {
    const vec2 h = xz(d);
    terrain.low += h, terrain.high += h;
    gridLow += h, gridHigh += h;
    origin += h;
    for (int i = 0; i < movingCount; ++i) moving[i].center += h;
    if (obstacle_) obstacle_->center += h;
    for (auto& n : nodes) n.p += d;
    for (auto& s : surfaces) s.reset();
}
Navigator::Navigator(Navigator&&) noexcept = default;
Navigator& Navigator::operator=(Navigator&&) noexcept = default;

Navigator::Surfaces& Navigator::climbing(const Climber& climber, vec3 feet) {
    auto* chosen = &surfaces[0];
    if (!whole) {
        const auto rank = [&](const std::unique_ptr<Surfaces>& s) {
            return !s ? -1.0 : s->covers(xz(feet),Surfaces::windowEdge) ? -2.0 : double(s->used);
        };
        for (auto& s : surfaces) if (rank(s) < rank(*chosen)) chosen = &s;
    }
    if (!*chosen) *chosen = std::make_unique<Surfaces>();
    auto& paths = **chosen;
    paths.refresh(*this,xz(feet));
    paths.climber = &climber;
    paths.used = ++uses;
    return paths;
}

int Navigator::plan(Trek& trek, vec3 feet, vec3 up, vec3 goal, const Climber& climber, int effort) {
    trek.points.clear(); trek.next = 0; trek.partial = false;
    if (effort <= 0) return 0;
    if (!whole && nodes.size() > nodeLimit) forget();
    return climbing(climber,feet).search(trek,{feet,up,mediumOf(up)},goal,effort);
}

Navigator::Stride Navigator::follow(Trek& trek, vec3& feet, vec3& up, vec3 goal, float dt, float pace,
                                    const Climber& climber, float redirect) {
    using Link = Hold::Link;
    trek.retry = std::max(0.f,trek.retry-dt);
    const bool elsewhere = !trek.assigned || norm2(goal-trek.goal) > redirect*redirect;
    const bool over = trek.next >= trek.points.size();
    // No meio de um canto, da decolagem ou do pouso não há de onde replanejar.
    const auto between = [&](const Hold& target) {
        return target.link == Link::Corner || target.link == Link::Drop || (target.link == Link::Fly && trek.next &&
            (target.medium != Medium::Air || trek.points[trek.next-1].medium != Medium::Air));
    };
    const bool halfway = !over && between(trek.points[trek.next]);
    if (trek.retry == 0 && !halfway && (trek.points.empty() || elsewhere || (over && trek.partial))) {
        plan(trek,feet,up,goal,climber);
        trek.assigned = true;
        trek.goal = goal;
        trek.retry = trek.points.empty() ? .85f : .25f;
    }
    auto& paths = climbing(climber,feet);
    Stride stride{false,0,{}};
    float time = dt;
    while (trek.next < trek.points.size()) {
        const Hold target = trek.points[trek.next];
        const vec3 way = target.p-feet;
        const float length = glm::length(way);
        const float speed = climber.speed(target.link == Link::Fly ? Medium::Air : target.medium);
        if (length < .001f) { up = target.up; ++trek.next; continue; }
        const float amount = std::min({length,speed*pace*time,.08f});
        const vec3 p = feet+way*(amount/length);
        const Hold from = trek.next ? trek.points[trek.next-1] : target;
        const bool flight = target.link == Link::Fly && from.medium == Medium::Air && target.medium == Medium::Air;
        if (speed <= 0 || !(target.link == Link::Along ? paths.crawls(feet,p,target.up)
                            : target.link == Link::Drop ? clear(feet,p,climber.body)
                            : flight ? !paths.blocked(feet,p,upward,0) : paths.valid(from,target,target.link))) {
            trek.points.clear(); trek.next = 0; trek.retry = .25f;
            break;
        }
        if (amount <= 0) break;
        up = target.up;
        feet = p;
        time -= amount/(speed*pace);
        stride.traveled += amount;
        stride.heading = way/length;
    }
    stride.arrived = (!trek.points.empty() && trek.next == trek.points.size() && !trek.partial &&
                      norm2(goal-trek.goal) <= redirect*redirect) || norm2(feet-goal) < .0064f;
    return stride;
}

std::optional<Hold> Navigator::grip(vec3 feet, vec3 up, const Climber& climber) {
    if (up.y > .999f && landing(feet) >= feet.y-.045f) return Hold{feet,up};
    const auto& paths = climbing(climber,feet);
    constexpr float reach = .05f;
    std::optional<Hold> best;
    float worst = std::numeric_limits<float>::max();
    paths.any(xz(feet)-reach,xz(feet)+reach,[&](const Surfaces::Solid& s) {
        for (int k = 0, first = int(&s-paths.solids.data())*6; k < 6; ++k) {
            const auto& face = paths.faces[first+k];
            if (climber.speed(face.medium) <= 0 || (k == 5 && s.body < 0)) continue;
            const Body& b = s.box;
            const vec2 d = local(b,feet);
            const float gap = k == 4 ? b.bottom-feet.y : k == 5 ? feet.y-b.top
                : (k%2 ? -1.f : 1.f)*(k < 2 ? d.x : d.y)-(k < 2 ? b.half.x : b.half.y);
            const float agree = glm::dot(up,face.up), score = std::abs(gap)+(1-agree)*reach;
            if (std::abs(gap) > reach || score >= worst) continue;
            const Hold h{feet-face.up*gap,face.up,face.medium};
            if (!Surfaces::within(s,h.p,.025f) || (agree < .95f && !paths.fits(h))) continue;
            best = h;
            worst = score;
        }
        return false;
    });
    return best;
}

float Navigator::rootFootGround(vec3 at) const {
    const float top = support(*room, xz(at), at.y + step + .06f, terrain);
    return top < at.y - .40f ? at.y : tread(*room, point(xz(at), top));
}

float Navigator::landing(vec3 feet) const {
    constexpr float ground = -.12f; // O solo sob a casa, onde uma laje do térreo foi aberta.
    float y = support(*room,xz(feet),feet.y+.025f,terrain);
    const auto rest = [&](int i, const Body& b) {
        if (b.top <= y || b.top > feet.y+.025f || !active(*room,i)) return;
        const vec2 d = glm::abs(local(b,feet));
        if (d.x <= b.half.x && d.y <= b.half.y) y = b.top;
    };
    for (int i = 0; i < movingCount; ++i) rest(i,moving[i]);
    const ivec2 at = bucket(xz(feet));
    for (const int i : buckets[at.x+at.y*bucketSize.x]) rest(i,room->bodies[i]);
    if (room->heightGrid && y != missing) return y;
    return std::max(y,ground);
}

std::optional<vec3> Navigator::aside(vec3 feet, const Traveler& traveler) const {
    std::optional<vec3> best;
    float shortest = std::numeric_limits<float>::max();
    const bool wedged = !clear(feet,feet,traveler);
    const auto escape = [&](int i, const Body& b) {
        const vec2 reach = b.half+traveler.radius, d = local(b,feet);
        if (!active(*room,i) || std::abs(d.x) > reach.x || std::abs(d.y) > reach.y ||
            b.top < feet.y-.35f || b.bottom > feet.y+(wedged ? traveler.height : 0)) return;
        for (int k = 0; k < 4; ++k) {
            const float sign = k%2 ? -1.f : 1.f, away = (k < 2 ? reach.x-sign*d.x : reach.y-sign*d.y)+.02f;
            const vec3 p = feet+point((k < 2 ? b.axis : across(b.axis))*(sign*away),0);
            if (away >= shortest || !(wedged ? clear(p,p,traveler) : clear(feet,p,traveler) && clear(p,p-vec3(0,.1f,0),traveler))) continue;
            shortest = away;
            best = p;
        }
    };
    for (int i = 0; i < movingCount; ++i) escape(i,moving[i]);
    const ivec2 lo = bucket(xz(feet)-traveler.radius), hi = bucket(xz(feet)+traveler.radius);
    for (int y = lo.y; y <= hi.y; ++y) for (int x = lo.x; x <= hi.x; ++x)
        for (const int i : buckets[x+y*bucketSize.x]) escape(i,room->bodies[i]);
    return best;
}

std::optional<vec3> Navigator::beside(vec3 at, const Traveler& traveler) const {
    if (walk(at,at,traveler)) return at;
    at.y = support(*room,xz(at),at.y+.026f,terrain); // A peça pode estar sobre outra ou presa à parede.
    if (at.y == missing) return std::nullopt;
    if (walk(at,at,traveler)) return at;
    Traveler still = traveler;
    still.opens = false; // Não para no vão de uma porta fechada.
    const auto* zone = room->zone(at+vec3(0,.04f,0));
    const ivec2 center = index(xz(at));
    std::vector<std::pair<float,int>> sides;
    constexpr int extent = int(besideReach/cell);
    for (int z = -extent; z <= extent; ++z) for (int x = -extent; x <= extent; ++x) {
        const ivec2 pos = center+ivec2(x,z);
        if (!contains(pos)) continue;
        const auto [begin,end] = column(pos);
        for (int i = begin; i < end; ++i) {
            const vec3 p = nodes[i].p;
            if (const float d = norm2(at-p); d <= besideReach*besideReach && std::abs(at.y-p.y) <= step &&
                room->zone(p+vec3(0,.04f,0)) == zone && clear(p,p,still,true)) sides.push_back({d,i});
        }
    }
    std::ranges::sort(sides);
    // O vão entre a cama e a parede é o mais próximo e não serve: ninguém chega a ele. Vale o lado de onde se sai.
    constexpr float outside = 2*besideReach;
    std::unordered_set<int> seen;
    std::vector<int> open;
    for (const auto& [distance,side] : sides) {
        if (!seen.insert(side).second) continue;
        open.assign(1,side);
        while (!open.empty()) {
            const Node n = nodes[open.back()]; // Um ladrilho novo pode mover o vetor.
            open.pop_back();
            if (norm2(xz(n.p-at)) > outside*outside) return nodes[side].p;
            for (int z = -1; z <= 1; ++z) for (int x = -1; x <= 1; ++x) {
                const ivec2 pos = n.column+ivec2(x,z);
                if ((!x && !z) || !contains(pos)) continue;
                const auto [begin,end] = column(pos);
                for (int i = begin; i < end; ++i)
                    if (!seen.contains(i) && std::abs(n.p.y-nodes[i].p.y) <= step && walk(n.p,nodes[i].p,traveler)) {
                        seen.insert(i);
                        open.push_back(i);
                    }
            }
        }
    }
    return std::nullopt;
}
} // namespace venn
