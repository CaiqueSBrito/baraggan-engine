#include "bounce.hpp"
#include <glm/gtc/constants.hpp>
#include <glm/gtc/packing.hpp>
#include <utility>
#include <cmath>
#include <cstring>
#include <memory>

namespace venn {
namespace {
using glm::vec2, glm::vec3, glm::vec4, glm::ivec3;
constexpr float cell = .25f, reflectance = .5f, far = 1e9f;
constexpr int rays = 64, passes = 3;
constexpr uint32_t sky = ~0u, ground = ~0u - 1, dark = ~0u - 2;

struct Box {
    vec3 center, half;
    vec2 axis;
    bool contains(vec3 p) const {
        p -= center;
        return std::abs(p.y) < half.y && std::abs(p.x*axis.x + p.z*axis.y) < half.x &&
               std::abs(p.z*axis.x - p.x*axis.y) < half.z;
    }
};
Box box(const Body& b) {
    return {{b.center.x,(b.bottom+b.top)*.5f,b.center.y},{b.half.x,(b.top-b.bottom)*.5f,b.half.y},b.axis};
}
struct Contact {
    float distance = far;
    vec3 normal{};
};
// Um raio que nasce dentro da caixa a ignora.
void meet(const Box& b, vec3 o, vec3 d, Contact& best) {
    o -= b.center;
    const vec3 p(o.x*b.axis.x + o.z*b.axis.y,o.y,o.z*b.axis.x - o.x*b.axis.y);
    const vec3 v(d.x*b.axis.x + d.z*b.axis.y,d.y,d.z*b.axis.x - d.x*b.axis.y);
    float in = -far, out = best.distance;
    int side = 0;
    for (int k = 0; k < 3; ++k) {
        if (std::abs(v[k]) < 1e-7f) {
            if (std::abs(p[k]) >= b.half[k]) return;
            continue;
        }
        const float inverse = 1.f / v[k], middle = -p[k]*inverse, reach = b.half[k]*std::abs(inverse);
        if (middle-reach > in) in = middle-reach, side = k;
        out = std::min(out,middle+reach);
        if (in >= out) return;
    }
    if (in < 0) return;
    const float sign = v[side] > 0 ? -1.f : 1.f;
    best.distance = in;
    best.normal = side == 1 ? vec3(0,sign,0) :
                  side == 0 ? sign*vec3(b.axis.x,0,b.axis.y) : sign*vec3(-b.axis.y,0,b.axis.x);
}
struct Hit {
    uint32_t target; // Célula e face que devolvem luz, ou `sky`, `ground` e `dark`.
    float distance;
};
struct Light {
    vec4 day; // O alfa é o céu visível.
    vec3 lamp;
};
struct Glow {
    vec3 day, lamp;
};
float smooth(float low, float high, float x) {
    x = std::clamp((x-low)/(high-low),0.f,1.f);
    return x*x*(3.f-2.f*x);
}
float luminance(vec3 c) { return glm::dot(c,vec3(.2126f,.7152f,.0722f)); }
}

struct Bounce::Solver {
    // Geometria parada: obstáculos por célula e o primeiro contato de cada raio.
    struct House {
        std::vector<Box> boxes;
        std::vector<uint32_t> first;
        std::vector<uint16_t> items;
        std::vector<uint32_t> fill; // Face de onde ler a luz de uma célula dentro de um corpo.
        std::vector<uint8_t> open, sunlit;
        std::vector<Hit> hits;
    };
    ivec3 size;
    vec3 origin;
    std::array<Period,3> periods;
    std::array<vec3,rays> sphere;
    Scene reference;
    std::shared_ptr<const House> original, house;
    // Visibilidade do sol fora da direção pré-calculada, refeita quando a casa ou a direção muda.
    std::shared_ptr<const House> aimedHouse;
    std::array<vec3,3> aim{};
    std::vector<uint8_t> aimed;
    std::vector<Body> bodies;
    std::vector<NavSlab> slabs;
    vec3 daylight{-1};
    std::vector<Light> before, after;
    // O quadro usa os próprios trabalhadores; estes não disputam a vez com ele.
    Workers workers{std::clamp(std::thread::hardware_concurrency()/3u,1u,4u)-1u};

