#include "acoustics.hpp"
#include "../render/renderer.hpp"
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
constexpr float spacing = .45f;      // Distância entre os pontos medidos de uma parede.
constexpr float inward = .2f, outward = .3f; // De onde a onde se atravessa a borda de um cômodo.
constexpr float storey = 3.f;
constexpr int surveyBudget = 96;     // Pontos medidos por quadro.
constexpr float yardReach = 10.f;    // Além disso um muro não cerca mais o ouvinte.
constexpr float yardStep = .5f, yardJump = 2.f; // Quanto ele anda até medir de novo, e até medir tudo de uma vez.
constexpr float yardDrop = .7f;      // Dos olhos ao meio do corpo: um muro baixo também devolve os passos.
constexpr int yardBudget = 8;        // Raios por quadro.
constexpr float touching = .1f;      // Folga entre um corpo e o apoio.
constexpr vec3 listener{.3f,.5f,.6f}; // O próprio ouvinte absorve, em m².
constexpr Acoustics::Reverb openAir{{.35f,.30f,.20f},.3545f}; // Só voltam o chão e as fachadas ao longe.
constexpr const vec3& absorption(SoundMaterialId m) { return soundMaterials[size_t(m)].absorption; }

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
// Fração de `delta` em que a linha entra na caixa; 1 ou mais se não a cruza.
float entry(vec3 from, vec3 delta, vec3 half) {
    float enter = 0, leave = 1;
    for (int i = 0; i < 3; ++i) {
        if (std::abs(delta[i]) < 1e-6f) {
            if (std::abs(from[i]) >= half[i]) return 1;
        } else {
            const float t = (-half[i]-from[i])/delta[i], u = (half[i]-from[i])/delta[i];
            enter = std::max(enter,std::min(t,u));
            leave = std::min(leave,std::max(t,u));
            if (enter >= leave) return 1;
        }
    }
    return enter;
}
bool meets(vec3 from, vec3 delta, vec3 half) { return entry(from,delta,half) < 1; }
// Nível de um lugar pela absorção total em m² e pela média.
float strength(float absorbed, float mean) {
    return std::sqrt(16*std::numbers::pi_v<float>*(1-mean)/absorbed);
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

Acoustics::Acoustics(const Room& r) : room(r), spaces(r.zones.size()) {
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
    track(view);
    survey(view.eye);
    look(view.eye);
}

void Acoustics::track(const View& view) {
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
        else if (i < room.movingEnd()) {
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
    for (size_t i = 0; i < spaces.size() && !changed.empty(); ++i) {
        const auto& z = room.zones[i];
        const vec3 a{z.low.x-outward,z.floor-.5f,z.low.y-outward}, b{z.high.x+outward,z.floor+storey+.3f,z.high.y+outward};
        spaces[i].stale = spaces[i].stale || std::ranges::any_of(changed,[&](const Box& box) {
            return box.low != box.high && glm::all(glm::lessThanEqual(box.low,b)) && glm::all(glm::greaterThanEqual(box.high,a));
        });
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

template<class F> void Acoustics::crossed(vec3 a, vec3 b, F&& hit, bool into) const {
    const vec3 least = glm::min(a,b), most = glm::max(a,b);
    const auto test = [&](size_t list, size_t i) {
        const auto& box = boxes[list][i];
        if (box.low.x > most.x || box.high.x < least.x || box.low.y > most.y || box.high.y < least.y ||
            box.low.z > most.z || box.high.z < least.z) return false;
        const auto& s = solids[list][i];
        const vec3 from = local(s.body,a), to = local(s.body,b), half = halves(s.body);
        return meets(from,to-from,half) && !contains(s.body,a) && (into || !contains(s.body,b)) && hit(s);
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

int Acoustics::place(vec3 p) const {
    // Quem toca o piso pode estar um fio abaixo dele.
    for (const float lift : {0.f,.05f})
        if (const auto* zone = room.zone(p+vec3(0,lift,0))) return int(zone-room.zones.data());
    for (size_t i = 0; i < room.zones.size(); ++i) {
        const auto& z = room.zones[i];
        if (p.y >= z.floor && p.y < z.floor+storey && glm::all(glm::greaterThan(vec2(p.x,p.z),z.low-inward)) &&
            glm::all(glm::lessThan(vec2(p.x,p.z),z.high+inward))) return int(i);
    }
    return outside;
}

void Acoustics::setReverb(int place, float scale) {
    if (!std::isfinite(scale)) return;
    if (place == outside) yard.scale = std::clamp(scale,0.f,2.f);
    else if (size_t(place) < spaces.size()) spaces[size_t(place)].scale = std::clamp(scale,0.f,2.f);
}

// O que sai para fora não volta: é como uma parede que absorve tudo.
void Acoustics::leak(Space& space, int place, float area) const {
    if (place == outside) {
        space.absorbed += area;
        space.surface += area;
        return;
    }
    const auto known = std::ranges::find(space.openings,place,&Opening::place);
    if (known == space.openings.end()) space.openings.push_back({place,area});
    else known->area += area;
}

void Acoustics::begin(int zone) {
    const auto& z = room.zones[size_t(zone)];
    auto& m = measuring;
    m = {.zone = zone,.space = {.scale = spaces[size_t(zone)].scale,.openings = {},.known = true,.stale = false}};
    spaces[size_t(zone)].stale = false;
    auto& space = m.space;
    const auto cover = [&](SoundMaterialId material, float area) {
        space.absorbed += absorption(material)*area;
        space.surface += area;
    };
    const auto flooring = size_t(zone) < room.floorMaterials.size() ? SoundMaterialId(room.floorMaterials[size_t(zone)])
                                                                    : SoundMaterialId::Masonry;
    const vec2 span = z.high-z.low;
    const glm::ivec2 count = glm::max(glm::ivec2(glm::ceil(span/spacing)),1);
    const float tile = span.x*span.y/float(count.x*count.y);
    float heights = 0;
    int roofed = 0;
    for (int k = 0; k < count.x*count.y; ++k) {
        const vec2 p = z.low+span*(vec2(k%count.x,k/count.x)+.5f)/vec2(count);
        float roof = 1e9f;
        bool ground = room.slabs.empty();
        room.slabsAlong(p,p,0,[&](int i) {
            const auto& s = room.slabs[size_t(i)];
            if (glm::any(glm::lessThan(p,s.low)) || glm::any(glm::greaterThan(p,s.high))) return false;
            if (s.bottom > z.floor+storey*.5f) roof = std::min(roof,s.bottom);
            else ground |= s.top > z.floor-.4f;
            return false;
        });
        // Sob o piso, sem cômodo, é a terra.
        const int below = ground ? outside : place({p.x,z.floor-.6f,p.y});
        if (below == outside) cover(flooring,tile);
        else leak(space,below,tile);
        if (roof < z.floor+2*storey || room.slabs.empty()) {
            cover(SoundMaterialId::Masonry,tile);
            heights += std::min(roof-z.floor,storey);
            ++roofed;
        } else leak(space,place({p.x,z.floor+storey+.3f,p.y}),tile);
    }
    m.height = roofed ? heights/float(roofed) : storey;
    space.volume = span.x*span.y*m.height;

    // Quem encosta na borda é parede ou porta e entra na medição dela.
    room.bodiesIn(z.low,z.high,crossing);
    const auto& bodies = solids[2];
    for (const int i : crossing) {
        const bool soft = i == room.floorLayer() && i < int(room.bodies.size()) && !room.removed[size_t(i)];
        if (!soft && size_t(i) >= bodies.size()) continue;
        const auto& b = soft ? room.bodies[size_t(i)] : bodies[size_t(i)].body;
        const auto material = size_t(i) < room.soundMaterials.size() ? SoundMaterialId(room.soundMaterials[size_t(i)])
                                                                    : SoundMaterialId::Masonry;
        const float bottom = std::max(b.bottom,z.floor), top = std::min(b.top,z.floor+m.height);
        if (top <= bottom || glm::any(glm::lessThan(b.center,z.low+.1f)) || glm::any(glm::greaterThan(b.center,z.high-.1f))) continue;
        const float cap = 4*b.half.x*b.half.y;
        if (b.top < z.floor+underfoot) { // Uma camada troca o piso embaixo dele.
            space.absorbed += (absorption(material)-absorption(flooring))*std::min(cap,span.x*span.y);
            continue;
        }
        cover(material,4*(b.half.x+b.half.y)*(top-bottom)+cap);
        space.volume -= cap*(top-bottom);
    }
    space.volume = std::max(space.volume,.25f*span.x*span.y*m.height);
    space.absorbed = glm::max(space.absorbed,vec3(0));

    m.rows = std::max(1,int(std::ceil(m.height/spacing)));
    for (int side = 0; side < 4; ++side) m.columns[size_t(side)] = count[side%2];
}

void Acoustics::wall(int sample) {
    auto& m = measuring;
    const auto& z = room.zones[size_t(m.zone)];
    int side = 0;
    for (; sample >= m.columns[size_t(side)]*m.rows; ++side) sample -= m.columns[size_t(side)]*m.rows;
    const int columns = m.columns[size_t(side)], along = side%2;
    const float length = z.high[along]-z.low[along], sign = side < 2 ? -1.f : 1.f;
    const float height = z.floor+m.height*(float(sample/columns)+.5f)/float(m.rows);
    const auto at = [&](float out) {
        vec2 p;
        p[along] = z.low[along]+length*(float(sample%columns)+.5f)/float(columns);
        p[1-along] = (side < 2 ? z.low : z.high)[1-along]+sign*out;
        return vec3(p.x,height,p.y);
    };
    const vec3 from = at(-inward), to = at(outward);
    const float area = length*m.height/float(columns*m.rows);
    const Solid* first = nullptr;
    float nearest = 1e9f;
    crossed(from,to,[&](const Solid& s) {
        const vec3 a = local(s.body,from);
        const vec3 d = glm::max(glm::abs(a)-halves(s.body),vec3(0));
        if (const float distance = glm::dot(d,d); distance < nearest) nearest = distance, first = &s;
        return false;
    });
    if (first) {
        m.space.absorbed += absorption(first->material)*area;
        m.space.surface += area;
    } else leak(m.space,place(to),area);
}

void Acoustics::survey(vec3 eye) {
    auto& m = measuring;
    const int here = place(eye);
    int budget = surveyBudget;
    // O cômodo da vista não espera: sem medida nenhuma, sai inteiro neste quadro.
    if (here != outside && !spaces[size_t(here)].known) {
        if (m.zone != outside && m.zone != here) spaces[size_t(m.zone)].stale = true;
        begin(here);
        budget = std::numeric_limits<int>::max();
    }
    while (budget > 0) {
        if (m.zone == outside) {
            int next = here != outside && spaces[size_t(here)].stale ? here : outside;
            for (size_t i = 0; i < spaces.size() && next == outside; ++i) {
                const auto& z = room.zones[i];
                if (spaces[i].stale && glm::all(glm::greaterThanEqual(z.low,area().low)) &&
                    glm::all(glm::lessThanEqual(z.high,area().high))) next = int(i);
            }
            if (next == outside) return;
            begin(next);
        }
        int total = 0;
        for (const int columns : m.columns) total += columns*m.rows;
        for (; m.next < total && budget > 0; --budget) wall(m.next++);
        if (m.next < total) return;
        auto& space = spaces[size_t(m.zone)];
        m.space.stale = space.stale;
        m.space.scale = space.scale;
        space = std::move(m.space);
        m.zone = outside;
        budget = std::min(budget,surveyBudget)-surveyBudget/4; // Piso, teto e móveis também custam.
    }
}

void Acoustics::translate(vec3 d) {
    low += d;
    yard.origin += d;
    for (auto& list : boxes) for (auto& b : list) { b.low += d; b.high += d; }
    const vec2 flat(d.x,d.z);
    for (auto& a : areas) { a.low += flat; a.high += flat; }
    for (auto* lists : {&solids, &incoming}) for (auto& list : *lists) for (auto& s : list) s.body.center += flat;
}

// Mantém a medida do ar livre em volta do ouvinte. De dentro de casa, o lado de fora é o campo aberto.
void Acoustics::look(vec3 eye) {
    if (place(eye) != outside) {
        yard.known = false;
        yard.next = 0;
        return;
    }
    const vec3 origin = eye-vec3(0,yardDrop,0);
    const float moved = glm::distance(origin,yard.origin);
    const bool whole = !yard.known || moved > yardJump;
    if (whole || (yard.next == 0 && (moved > yardStep || yard.revision != changes))) {
        yard.origin = origin;
        yard.revision = changes;
        yard.next = 0;
    } else if (yard.next == 0) return;
    const int last = whole ? Yard::rays : std::min(Yard::rays,yard.next+yardBudget);
    while (yard.next < last) cast(yard.next++);
    if (yard.next < Yard::rays) return;
    yard.next = 0;
    yard.known = true;
    enclose();
}

void Acoustics::cast(int ray) {
    // Anéis de mesma altura cobrem partes iguais do céu.
    const float rise = (float(ray/Yard::turns)+.5f)/Yard::rings, flat = std::sqrt(1-rise*rise);
    const float turn = (float(ray%Yard::turns)+.5f)*2*std::numbers::pi_v<float>/Yard::turns;
    const vec3 to = yard.origin+yardReach*vec3(flat*std::cos(turn),rise,flat*std::sin(turn));
    float nearest = 1;
    vec3 kept{};
    crossed(yard.origin,to,[&](const Solid& s) {
        const vec3 from = local(s.body,yard.origin);
        if (const float at = entry(from,local(s.body,to)-from,halves(s.body)); at < nearest) {
            nearest = at;
            kept = 1.f-absorption(s.material);
        }
        return false;
    },true);
    yard.closed[size_t(ray)] = 1-nearest*nearest*nearest*nearest; // Some aos poucos com a distância, sem degrau.
    yard.length[size_t(ray)] = nearest*yardReach;
    yard.kept[size_t(ray)] = kept;
}

// O som só se sustenta entre superfícies opostas: um muro com outro e a cobertura com o chão. O que o chão
// recebe volta para cima; o que não acha o par vai embora.
void Acoustics::enclose() {
    vec3 back{};
    float length = 0, total = 0;
    for (int ray = 0; ray < Yard::rays; ++ray) {
        const int ring = ray/Yard::turns, other = ring*Yard::turns+(ray+Yard::turns/2)%Yard::turns;
        const float rise = (float(ring)+.5f)/Yard::rings;
        const float held = yard.closed[size_t(ray)]*(rise+(1-rise)*yard.closed[size_t(other)]);
        back += held*yard.kept[size_t(ray)];
        length += held*yard.length[size_t(ray)];
        total += held;
    }
    yard.around = openAir;
    if (total < .01f) return;
    back = glm::min(back/float(Yard::rays),vec3(.95f));
    // Do percurso médio entre duas batidas saem o tamanho e a área, como num cômodo de cantos retos.
    const float path = std::max(length/total,.5f), surface = 13.5f*path*path;
    const float held = strength((1-back.y)*surface,1-back.y);
    // O entorno próximo soma em energia ao que volta de longe, e não encurta o que já voltava.
    yard.around.level = std::sqrt(held*held+openAir.level*openAir.level);
    yard.around.seconds = glm::max(openAir.seconds,-.161f*.25f*path/glm::log(glm::max(back,vec3(1e-4f))));
}

Acoustics::Reverb Acoustics::reverb(int place) const {
    if (place == outside || size_t(place) >= spaces.size()) {
        const auto& around = yard.known ? yard.around : openAir;
        return {around.seconds*yard.scale,around.level*std::sqrt(yard.scale)};
    }
    const auto& space = spaces[size_t(place)];
    if (!space.known) return {{.6f,.5f,.4f},1.5f*std::sqrt(space.scale)};
    vec3 absorbed = space.absorbed+listener;
    float surface = space.surface, volume = space.volume;
    for (const auto& [other,area] : space.openings) {
        const auto& next = spaces[size_t(other)];
        if (!next.known) { absorbed += area; surface += area; continue; }
        const vec3 share = area/(area+next.absorbed);
        absorbed += share*next.absorbed;
        surface += share.y*next.surface;
        volume += share.y*next.volume;
    }
    const vec3 mean = glm::clamp(absorbed/surface,vec3(.01f),vec3(.95f));
    // Eyring: cada volta pelo cômodo perde a absorção média.
    const vec3 seconds = -.161f*volume/(surface*glm::log(1.f-mean));
    return {glm::clamp(seconds*space.scale,vec3(0),vec3(4)),strength(absorbed.y,mean.y)*std::sqrt(space.scale)};
}

std::optional<SoundMaterialId> Acoustics::surface(vec3 contact, vec3 up) const {
    // Um corpo fino, como uma folha de porta, está entre o contato e o fundo.
    const vec3 deep = contact-up*.05f;
    const auto away = [&](const Body& b) {
        const vec3 a = local(b,contact), d = local(b,deep), half = halves(b);
        return std::min(glm::length(glm::max(glm::abs(a)-half,vec3(0))),glm::length(glm::max(glm::abs(d)-half,vec3(0))));
    };
    float nearest = touching;
    std::optional<SoundMaterialId> found;
    const auto offer = [&](float distance, SoundMaterialId material) {
        if (distance < nearest) nearest = distance, found = material;
    };
    const vec2 p{contact.x,contact.z};
    room.bodiesNear(p,p,touching,crossing);
    for (const int i : crossing) {
        if (i >= int(room.bodies.size()) || room.removed[size_t(i)]) continue;
        const bool soft = i == room.floorLayer();
        if (!soft && size_t(i) >= solids[2].size()) continue;
        offer(away(soft ? room.bodies[size_t(i)] : solids[2][size_t(i)].body),
              size_t(i) < room.soundMaterials.size() ? SoundMaterialId(room.soundMaterials[size_t(i)]) : SoundMaterialId::Masonry);
    }
    for (const auto& s : solids[1]) if (s.body.top > s.body.bottom) offer(away(s.body),s.material);
    // A laje perde o empate: o que está sobre ela é o que se toca.
    const int at = place(contact);
    const bool standing = up.y > .5f;
    const auto flooring = at != outside && size_t(at) < room.floorMaterials.size() ? SoundMaterialId(room.floorMaterials[size_t(at)])
                                                                                  : SoundMaterialId::Masonry;
    for (const auto& s : solids[0]) offer(away(s.body)+.02f,standing ? flooring : SoundMaterialId::Masonry);
    // Sem lajes no pacote, piso e teto são os do cômodo.
    if (room.slabs.empty() && at != outside && std::abs(up.y) > .5f)
        offer(std::abs(contact.y-room.zones[size_t(at)].floor-(standing ? 0 : storey))+.02f,
              standing ? flooring : SoundMaterialId::Masonry);
    return found;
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
