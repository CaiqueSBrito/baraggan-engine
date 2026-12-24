#include "acoustics.hpp"
#include "renderer.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <numbers>
#include <glm/geometric.hpp>

namespace venn {
namespace {
using glm::vec2, glm::vec3, glm::ivec3;
constexpr float side = .25f, margin = 1.f;
constexpr float together = 64;   // Até este lado, em metros, uma grade só cobre todas as casas.
constexpr float neighbors = 4;   // Cômodos mais perto que isso são da mesma casa.
constexpr float nearer = 3;      // Folga para trocar de casa.
constexpr float gap = .02f;      // Frestas menores que isso contam como fechadas.
constexpr int straightCost = 5, diagonalCost = 7;
constexpr float costLength = side/straightCost;
constexpr uint16_t unreached = 0xffff;

// Nove direções e, nos nove índices seguintes, as opostas.
constexpr int forwardCount = 9;
constexpr auto steps = [] {
    std::array<std::array<int,3>,forwardCount*2> s{{
        {1,0,0},{0,1,0},{0,0,1},{1,1,0},{1,-1,0},{1,0,1},{1,0,-1},{0,1,1},{0,1,-1}}};
    for (int i = 0; i < forwardCount; ++i) s[i+forwardCount] = {-s[i][0],-s[i][1],-s[i][2]};
    return s;
}();
ivec3 step(int i) { return {steps[i][0],steps[i][1],steps[i][2]}; }
constexpr int cost(int i) { return i%forwardCount < 3 ? straightCost : diagonalCost; }
int opposite(int i) { return (i+forwardCount)%(2*forwardCount); }

vec3 local(const Body& b, vec3 p) {
    const vec2 d = vec2(p.x,p.z)-b.center;
    return {glm::dot(d,b.axis),p.y-(b.bottom+b.top)*.5f,d.y*b.axis.x-d.x*b.axis.y};
}
vec3 halves(const Body& b) { return {b.half.x,(b.top-b.bottom)*.5f,b.half.y}; }
bool contains(const Body& b, vec3 p) {
    return glm::all(glm::lessThan(glm::abs(local(b,p)),halves(b)));
}
bool meets(vec3 from, vec3 delta, vec3 half) {
    float enter = 0, leave = 1;
    for (int i = 0; i < 3; ++i) {
        if (std::abs(delta[i]) < 1e-6f) {
            if (std::abs(from[i]) >= half[i]) return false;
        } else {
            const float t = (-half[i]-from[i])/delta[i], u = (half[i]-from[i])/delta[i];
            enter = std::max(enter,std::min(t,u));
            leave = std::min(leave,std::max(t,u));
            if (enter >= leave) return false;
        }
    }
    return true;
}
}

bool Acoustics::Solid::operator==(const Solid& o) const {
    return body.center == o.body.center && body.half == o.body.half && body.axis == o.body.axis &&
           body.bottom == o.body.bottom && body.top == o.body.top && material == o.material;
}

Acoustics::Box Acoustics::bounds(const Body& b) {
    const vec2 reach = glm::abs(b.axis)*b.half.x+glm::abs(vec2(-b.axis.y,b.axis.x))*b.half.y;
    return {{b.center.x-reach.x,b.bottom,b.center.y-reach.y},{b.center.x+reach.x,b.top,b.center.y+reach.y}};
}

Acoustics::Acoustics(const Room& r) : room(r) {
    const auto wide = [](const Area& a) { return std::max(a.high.x-a.low.x,a.high.y-a.low.y) > together; };
    const auto merge = [](const Area& a, const Area& b) { return Area{glm::min(a.low,b.low),glm::max(a.high,b.high)}; };
    for (const auto& zone : room.zones) areas.push_back({zone.low,zone.high});
    // Área só com cenário: sem cômodos, a grade cobre as construções que o som contorna.
    if (room.zones.empty()) for (int i = 0; i < int(room.bodies.size()); ++i) {
        if (!room.collides(i)) continue;
        const auto box = bounds(room.bodies[i]);
        areas.push_back({{box.low.x,box.low.z},{box.high.x,box.high.z}});
    }
    if (areas.empty()) areas.push_back({});
    Area all = areas[0];
    for (const auto& a : areas) all = merge(all,a);
    if (!wide(all)) areas = {all};
    else for (bool joined = true; joined;) {
        joined = false;
        for (size_t i = 0; i < areas.size(); ++i) for (size_t k = i+1; k < areas.size();) {
            const vec2 gap = glm::max(areas[i].low-areas[k].high,areas[k].low-areas[i].high);
            if (std::max(gap.x,gap.y) >= neighbors || wide(merge(areas[i],areas[k]))) { ++k; continue; }
            areas[i] = merge(areas[i],areas[k]);
            areas.erase(areas.begin()+std::ptrdiff_t(k));
            joined = true;
        }
    }
    enter(0);
}

void Acoustics::enter(size_t area) {
    current = area;
    const auto [a,b] = areas[area];
    low = {a.x,1e9f,a.y};
    vec3 high{b.x,-1e9f,b.y};
    const auto raise = [&](float bottom, float top) { low.y = std::min(low.y,bottom); high.y = std::max(high.y,top); };
    for (const auto& zone : room.zones)
        if (glm::all(glm::greaterThanEqual(zone.low,a)) && glm::all(glm::lessThanEqual(zone.high,b))) raise(zone.floor,zone.floor+3.f);
    if (room.zones.empty()) for (int i = 0; i < int(room.bodies.size()); ++i) {
        if (!room.collides(i)) continue;
        const auto box = bounds(room.bodies[i]);
        if (box.low.x >= a.x && box.low.z >= a.y && box.high.x <= b.x && box.high.z <= b.y) raise(box.low.y,box.high.y);
    }
    if (low.y > high.y) low.y = high.y = 0;
    // Um metro em volta das paredes deixa o som contornar a casa pelo lado de fora.
    low -= vec3(margin,0,margin);
    high += vec3(margin,0,margin);
    size = glm::max(ivec3(glm::ceil((high-low)/side)),ivec3(1));
    open.assign(size_t(size.x)*size.y*size.z,0);
    refresh({low,high});
}

void Acoustics::update(const View& view) {
    auto& [slabs,panes,bodies] = incoming;
    slabs.clear();
    for (const auto& s : room.slabs)
        slabs.push_back({{(s.low+s.high)*.5f,(s.high-s.low)*.5f,{1,0},s.bottom,s.top},SoundMaterialId::Masonry});
    panes.clear();
    for (const auto& pane : room.panes) panes.push_back({pane,SoundMaterialId::Glass});
    bodies.clear();
    for (int i = 0; i < int(room.bodies.size()); ++i) {
        Solid s{room.bodies[i],size_t(i) < room.soundMaterials.size() ? SoundMaterialId(room.soundMaterials[i])
                                                                       : SoundMaterialId::Masonry};
        if (!room.collides(i)) s.body = {};
        else if (i < room.rug()) {
            auto m = view.motion[i];
            if (m.x == 0 && m.y == 0) m.x = 1;
            const auto turn = [m](vec2 v) { return vec2(m.x*v.x-m.y*v.y,m.y*v.x+m.x*v.y); };
            s.body.center = turn(s.body.center)+vec2(m.z,m.w);
            s.body.axis = turn(s.body.axis);
        }
        bodies.push_back(s);
    }

    std::vector<Box> changed;
    for (size_t list = 0; list < solids.size(); ++list) {
        auto& now = incoming[list];
        auto& old = solids[list];
        const size_t common = std::min(now.size(),old.size());
        for (size_t i = 0; i < std::max(now.size(),old.size()); ++i) {
            if (i < common && now[i] == old[i]) continue;
            if (i < old.size()) changed.push_back(boxes[list][i]);
            if (i < now.size()) changed.push_back(bounds(now[i].body));
        }
        old.swap(now);
        boxes[list].resize(old.size());
        std::ranges::transform(old,boxes[list].begin(),[](const Solid& s) { return bounds(s.body); });
    }
    if (areas.size() > 1) {
        const vec2 eye(view.eye.x,view.eye.z);
        const auto away = [&](size_t i) { return glm::distance(eye,glm::clamp(eye,areas[i].low,areas[i].high)); };
        size_t best = current;
        for (size_t i = 0; i < areas.size(); ++i) if (away(i) < away(best)) best = i;
        if (away(best)+nearer < away(current)) {
            enter(best);
            ++changes;
            return;
        }
    }
    if (changed.empty()) return;
    ++changes;
    // Muitas mudanças juntas: uma passada na região inteira sai mais barata que várias sobrepostas.
    if (changed.size() > 32) {
        Box all = changed[0];
        for (const auto& b : changed) if (b.low != b.high)
            all = {glm::min(all.low,b.low),glm::max(all.high,b.high)};
        refresh(all);
    } else for (const auto& b : changed) if (b.low != b.high) refresh(b);
}

vec3 Acoustics::center(int c) const { return low+(vec3(at(c))+.5f)*side; }
ivec3 Acoustics::locate(vec3 p) const {
    return glm::clamp(ivec3(glm::floor((p-low)/side)),ivec3(0),size-1);
}

void Acoustics::refresh(const Box& changed) {
    // As ligações partem da célula: a vizinha que cruza a região também entra.
    const ivec3 from = glm::max(locate(changed.low-gap)-1,ivec3(0)), to = glm::min(locate(changed.high+gap)+1,size-1);
    for (int z = from.z; z <= to.z; ++z) for (int y = from.y; y <= to.y; ++y) for (int x = from.x; x <= to.x; ++x) {
        const ivec3 c{x,y,z};
        for (int d = 0; d < forwardCount; ++d) {
            const ivec3 n = c+step(d);
            if (glm::any(glm::lessThan(n,ivec3(0))) || glm::any(glm::greaterThanEqual(n,size))) continue;
            open[cell(c)] |= 1u<<d;
            open[cell(n)] |= 1u<<opposite(d);
        }
    }
    for (size_t list = 0; list < solids.size(); ++list) for (size_t i = 0; i < solids[list].size(); ++i) {
        const auto& b = boxes[list][i];
        if (b.low == b.high || b.high.x < low.x || b.high.z < low.z || b.low.x > low.x+side*float(size.x) ||
            b.low.z > low.z+side*float(size.z)) continue;
        const ivec3 first = glm::max(from,locate(b.low-gap)-1), last = glm::min(to,locate(b.high+gap)+1);
        if (glm::all(glm::lessThanEqual(first,last))) block(solids[list][i],first,last);
    }
}

void Acoustics::block(const Solid& solid, ivec3 first, ivec3 last) {
    const auto& b = solid.body;
    const vec3 half = halves(b)+gap;
    std::array<vec3,forwardCount> delta;
    for (int d = 0; d < forwardCount; ++d) {
        const vec3 v = vec3(step(d))*side;
        delta[d] = {v.x*b.axis.x+v.z*b.axis.y,v.y,v.z*b.axis.x-v.x*b.axis.y};
    }
    for (int z = first.z; z <= last.z; ++z) for (int y = first.y; y <= last.y; ++y) for (int x = first.x; x <= last.x; ++x) {
        const ivec3 c{x,y,z};
        const int index = cell(c);
        const vec3 p = local(b,low+(vec3(c)+.5f)*side);
        if (glm::any(glm::greaterThan(glm::abs(p),half+side*std::numbers::sqrt2_v<float>))) continue;
        for (int d = 0; d < forwardCount; ++d) {
            if (!(open[index]>>d&1) || !meets(p,delta[d],half)) continue;
            open[index] &= ~(1u<<d);
            open[cell(c+step(d))] &= ~(1u<<opposite(d));
        }
    }
}

template<class F> void Acoustics::crossed(vec3 a, vec3 b, F&& hit) const {
    const vec3 least = glm::min(a,b), most = glm::max(a,b);
    const auto test = [&](size_t list, size_t i) {
        const auto& box = boxes[list][i];
        if (box.low.x > most.x || box.high.x < least.x || box.low.y > most.y || box.high.y < least.y ||
            box.low.z > most.z || box.high.z < least.z) return false;
        const auto& s = solids[list][i];
        const vec3 from = local(s.body,a), to = local(s.body,b), half = halves(s.body);
        return meets(from,to-from,half) && !contains(s.body,a) && !contains(s.body,b) && hit(s);
    };
    const auto [slabs,panes,bodies] = std::array{boxes[0].size(),boxes[1].size(),boxes[2].size()};
    for (size_t i = 0; i < slabs; ++i) if (test(0,i)) return;
    for (size_t i = 0; i < panes; ++i) if (test(1,i)) return;
    room.bodiesNear({a.x,a.z},{b.x,b.z},gap,crossing);
    for (const int i : crossing) if (size_t(i) < bodies && test(2,size_t(i))) return;
}

bool Acoustics::clear(vec3 a, vec3 b) const {
    bool free = true;
    crossed(a,b,[&](const Solid&) { free = false; return true; });
    return free;
}

// Células livres mais próximas de um ponto que pode estar dentro do próprio móvel ou fora da grade.
template<class F> void Acoustics::entries(vec3 p, F&& found) const {
    const ivec3 middle = locate(p);
    bool any = false;
    for (int radius = 0; radius <= 4 && !any; ++radius) {
        const ivec3 from = glm::max(middle-radius,ivec3(0)), to = glm::min(middle+radius,size-1);
        for (int z = from.z; z <= to.z; ++z) for (int y = from.y; y <= to.y; ++y) for (int x = from.x; x <= to.x; ++x) {
            const ivec3 c{x,y,z}, away = glm::abs(c-middle);
            if (std::max({away.x,away.y,away.z}) != radius) continue;
            const int index = cell(c);
            if (!open[index] || !clear(p,center(index))) continue;
            any = true;
            found(index);
        }
    }
}

size_t Acoustics::Field::bytes() const {
    size_t total = distance.capacity()*sizeof(distance[0])+previous.capacity()+routes.capacity()*sizeof(Route);
    for (const auto& bucket : buckets) total += bucket.capacity()*sizeof(int);
    return total;
}

void Acoustics::start(Field& f, vec3 origin, float range) const {
    f.origin = origin;
    f.revision = changes;
    f.area = current;
    f.complete = false;
    f.distance.assign(open.size(),unreached);
    f.previous.resize(open.size());
    f.routes.clear();
    for (auto& bucket : f.buckets) bucket.clear();
    f.limit = std::min(int(range/costLength),int(unreached)-diagonalCost-1);
    f.wave = f.limit;
    std::vector<std::pair<int,int>> seeds;
    entries(origin,[&](int c) {
        const int cost = int(std::lround(glm::distance(origin,center(c))/costLength));
        seeds.emplace_back(cost,c);
        f.wave = std::min(f.wave,cost);
    });
    for (const auto [cost,c] : seeds) {
        // A onda só guarda as próximas oito distâncias; as entradas ficam a poucas delas umas das outras.
        f.distance[c] = uint16_t(std::min(cost,f.wave+7));
        f.previous[c] = 0xff;
        f.buckets[f.distance[c]%8].push_back(c);
    }
}

bool Acoustics::expand(Field& f, int cells) const {
    if (f.complete || !fits(f)) return f.complete = true;
    int empty = 0;
    for (; f.wave <= f.limit && empty < 8; ++f.wave) {
        auto& bucket = f.buckets[f.wave%8];
        empty = bucket.empty() ? empty+1 : 0;
        while (!bucket.empty()) {
            const int c = bucket.back();
            bucket.pop_back();
            if (f.distance[c] != f.wave) continue;
            if (cells-- <= 0) {
                bucket.push_back(c);
                return false;
            }
            for (uint32_t ways = open[c]; ways; ways &= ways-1) {
                const int d = std::countr_zero(ways);
                const int n = c+(steps[d][2]*size.y+steps[d][1])*size.x+steps[d][0];
                const int reach = f.wave+cost(d);
                if (reach >= f.distance[n]) continue;
                f.distance[n] = uint16_t(reach);
                f.previous[n] = uint8_t(d);
                f.buckets[reach%8].push_back(n);
            }
        }
    }
    return f.complete = true;
}

const Acoustics::Field::Route& Acoustics::route(Field& f, vec3 source) const {
    const int home = cell(locate(source));
    for (auto& known : f.routes)
        if (known.cell == home && (!known.reached || clear(source,known.last))) return known;
    if (f.routes.size() >= 128) f.routes.clear();
    auto& r = f.routes.emplace_back(Field::Route{.cell = home});
    int best = -1;
    float least = 1e9f;
    entries(source,[&](int c) {
        if (f.distance[c] == unreached) return;
        const float length = f.distance[c]*costLength+glm::distance(source,center(c));
        if (length < least) least = length, best = c;
    });
    if (best < 0) return r;
    r.reached = true;
    std::vector<vec3> path;
    for (int c = best;;) {
        path.push_back(center(c));
        const int d = f.previous[c];
        if (d == 0xff) break;
        c = cell(at(c)-step(d));
    }
    // Estica o caminho da grade até as quinas.
    vec3 corner = source;
    size_t i = 0;
    bool first = true;
    for (;;) {
        size_t next = i;
        while (next+1 < path.size() && clear(corner,path[next+1])) ++next;
        if (first) r.last = path[next];
        else r.inner += glm::distance(corner,path[next]);
        first = false;
        corner = path[next];
        if (clear(corner,f.origin) || next+1 == path.size()) break;
        i = next+1;
    }
    r.first = corner;
    return r;
}

Acoustics::Sound Acoustics::hear(Field& f, vec3 ear, vec3 source) const {
    float through = 1, dull = 1;
    bool free = true;
    crossed(ear,source,[&](const Solid& s) {
        const auto& m = soundMaterials[size_t(s.material)];
        free = false;
        through *= m.gain;
        dull *= m.cutoff;
        return through < 1e-3f;
    });
    if (free) return {1,1,source};
    if (!fits(f)) return {through,dull,source};
    const float straight = glm::distance(ear,source);
    const vec3 ahead = straight > 1e-4f ? (source-ear)/straight : vec3(0,1,0);
    const auto& r = route(f,source);
    if (!r.reached) return {through,dull,source};
    const float leg = glm::distance(ear,r.first);
    const float length = std::max(straight,leg+r.inner+glm::distance(r.last,source));
    const float detour = length-straight;
    const float around = 1/std::sqrt(1+2*detour), bright = 1/(1+1.2f*detour);
    // As duas partes chegam somadas em energia, cada uma do seu lado.
    const float a = through*through, b = around*around, total = a+b;
    const vec3 turn = leg > 1e-4f ? (r.first-ear)/leg : ahead;
    vec3 from = (a*ahead+b*turn)/total;
    const float size2 = glm::dot(from,from);
    from = size2 > 1e-4f ? from/std::sqrt(size2) : turn;
    return {std::min(1.f,std::sqrt(total)),(a*dull+b*bright)/total,ear+from*straight};
}
}