    size_t cells() const { return size_t(size.x)*size.y*size.z; }
    uint32_t index(ivec3 c) const { return uint32_t((c.z*size.y + c.y)*size.x + c.x); }
    ivec3 at(uint32_t i) const { return {int(i)%size.x,int(i)/size.x%size.y,int(i)/(size.x*size.y)}; }
    vec3 middle(ivec3 c) const { return origin + (vec3(c)+.5f)*cell; }
    bool inside(ivec3 c) const {
        return glm::all(glm::greaterThanEqual(c,ivec3(0))) && glm::all(glm::lessThan(c,size));
    }
    static int face(vec3 n) {
        const vec3 a = glm::abs(n);
        const int axis = a.y >= a.x && a.y >= a.z ? 1 : a.x >= a.z ? 0 : 2;
        return 2*axis + (n[axis] < 0);
    }

    Contact trace(const House& h, vec3 o, vec3 d, float limit) const {
        Contact best{.distance = limit};
        const vec3 local = (o-origin)/cell;
        ivec3 c = glm::clamp(ivec3(glm::floor(local)),ivec3(0),size-1), step;
        vec3 next, delta;
        for (int k = 0; k < 3; ++k) {
            step[k] = d[k] > 0 ? 1 : -1;
            delta[k] = std::abs(d[k]) < 1e-7f ? far : cell/std::abs(d[k]);
            next[k] = std::abs(d[k]) < 1e-7f ? far :
                      (d[k] > 0 ? float(c[k]+1)-local[k] : local[k]-float(c[k]))*delta[k];
        }
        for (;;) {
            const uint32_t i = index(c);
            for (uint32_t j = h.first[i]; j < h.first[i+1]; ++j) meet(h.boxes[h.items[j]],o,d,best);
            const int k = next.x < next.y ? (next.x < next.z ? 0 : 2) : (next.y < next.z ? 1 : 2);
            if (best.distance <= next[k]) return best;
            c[k] += step[k];
            if (c[k] < 0 || c[k] >= size[k]) return best;
            next[k] += delta[k];
        }
    }
    Hit land(const House& h, vec3 o, vec3 d, const Contact& contact) const {
        if (contact.distance >= far) return {d.y > 0 ? sky : ground,far};
        const vec3 p = o + d*contact.distance + contact.normal*(.4f*cell);
        const ivec3 c = glm::clamp(ivec3(glm::floor((p-origin)/cell)),ivec3(0),size-1);
        return {h.fill[index(c)*6 + face(contact.normal)],contact.distance};
    }

    std::shared_ptr<const House> build(const std::vector<Body>& solid, const std::vector<NavSlab>& floors) {
        auto h = std::make_shared<House>();
        for (const auto& b : solid) h->boxes.push_back(box(b));
        for (const auto& s : floors) {
            const vec2 p = (s.low+s.high)*.5f, q = (s.high-s.low)*.5f;
            h->boxes.push_back({{p.x,(s.bottom+s.top)*.5f,p.y},{q.x,(s.top-s.bottom)*.5f,q.y},{1,0}});
        }
        const uint32_t count = uint32_t(cells());
        h->first.assign(count+1,0);
        const auto cover = [&](auto&& visit) {
            for (size_t b = 0; b < h->boxes.size(); ++b) {
                const auto& [p,q,a] = h->boxes[b];
                const vec3 reach(std::abs(a.x)*q.x + std::abs(a.y)*q.z,q.y,std::abs(a.y)*q.x + std::abs(a.x)*q.z);
                const ivec3 low = glm::max(ivec3(glm::floor((p-reach-origin)/cell - 1e-3f)),ivec3(0));
                const ivec3 high = glm::min(ivec3(glm::floor((p+reach-origin)/cell + 1e-3f)),size-1);
                for (int z = low.z; z <= high.z; ++z)
                    for (int y = low.y; y <= high.y; ++y)
                        for (int x = low.x; x <= high.x; ++x) visit(index({x,y,z}),uint16_t(b));
            }
        };
        cover([&](uint32_t i, uint16_t) { ++h->first[i+1]; });
        for (uint32_t i = 0; i < count; ++i) h->first[i+1] += h->first[i];
        h->items.resize(h->first.back());
        auto cursor = h->first;
        cover([&](uint32_t i, uint16_t b) { h->items[cursor[i]++] = b; });

        const auto free = [&](vec3 p) {
            const ivec3 c = glm::clamp(ivec3(glm::floor((p-origin)/cell)),ivec3(0),size-1);
            const uint32_t i = index(c);
            for (uint32_t j = h->first[i]; j < h->first[i+1]; ++j)
                if (h->boxes[h->items[j]].contains(p)) return false;
            return true;
        };
        h->open.resize(count);
        for (uint32_t i = 0; i < count; ++i) h->open[i] = free(middle(at(i)));
        // Dentro de um corpo, a face lê a célula livre para onde aponta; as laterais, o lado mais raso.
        h->fill.assign(size_t(count)*6,dark);
        workers.run(count,1024,[&](size_t begin, size_t end) {
            for (uint32_t i = uint32_t(begin); i < end; ++i) {
                const ivec3 c = at(i);
                const auto neighbor = [&](int side, int distance) {
                    ivec3 n = c;
                    n[side/2] += side%2 ? -distance : distance;
                    return inside(n) && h->open[index(n)] ? int(index(n)) : -1;
                };
                int nearest = h->open[i] ? int(i) : -1;
                for (int depth = 1; depth <= 4 && nearest < 0; ++depth)
                    for (int side = 0; side < 6 && nearest < 0; ++side) {
                        vec3 p = middle(c);
                        p[side/2] += (side%2 ? -1.f : 1.f)*float(depth)*cell*.249f;
                        if (free(p)) nearest = neighbor(side,1);
                    }
                for (int side = 0; side < 6; ++side) {
                    int from = h->open[i] ? int(i) : neighbor(side,1);
                    if (from < 0) from = neighbor(side,2);
                    if (from < 0) from = nearest;
                    if (from >= 0) h->fill[size_t(i)*6+side] = uint32_t(from)*6+side;
                }
            }
        });

        h->hits.assign(size_t(count)*rays,{dark,0});
        workers.run(count,128,[&](size_t begin, size_t end) {
            for (uint32_t i = uint32_t(begin); i < end; ++i) {
                if (!h->open[i]) continue;
                const vec3 p = middle(at(i));
                for (int r = 0; r < rays; ++r)
                    h->hits[size_t(i)*rays+r] = land(*h,p,sphere[r],trace(*h,p,sphere[r],far));
            }
        });
        h->sunlit = sunlight(*h,baked());
        return h;
    }
    std::array<vec3,3> baked() const { return {periods[0].toSun,periods[1].toSun,periods[2].toSun}; }
    // Bit k: a célula vê o sol do período k, sem contar o que se move.
    std::vector<uint8_t> sunlight(const House& h, const std::array<vec3,3>& toSun) {
        std::vector<uint8_t> sunlit(cells(),0);
        workers.run(uint32_t(cells()),256,[&](size_t begin, size_t end) {
            for (uint32_t i = uint32_t(begin); i < end; ++i) {
                if (!h.open[i]) continue;
                const vec3 p = middle(at(i));
                for (int k = 0; k < 3; ++k)
                    if (trace(h,p,toSun[k],far).distance >= far) sunlit[i] |= uint8_t(1u << k);
            }
        });
        return sunlit;
    }

    void solve(const House& h, const std::vector<uint8_t>& sunlit, const std::array<vec3,3>& toward,
               const std::vector<Body>& doors, const std::vector<Lamp>& lamps, vec3 weights, std::vector<Light>& out) {
        const size_t count = cells();
        std::vector<Box> leaves;
        for (const auto& b : doors) leaves.push_back(box(b));
        std::vector<Hit> moved;
        if (!leaves.empty()) {
            moved.resize(h.hits.size());
            workers.run(count,256,[&](size_t begin, size_t end) {
                for (size_t i = begin; i < end; ++i) {
                    const vec3 p = middle(at(uint32_t(i)));
                    for (int r = 0; r < rays; ++r) {
                        const Hit& still = h.hits[i*rays+r];
                        Contact contact{.distance = still.distance};
                        if (h.open[i])
                            for (const auto& leaf : leaves) meet(leaf,p,sphere[r],contact);
                        moved[i*rays+r] = contact.distance < still.distance ? land(h,p,sphere[r],contact) : still;
                    }
                }
            });
        }
        const Hit* hits = leaves.empty() ? h.hits.data() : moved.data();
        // A própria luminária não faz sombra em si.
        std::vector<std::vector<uint16_t>> own(lamps.size());
        for (size_t l = 0; l < lamps.size(); ++l)
            for (size_t b = 0; b < h.boxes.size(); ++b)
                if (h.boxes[b].contains(lamps[l].position)) own[l].push_back(uint16_t(b));

        vec3 skylight(0), daylit(0);
        for (int k = 0; k < 3; ++k) {
            skylight += weights[k]*periods[k].sky;
            daylit += weights[k]*std::max(0.f,toward[k].y)*periods[k].sun;
        }
        const vec3 terrain = reflectance*(skylight+daylit);
        std::vector<Light> direct(count*6,Light{vec4(0),vec3(0)});
        workers.run(count,256,[&](size_t begin, size_t end) {
            for (size_t i = begin; i < end; ++i) {
                if (!h.open[i]) continue;
                const vec3 p = middle(at(uint32_t(i)));
                Light* faces = direct.data()+i*6;
                for (int r = 0; r < rays; ++r)
                    if (hits[i*rays+r].target == sky)
                        for (int k = 0; k < 3; ++k)
                            faces[2*k+(sphere[r][k] < 0)].day.a += std::abs(sphere[r][k])*(4.f/rays);
                for (int f = 0; f < 6; ++f) faces[f].day += vec4(skylight*faces[f].day.a,0);
                for (int k = 0; k < 3; ++k) {
                    if (!(sunlit[i] & 1u << k) || weights[k] <= 0) continue;
                    const vec3 toSun = toward[k];
                    Contact contact;
                    for (const auto& leaf : leaves) meet(leaf,p,toSun,contact);
                    if (contact.distance < far) continue;
                    for (int a = 0; a < 3; ++a)
                        faces[2*a+(toSun[a] < 0)].day += vec4(std::abs(toSun[a])*weights[k]*periods[k].sun,0);
                }
                for (size_t l = 0; l < lamps.size(); ++l) {
                    const auto& lamp = lamps[l];
                    const vec3 toLamp = lamp.position-p;
                    const float r2 = glm::dot(toLamp,toLamp), reach = lamp.color.w*lamp.color.w;
                    if (lamp.power <= 0 || r2 >= reach || r2 < 1e-6f) continue;
                    const float distance = std::sqrt(r2);
                    const vec3 d = toLamp/distance;
                    float power = lamp.power * smooth(lamp.cone.w,glm::mix(lamp.cone.w,1.f,.25f),-glm::dot(d,vec3(lamp.cone)));
                    power *= lamp.dome ? (.32f + .68f*smooth(.32f,.78f,std::abs(d.y)))/(.07f+r2)
                                       : (1.f - smooth(reach*(25.f/49.f),reach,r2))/(.16f+r2);
                    if (power <= 0) continue;
                    if (distance > lamp.radius) {
                        const float limit = distance-lamp.radius;
                        Contact contact{.distance = limit};
                        for (const auto& leaf : leaves) meet(leaf,p,d,contact);
                        if (contact.distance < limit || blocked(h,p,d,limit,own[l])) continue;
                    }
                    for (int a = 0; a < 3; ++a)
                        faces[2*a+(d[a] < 0)].lamp += std::abs(d[a])*power*vec3(lamp.color);
                }
            }
        });

        std::vector<Glow> glow(count*6), next(count*6);
        const auto shine = [&](size_t i) { return Glow{reflectance*vec3(direct[i].day),reflectance*direct[i].lamp}; };
        for (size_t i = 0; i < glow.size(); ++i) glow[i] = shine(i);
        out.resize(count*6);
        for (int pass = 0; pass < passes; ++pass) {
            workers.run(count,256,[&](size_t begin, size_t end) {
                for (size_t i = begin; i < end; ++i) {
                    if (!h.open[i]) continue;
                    std::array<Glow,6> sum{};
                    for (int r = 0; r < rays; ++r) {
                        const uint32_t target = hits[i*rays+r].target;
                        if (target == sky || target == dark) continue;
                        const Glow from = target == ground ? Glow{terrain,vec3(0)} : glow[target];
                        for (int a = 0; a < 3; ++a) {
                            const float weight = std::abs(sphere[r][a])*(4.f/rays);
                            auto& to = sum[2*a+(sphere[r][a] < 0)];
                            to.day += weight*from.day;
                            to.lamp += weight*from.lamp;
                        }
                    }
                    for (int f = 0; f < 6; ++f) {
                        const size_t k = i*6+f;
                        const Glow own = shine(k);
                        next[k] = {own.day + reflectance*sum[f].day,own.lamp + reflectance*sum[f].lamp};
                        out[k] = {vec4(sum[f].day,direct[k].day.a),sum[f].lamp};
                    }
                }
            });
            std::swap(glow,next);
        }
    }
    bool blocked(const House& h, vec3 o, vec3 d, float limit, const std::vector<uint16_t>& own) const {
        if (own.empty()) return trace(h,o,d,limit).distance < limit;
        // Atravessa só os corpos da luminária e segue até a fonte.
        for (float start = 0; start < limit;) {
            const vec3 p = o+d*start;
            const float hit = start + trace(h,p,d,limit-start).distance;
            if (hit >= limit) return false;
            const vec3 surface = o+d*(hit+1e-3f);
            if (std::ranges::none_of(own,[&](uint16_t b) { return h.boxes[b].contains(surface); })) return true;
            start = hit+2e-3f;
        }
        return false;
    }

    Field calculate(const Scene& scene) {
        const auto same = [](const std::vector<Body>& a, const std::vector<Body>& b) {
            return a.size() == b.size() && std::memcmp(a.data(),b.data(),a.size()*sizeof(Body)) == 0;
        };
        if (!original) original = build(reference.bodies,reference.slabs);
        if (same(scene.bodies,reference.bodies) && scene.slabs == reference.slabs) house = original;
        else if (!house || !same(scene.bodies,bodies) || scene.slabs != slabs) house = build(scene.bodies,scene.slabs);
        bodies = scene.bodies;
        slabs = scene.slabs;
        const auto source = baked(), now = scene.toSun.value_or(source);
        if (scene.daylight != daylight) {
            daylight = scene.daylight;
            solve(*original,original->sunlit,source,reference.leaves,reference.lamps,daylight,before);
        }
        if (now != source && (aimedHouse != house || aim != now)) {
            aimed = sunlight(*house,now);
            aimedHouse = house;
            aim = now;
        }
        solve(*house,now != source ? aimed : house->sunlit,now,scene.leaves,scene.lamps,daylight,after);

        Field field;
        vec3 skylight(0);
        for (int k = 0; k < 3; ++k) skylight += daylight[k]*periods[k].sky;
        field.floor = {.006f*luminance(skylight),.004f};
        const size_t count = cells();
        field.texels.resize(count*slices);
        workers.run(count,1024,[&](size_t begin, size_t end) {
            constexpr float seen = .01f;
            for (size_t i = begin; i < end; ++i)
                for (int f = 0; f < 6; ++f) {
                    const uint32_t a = original->fill[i*6+f], b = house->fill[i*6+f];
                    vec4 day(1), lamp(1);
                    if (a != dark && b != dark) {
                        const auto &old = before[a], &now = after[b];
                        day = vec4((vec3(now.day)+field.floor.x)/(vec3(old.day)+field.floor.x),
                                   (now.day.a+seen)/(old.day.a+seen));
                        lamp = vec4((now.lamp+field.floor.y)/(old.lamp+field.floor.y),1);
                    }
                    field.texels[f*count+i] = glm::packHalf4x16(day);
                    field.texels[(6+f)*count+i] = glm::packHalf4x16(lamp);
                }
        });
        return field;
    }
};

Bounce::Bounce(glm::uvec3 grid, vec3 origin, const std::array<Period,3>& periods, Scene reference)
    : solver(std::make_unique<Solver>()) {
    solver->size = ivec3(grid);
    solver->origin = origin;
    solver->periods = periods;
    solver->reference = std::move(reference);
    for (int i = 0; i < rays; ++i) {
        const float y = (2.f*float(i)+1.f)/rays - 1.f, r = std::sqrt(1.f-y*y), a = float(i)*2.39996323f;
        solver->sphere[i] = {r*std::cos(a),y,r*std::sin(a)};
    }
    thread = std::jthread([this] {
        std::unique_lock lock(mutex);
        for (;;) {
            changed.wait(lock,[&] { return stopping || pending; });
            if (stopping) return;
            const Scene scene = std::move(*pending);
            pending.reset();
            busy = true;
            lock.unlock();
            auto field = solver->calculate(scene);
            lock.lock();
            ready = std::move(field);
            busy = false;
            changed.notify_all();
        }
    });
}
Bounce::~Bounce() {
    {
        std::scoped_lock lock(mutex);
        stopping = true;
    }
    changed.notify_all();
}
void Bounce::request(Scene scene) {
    {
        std::scoped_lock lock(mutex);
        pending = std::move(scene);
    }
    changed.notify_all();
}
std::optional<Bounce::Field> Bounce::take() {
    std::scoped_lock lock(mutex);
    return std::exchange(ready,std::nullopt);
}
void Bounce::wait() {
    std::unique_lock lock(mutex);
    changed.wait(lock,[&] { return !busy && !pending; });
}
}
