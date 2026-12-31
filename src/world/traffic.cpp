#include "traffic.hpp"

#include <nlohmann/json.hpp>
#include <glm/geometric.hpp>
#include <glm/gtc/quaternion.hpp>
#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

namespace venn {
namespace {
using Json = nlohmann::json;
using vec2 = glm::vec2;
using vec3 = glm::vec3;

constexpr float inf = std::numeric_limits<float>::infinity(), pi = std::numbers::pi_v<float>;
constexpr float laneWidth = 2.3f;      // Vão livre que uma faixa pede.
constexpr float widest = .95f;         // Meia largura que as curvas reservam.
constexpr float lift = -.045f;         // A pista fica um degrau abaixo da calçada.
constexpr float accel = 1.6f, comfort = 2.2f, panic = 7.f, headway = 1.2f, distanceKept = 2.f;
constexpr float sight = 32.f;          // Até onde o motorista olha, em metros.
constexpr float stripes = 1.6f;        // Da linha da travessia ao começo da pintura.
constexpr float ask = 22.f;            // Distância do cruzamento em que o carro pede a vez.
constexpr float patience = 12.f;       // Tempo cedendo a quem só espera na calçada.
constexpr float farAway = 25.f, unseenSlack = 6.f, gapToEnter = 12.f;
// Frota ambiente: faixa de folga entre entrada e saída para não reciclar na divisa.
constexpr float populateReach = 260.f, retireReach = 320.f;

uint64_t mix(uint64_t x) {
    x += 0x9e3779b97f4a7c15ull;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
    return x ^ (x >> 31);
}

float turnOf(float a) { return std::remainder(a, 2 * pi); }
vec2 dirOf(float yaw) { return {std::sin(yaw), std::cos(yaw)}; }
float yawOf(vec2 d) { return std::atan2(d.x, d.y); }
vec2 rightOf(vec2 d) { return {-d.y, d.x}; }
float cross(vec2 a, vec2 b) { return a.x * b.y - a.y * b.x; }

float segDistance(vec2 p, vec2 a, vec2 b) {
    const vec2 ab = b - a;
    const float l2 = glm::dot(ab, ab);
    return glm::distance(p, a + ab * (l2 > 0 ? std::clamp(glm::dot(p - a, ab) / l2, 0.f, 1.f) : 0.f));
}

// Fração de p–q em que ele cruza a–b, ou infinito.
float crossing(vec2 p, vec2 q, vec2 a, vec2 b) {
    const vec2 r = q - p, s = b - a;
    const float den = cross(r, s);
    if (std::abs(den) < 1e-6f) return inf;
    const float t = cross(a - p, s) / den, u = cross(a - p, r) / den;
    return t >= 0 && t <= 1 && u >= 0 && u <= 1 ? t : inf;
}

// Retângulo no chão: centro, frente e meias medidas (ao longo, de lado).
struct Box { vec2 c, d, half; };

float boxDistance(const Box& b, vec2 p) {
    const vec2 local{std::abs(glm::dot(p - b.c, b.d)), std::abs(cross(b.d, p - b.c))};
    return glm::length(glm::max(local - b.half, vec2(0)));
}

bool overlap(const Box& a, const Box& b, float slack) {
    const vec2 away = b.c - a.c;
    for (const vec2 axis : {a.d, rightOf(a.d), b.d, rightOf(b.d)}) {
        const auto reach = [&](const Box& x) {
            return x.half.x * std::abs(glm::dot(axis, x.d)) + x.half.y * std::abs(glm::dot(axis, rightOf(x.d)));
        };
        if (std::abs(glm::dot(away, axis)) >= reach(a) + reach(b) + slack) return false;
    }
    return true;
}

// Trecho da rede: faixa de uma via entre dois cruzamentos ou curva dentro de um deles.
struct Piece {
    int way = -1, dir = 0;          // Só nas faixas.
    int from = -1, to = -1;         // Cruzamentos nas pontas da faixa.
    int node = -1, in = -1, out = -1; // Só nas curvas.
    uint32_t first = 0, count = 0;
    float length = 0, limit = inf;
    float hold = 0;                 // Da faixa: onde o para-choque espera a vez, antes da travessia de pedestres.
    std::vector<int> next;
};

// Um carro na rede: `s` é onde está o eixo traseiro, em metros desde o começo de `at[0]`.
struct Unit {
    int at[3] = {-1, -1, -1};
    float s = 0, v = 0, still = 0, yielding = 0, arrival = inf;
    int turn = -1; // Cruzamento que é dele agora.
};

struct Frame { vec2 p, t; };

// Componentes em que se vai de qualquer faixa a qualquer outra, mesmo em bairros sem ligação viária.
struct Loop {
    const std::vector<Piece>& pieces;
    const std::vector<uint8_t>& on;
    std::vector<int> index, low, comp, stack;
    std::vector<uint8_t> open;
    std::vector<float> size;
    int counter = 0;

    Loop(const std::vector<Piece>& p, const std::vector<uint8_t>& o)
        : pieces(p), on(o), index(p.size(), -1), low(p.size()), comp(p.size(), -1), open(p.size()) {
        for (size_t i = 0; i < p.size(); ++i)
            if (on[i] && index[i] < 0) visit(int(i));
    }
    void visit(int v) {
        index[v] = low[v] = counter++;
        stack.push_back(v);
        open[v] = 1;
        for (const int w : pieces[v].next) {
            if (!on[w]) continue;
            if (index[w] < 0) visit(w);
            if (open[w]) low[v] = std::min(low[v], low[w]);
        }
        if (low[v] != index[v]) return;
        float total = 0;
        int members = 0, w;
        do {
            w = stack.back();
            stack.pop_back();
            open[w] = 0;
            comp[w] = int(size.size());
            ++members;
            if (pieces[w].node < 0) total += pieces[w].length;
        } while (w != v);
        size.push_back(members > 1 ? total : 0.f);
    }
    float score() const {
        float total = 0;
        for (float length : size) total += length;
        return total;
    }
};

Json pair(vec2 v) { return Json::array({v.x, v.y}); }
vec2 pair(const Json& j) { return {j.at(0).get<float>(), j.at(1).get<float>()}; }
} // namespace

struct Traffic::Impl {
    const City& city;
    std::vector<Piece> pieces;
    std::vector<vec2> points;
    std::vector<float> arc;    // Distância de cada ponto ao começo do trecho dele.
    std::vector<int> lanes;    // Trechos em que um carro pode surgir.
    struct Entry { int lane; float cumulative; };
    std::vector<Entry> nearby;
    std::vector<int> owner;    // Por cruzamento: o carro que o ocupa, ou -1.

    std::vector<Car> cars, before;
    std::vector<Unit> units;
    uint64_t counter = 0;
    float now = 0, wait = 0;
    bool seeded = false;

    explicit Impl(const City& c) : city(c), owner(c.nodes.size(), -1), cars(c.vehicles.size()), before(cars), units(cars.size()) {}

    float uniform() { return float(mix(uint64_t(city.seed) ^ mix(counter++)) >> 40) * (1.f / 16777216.f); }

    // ---- Rede

    int add(Piece piece, const std::vector<vec2>& line) {
        piece.first = uint32_t(points.size());
        piece.count = uint32_t(line.size());
        float at = 0;
        for (size_t i = 0; i < line.size(); ++i) {
            if (i) at += glm::distance(line[i-1], line[i]);
            points.push_back(line[i]);
            arc.push_back(at);
        }
        piece.length = at;
        // A curva mais fechada dita a velocidade, por aceleração lateral.
        for (size_t i = 1; i + 1 < line.size(); ++i) {
            const vec2 a = line[i] - line[i-1], b = line[i+1] - line[i];
            const float bend = std::abs(std::atan2(cross(a, b), glm::dot(a, b)));
            if (bend > 1e-3f) piece.limit = std::min(piece.limit, std::sqrt(2.f * .5f * (glm::length(a) + glm::length(b)) / bend));
        }
        pieces.push_back(std::move(piece));
        return int(pieces.size()) - 1;
    }

    void build(const RoomGeometry& room) {
        struct Cut { float s, reach; int node; };
        std::vector<std::vector<Cut>> cuts(city.ways.size());
        for (int n = 0; n < int(city.nodes.size()); ++n) {
            const auto& node = city.nodes[n];
            if (node.ways.size() < 2) continue;
            for (const int w : node.ways) {
                const auto& way = city.ways[w];
                float best = inf, s = 0, reach = 0;
                for (size_t i = 0; i + 1 < way.line.size(); ++i) {
                    const vec2 a = way.line[i], ab = way.line[i+1] - a;
                    const float t = std::clamp(glm::dot(node.p - a, ab) / glm::dot(ab, ab), 0.f, 1.f);
                    const float d = glm::distance(node.p, a + ab * t);
                    if (d < best) best = d, s = way.at[i] + t * glm::length(ab);
                }
                for (const int other : node.ways)
                    if (other != w) reach = std::max(reach, city.ways[other].width / 2 + city.ways[other].sidewalk + 1);
                cuts[w].push_back({s, reach, n});
            }
        }
        std::vector<uint8_t> single(city.ways.size()); // Vias de uma faixa só, sem mão escolhida.
        for (int w = 0; w < int(city.ways.size()); ++w) {
            const auto& way = city.ways[w];
            auto& marks = cuts[w];
            std::ranges::sort(marks, {}, &Cut::s);
            if (way.cars <= 0 || marks.size() < 2) continue;
            std::vector<Body> near;
            for (size_t i = 0; i + 1 < way.line.size(); ++i)
                room.bodiesAlong(way.line[i], way.line[i+1], way.width / 2, [&](int b) {
                    const auto& body = room.bodies[b];
                    if (b >= room.movingEnd() && room.collides(b) && body.top > .15f && body.bottom < 2.5f) near.push_back(body);
                    return false;
                });
            // Livre de ponta a ponta: a faixa não muda de lugar ao longo da via.
            constexpr float step = .1f;
            const int bins = int(way.width / step);
            std::vector<uint8_t> free(bins, 1);
            for (int k = 0; k < bins; ++k)
                if (way.median > 0 && std::abs((k + .5f) * step - way.width / 2) < way.median / 2) free[k] = 0;
            for (size_t i = 0; i + 1 < marks.size(); ++i)
                for (float s = marks[i].s + marks[i].reach; s < marks[i+1].s - marks[i+1].reach; s += .5f) {
                    const vec2 c = way.point(s), side = rightOf(way.heading(s));
                    for (int k = 0; k < bins; ++k) if (free[k]) {
                        const vec2 p = c + side * ((k + .5f) * step - way.width / 2);
                        if (std::ranges::any_of(near, [&](const Body& b) { return boxDistance({b.center, b.axis, b.half}, p) < .05f; }))
                            free[k] = 0;
                    }
                }
            // Maior vão entre `lo` e `hi`, em metros a partir da linha central; positivo é a direita de quem segue `line`.
            const auto widestRun = [&](int lo, int hi) {
                vec2 best(0);
                for (int k = lo; k < hi;) {
                    int e = k;
                    while (e < hi && free[e]) ++e;
                    if ((e - k) * step > best.y - best.x) best = vec2(k, e) * step - way.width / 2;
                    k = e + 1;
                }
                return best;
            };
            const auto lay = [&](float t, int dir) {
                for (size_t i = 0; i + 1 < marks.size(); ++i) {
                    const float a = marks[i].s + marks[i].reach, b = marks[i+1].s - marks[i+1].reach;
                    if (b - a < 7) continue;
                    std::vector<vec2> line;
                    const int count = std::max(1, int((b - a) / 2));
                    for (int k = 0; k <= count; ++k) {
                        const float s = a + (b - a) * float(k) / float(count);
                        const vec2 h = glm::normalize(way.heading(s - .5f) + way.heading(s + .5f));
                        line.push_back(way.point(s) + rightOf(h) * t);
                    }
                    if (dir < 0) std::ranges::reverse(line);
                    Piece lane;
                    lane.way = w;
                    lane.dir = dir;
                    lane.from = marks[dir > 0 ? i : i+1].node;
                    lane.to = marks[dir > 0 ? i+1 : i].node;
                    Piece& laid = pieces[add(std::move(lane), line)];
                    laid.hold = laid.length - .3f;
                    const vec2 end = line.back(), d = glm::normalize(end - line[line.size()-2]);
                    for (const auto& c : city.crossings) {
                        const float back = glm::dot(end - c.p, d);
                        if (c.way == w && back > -stripes && back < 8 && glm::distance(end, c.p) < 8 + way.width)
                            laid.hold = std::min(laid.hold, laid.length - back - stripes);
                    }
                }
            };
            const bool forward = way.flow != City::Flow::Backward, backward = way.flow != City::Flow::Forward;
            const auto middle = [](vec2 run) { return (run.x + run.y) / 2; };
            if (way.median > 0) {
                const vec2 left = widestRun(0, bins / 2), right = widestRun(bins / 2, bins);
                if (forward && right.y - right.x >= laneWidth) lay(middle(right), 1);
                if (backward && left.y - left.x >= laneWidth) lay(middle(left), -1);
                continue;
            }
            const vec2 run = widestRun(0, bins);
            const float room = run.y - run.x;
            if (room >= 2 * laneWidth && forward && backward) {
                lay(run.x + .75f * room, 1);
                lay(run.x + .25f * room, -1);
            } else if (room >= laneWidth) {
                if (forward) lay(middle(run), 1);
                if (backward) lay(middle(run), -1);
                single[w] = forward && backward;
            }
        }
        bends(room);
        choose(single);
    }

    // Liga o fim de cada faixa ao começo das que saem do mesmo cruzamento.
    void bends(const RoomGeometry& room) {
        const int count = int(pieces.size());
        for (int i = 0; i < count; ++i)
            for (int j = 0; j < count; ++j) {
                if (pieces[i].to != pieces[j].from || (pieces[i].way == pieces[j].way && pieces[i].dir != pieces[j].dir)) continue;
                const auto end = [&](int piece, bool last) -> Frame {
                    const uint32_t a = pieces[piece].first, b = a + pieces[piece].count - 1;
                    return last ? Frame{points[b], glm::normalize(points[b] - points[b-1])}
                                : Frame{points[a], glm::normalize(points[a+1] - points[a])};
                };
                const auto [p, d] = end(i, true);
                const auto [q, e] = end(j, false);
                vec2 c0 = p + d * glm::distance(p, q) / 3.f, c1 = q - e * glm::distance(p, q) / 3.f;
                if (const float den = cross(d, e); std::abs(den) > .2f) {
                    const float u = cross(q - p, e) / den, v = cross(q - p, d) / den;
                    // A volta à direita abre um pouco: o meio do carro não sobe na esquina.
                    const float wide = den > 0 ? 1.15f : .8f;
                    // Os controles perto do encontro das duas retas afastam a roda de trás da guia.
                    if (u > .5f && v < -.5f) c0 = p + d * u * wide, c1 = q + e * v * wide;
                } else if (glm::dot(d, e) < 0) continue;
                std::vector<vec2> line;
                const int steps = std::max(4, int(glm::distance(p, q) / .4f));
                bool clear = true;
                for (int k = 0; k <= steps && clear; ++k) {
                    const float t = float(k) / float(steps), r = 1 - t;
                    const vec2 x = r*r*r*p + 3*r*r*t*c0 + 3*r*t*t*c1 + t*t*t*q;
                    line.push_back(x);
                    clear = !room.bodiesAlong(x, x, widest, [&](int b) {
                        const auto& body = room.bodies[b];
                        return b >= room.movingEnd() && room.collides(b) && body.top > .15f && body.bottom < 2.5f &&
                               boxDistance({body.center, body.axis, body.half}, x) < widest;
                    });
                }
                if (!clear) continue;
                Piece bend;
                bend.node = pieces[i].to;
                bend.in = i;
                bend.out = j;
                const int id = add(std::move(bend), line);
                if (pieces[id].limit < 1e3f) pieces[id].limit = std::min(pieces[id].limit, 5.f);
                pieces[id].next = {j};
                pieces[i].next.push_back(id);
            }
    }

    // Dá mão às vias de uma faixa só para aproveitar os circuitos fechados de todos os bairros.
    void choose(const std::vector<uint8_t>& single) {
        std::vector<int> ways, dir(city.ways.size());
        for (int w = 0; w < int(single.size()); ++w) if (single[w]) ways.push_back(w), dir[w] = 1;
        std::vector<uint8_t> on(pieces.size());
        const auto score = [&] {
            const auto allowed = [&](const Piece& p) { return !single[p.way] || p.dir == dir[p.way]; };
            for (size_t i = 0; i < pieces.size(); ++i)
                on[i] = pieces[i].node < 0 ? allowed(pieces[i]) : allowed(pieces[pieces[i].in]) && allowed(pieces[pieces[i].out]);
            return Loop(pieces, on).score();
        };
        float best = score();
        if (ways.size() <= 10) {
            uint32_t chosen = 0;
            const auto put = [&](uint32_t set) { for (size_t k = 0; k < ways.size(); ++k) dir[ways[k]] = set >> k & 1 ? -1 : 1; };
            for (uint32_t set = 1; set < 1u << ways.size(); ++set) {
                put(set);
                if (const float value = score(); value > best) best = value, chosen = set;
            }
            put(chosen);
        } else for (bool better = true; better;) {
            better = false;
            for (const int w : ways) {
                dir[w] = -dir[w];
                if (const float value = score(); value > best) best = value, better = true;
                else dir[w] = -dir[w];
            }
        }
        score();
        const Loop loop(pieces, on);
        if (loop.score() <= 0) return;
        for (int i = 0; i < int(pieces.size()); ++i) {
            const int component = loop.comp[i];
            if (component < 0 || !loop.size[component]) continue;
            auto& piece = pieces[i];
            std::erase_if(piece.next, [&](int n) { return loop.comp[n] != component; });
            if (piece.node < 0) lanes.push_back(i);
        }
    }

    // ---- Leitura

    Frame frame(int piece, float x) const {
        const auto& p = pieces[piece];
        const auto lo = arc.begin() + p.first;
        const auto k = std::clamp<ptrdiff_t>(std::upper_bound(lo, lo + p.count, x) - lo - 1, 0, ptrdiff_t(p.count) - 2);
        const vec2 a = points[p.first + k], b = points[p.first + k + 1], t = glm::normalize(b - a);
        return {a + t * (x - lo[k]), t};
    }
    Frame along(const Unit& u, float x) const {
        int k = 0;
        while (k < 2 && x >= pieces[u.at[k]].length) x -= pieces[u.at[k++]].length;
        return frame(u.at[k], x);
    }
    float axles(int i) const { return city.vehicles[i].front - city.vehicles[i].rear; }
    // Do eixo traseiro ao para-choque da frente e ao de trás.
    float nose(int i) const { return city.vehicles[i].half.z - city.vehicles[i].rear; }
    float tail(int i) const { return city.vehicles[i].half.z + city.vehicles[i].rear; }
    void settle(int i, const Unit& u, Car& car) const {
        const Frame rear = along(u, u.s), front = along(u, u.s + axles(i));
        const vec2 d = glm::normalize(front.p - rear.p);
        car.yaw = yawOf(d);
        car.p = rear.p - d * city.vehicles[i].rear;
        car.steer = turnOf(yawOf(front.t) - car.yaw);
        car.speed = u.v;
        car.velocity = d * u.v;
        car.way = pieces[u.at[0]].node < 0 ? pieces[u.at[0]].way : pieces[pieces[u.at[0]].out].way;
    }
    Box box(int i, const Car& car) const { return {car.p, dirOf(car.yaw), {city.vehicles[i].half.z, city.vehicles[i].half.x}}; }

    int pick(int piece) {
        const auto& next = pieces[piece].next;
        if (next.size() == 1) return next.front();
        float total = 0;
        const auto weight = [&](int n) { return city.ways[pieces[pieces[n].out].way].cars; };
        for (const int n : next) total += weight(n);
        float r = uniform() * total;
        for (const int n : next) if ((r -= weight(n)) < 0) return n;
        return next.back();
    }

    // ---- Passo

    // Distância livre até o carro `lead` mais próximo que ocupa o caminho, e a velocidade dele ao longo do caminho.
    void lead(int i, std::span<const Frame> path, float& gap, float& speed) const {
        const Box mine = box(i, cars[i]);
        for (int j = 0; j < int(cars.size()); ++j) {
            if (j == i || !cars[j].active) continue;
            const Box other = box(j, cars[j]);
            const vec2 away = other.c - mine.c;
            if (glm::length(away) > sight + 6 || glm::dot(away, mine.d) < -2) continue;
            for (size_t k = 0; k < path.size() && float(k) < gap; ++k)
                if (boxDistance(other, path[k].p) < mine.half.y + .12f) {
                    gap = std::max(0.f, float(k) - .5f);
                    speed = std::max(0.f, glm::dot(cars[j].velocity, path[k].t));
                    break;
                }
        }
    }

    static float follow(float v, float wanted, float gap, float speed) {
        const float kept = distanceKept + std::max(0.f, v * headway + v * (v - speed) / (2 * std::sqrt(accel * comfort)));
        const float ratio = v / std::max(wanted, .5f), near = kept / std::max(gap, .1f);
        return std::clamp(accel * (1 - ratio * ratio * ratio * ratio - near * near), -panic, accel);
    }

    void drive(int i, float dt, std::span<const Mover> movers, std::span<const Crosswalk> walks) {
        auto& u = units[i];
        auto& car = cars[i];
        const auto& kind = city.vehicles[i];
        const float bumper = u.s + nose(i);
        std::array<Frame, size_t(sight) + 1> path;
        const float end = pieces[u.at[0]].length + pieces[u.at[1]].length + pieces[u.at[2]].length;
        size_t count = 0;
        while (count < path.size() && bumper + float(count) < end) path[count] = along(u, bumper + float(count)), ++count;
        const std::span<const Frame> ahead(path.data(), count);

        // Velocidade que as curvas à frente deixam.
        float wanted = kind.cruise, start = 0;
        for (const int piece : u.at) {
            if (start - bumper > sight) break;
            wanted = std::min(wanted, std::sqrt(pieces[piece].limit * pieces[piece].limit + 3 * std::max(0.f, start - bumper)));
            start += pieces[piece].length;
        }
        float gap = inf, speed = 0;
        lead(i, ahead, gap, speed);
        float a = follow(u.v, wanted, gap, speed);
        const auto stop = [&](float at) { a = std::min(a, follow(u.v, wanted, std::max(0.f, at) + distanceKept - .2f, 0)); };

        // Sem a vez, para antes do cruzamento.
        const auto& here = pieces[u.at[0]];
        if (here.node < 0) {
            const float left = here.length - bumper;
            if (left < ask && u.arrival == inf) u.arrival = now;
            const float line = bumper < here.hold + .5f ? here.hold - bumper : left - .3f;
            if (u.turn < 0 && line < sight) stop(line);
        }
        bool ceding = false;
        for (const auto& walk : walks) {
            if (!walk.waiting && !walk.crossing) continue;
            if (glm::distance((walk.a + walk.b) * .5f, car.p) > sight + 6) continue;
            for (size_t k = 0; k + 1 < count; ++k) {
                const float t = crossing(path[k].p, path[k+1].p, walk.a, walk.b);
                if (t == inf) continue;
                const float left = float(k) + t - stripes;
                if (left < -.6f) break; // Já está sobre a faixa: sai dela.
                if (walk.crossing || (u.yielding < patience && u.v * u.v < 6 * std::max(left, .05f))) {
                    stop(left);
                    ceding |= left < 4;
                }
                break;
            }
        }
        for (const auto& mover : movers) {
            if (glm::distance(mover.p, car.p) > sight + 4) continue;
            // Quem está parado junto da guia não segura a fila.
            const float berth = .1f + std::min(.25f, .5f * glm::length(mover.velocity));
            for (size_t k = 0; k + 1 < count; ++k)
                if (segDistance(mover.p, path[k].p, path[k+1].p) < kind.half.x + mover.radius + berth) {
                    stop(float(k) - 1 - mover.radius);
                    ceding |= k < 6;
                    break;
                }
        }
        float v = std::max(0.f, u.v + a * dt);
        if (v < .05f && a < .2f) v = 0;
        Unit next = u;
        next.v = v;
        next.s += v * dt;
        while (next.s >= pieces[next.at[0]].length) {
            next.s -= pieces[next.at[0]].length;
            next.at[0] = next.at[1];
            next.at[1] = next.at[2];
            next.at[2] = -1;
        }
        // O caminho seguinte só é sorteado quando faz falta; `along` nunca passa de três trechos.
        if (next.at[2] < 0) next.at[2] = pick(next.at[1]);
        if (next.at[0] != u.at[0]) next.arrival = inf;
        Car moved = car;
        settle(i, next, moved);
        if (v > 0 && blocked(i, moved, movers)) {
            next = u;
            next.v = v = 0;
            settle(i, next, moved);
        }
        moved.spin = turnOf(car.spin + v * dt / kind.radius);
        moved.braking = a < -.5f || v < .1f;
        next.yielding = ceding && v < .5f ? u.yielding + dt : v > 2 ? 0 : u.yielding;
        next.still = v < .1f && !ceding ? u.still + dt : 0;
        u = next;
        car = moved;
        // A traseira saiu da curva: o cruzamento fica livre.
        if (u.turn >= 0 && pieces[u.at[0]].node < 0 && pieces[u.at[0]].from == u.turn && u.s > tail(i) + .3f) {
            owner[u.turn] = -1;
            u.turn = -1;
        }
    }

    bool blocked(int i, const Car& moved, std::span<const Mover> movers) const {
        const Box mine = box(i, moved), before = box(i, cars[i]);
        for (int j = 0; j < int(cars.size()); ++j)
            if (j != i && cars[j].active && glm::distance(cars[j].p, moved.p) < 12 && overlap(mine, box(j, cars[j]), .05f)) return true;
        for (const auto& m : movers)
            if (const float gap = boxDistance(mine, m.p); gap < m.radius + .05f && gap < boxDistance(before, m.p)) return true;
        return false;
    }

    // Cada cruzamento livre vai a quem chegou primeiro e tem lugar para sair dele.
    void grant() {
        for (int n = 0; n < int(owner.size()); ++n) {
            if (owner[n] >= 0) continue;
            int best = -1;
            for (int i = 0; i < int(units.size()); ++i) {
                const auto& u = units[i];
                if (!cars[i].active || u.arrival == inf || u.turn >= 0 || pieces[u.at[0]].to != n) continue;
                if (best >= 0 && u.arrival >= units[best].arrival) continue;
                const int out = pieces[u.at[1]].out;
                bool room = true; // Só o primeiro da fila pede, e a saída tem lugar para ele.
                for (int j = 0; j < int(units.size()) && room; ++j)
                    room = j == i || !cars[j].active || (!(units[j].at[0] == u.at[0] && units[j].s > u.s) &&
                           (units[j].at[0] != out || units[j].s - tail(j) > 2 * city.vehicles[i].half.z + 3));
                if (room) best = i;
            }
            if (best >= 0) owner[n] = best, units[best].turn = n;
        }
    }

    // Sorteia só na vizinhança. Mais bairros distantes não diluem a chance de povoar esta rua.
    float entries(vec2 viewer) {
        nearby.clear();
        float length = 0, weight = 0;
        for (const int lane : lanes) {
            const auto& p = pieces[lane];
            for (uint32_t k = 1; k < p.count; ++k) {
                if (segDistance(viewer, points[p.first+k-1], points[p.first+k]) > populateReach) continue;
                length += p.length;
                weight += p.length * city.ways[p.way].cars;
                nearby.push_back({lane, weight});
                break;
            }
        }
        return length;
    }

    bool enter(int i, std::span<const Mover> movers, vec2 viewer, const Seen* seen) {
        const float r = uniform() * nearby.back().cumulative;
        const auto pickLane = std::ranges::lower_bound(nearby, r, {}, &Entry::cumulative);
        const int lane = pickLane->lane;
        const float low = tail(i) + .2f, high = pieces[lane].length - nose(i) - 1;
        const float spot = low + uniform() * std::max(0.f, high - low);
        if (high <= low) return false;
        Unit u;
        u.at[0] = lane;
        u.s = spot;
        u.at[1] = pick(lane);
        u.at[2] = pick(u.at[1]);
        Car car{};
        settle(i, u, car);
        const float distance = glm::distance(car.p, viewer);
        if (distance > populateReach || (seen && (distance < farAway || (*seen)({car.p.x, .7f, car.p.y}, unseenSlack)))) return false;
        for (int j = 0; j < int(cars.size()); ++j)
            if (cars[j].active && glm::distance(cars[j].p, car.p) < gapToEnter) return false;
        for (const auto& m : movers) if (glm::distance(m.p, car.p) < 6) return false;
        u.v = seen ? std::min(6.f, pieces[lane].length / 8) : 0;
        car.speed = u.v;
        car.velocity = dirOf(car.yaw) * u.v;
        car.active = true;
        units[i] = u;
        cars[i] = before[i] = car;
        return true;
    }

    void populate(float dt, float hour, std::span<const Mover> movers, vec2 viewer, const Seen& seen) {
        int active = 0;
        for (int i = 0; i < int(cars.size()); ++i) {
            auto& car = cars[i];
            if (!car.active) continue;
            const auto delta = car.p - viewer;
            if (glm::dot(delta, delta) > retireReach * retireReach && !seen({car.p.x, .7f, car.p.y}, unseenSlack)) {
                // Uma viagem pode esvaziar todas as faixas de uma vez, inclusive uma curva reservada.
                if (units[i].turn >= 0) owner[units[i].turn] = -1;
                units[i] = {};
                car.active = false;
                wait = 0;
            } else ++active;
        }
        if (seeded && (wait -= dt) > 0) return;
        const int most = std::min(int(cars.size()), int(entries(viewer) / 30));
        const int target = std::min(most, int(std::lround(float(cars.size()) * hourly(city.carsHours, hour))));
        if (!seeded) {
            seeded = true;
            for (int i = 0; i < int(cars.size()) && active < target; ++i)
                for (int tries = 0; tries < 40; ++tries) if (enter(i, movers, viewer, nullptr)) { ++active; break; }
            return;
        }
        wait = 1;
        if (active < target) {
            const auto idle = std::ranges::find(cars, false, &Car::active);
            for (int tries = 0; tries < 8; ++tries)
                if (enter(int(idle - cars.begin()), movers, viewer, &seen)) break;
        }
        // Sai quem sobra para a hora e quem ficou preso, só onde ninguém vê.
        for (int i = 0; i < int(cars.size()); ++i) {
            auto& car = cars[i];
            auto& u = units[i];
            const bool stuck = u.still > 30 || u.yielding > 60;
            if (!car.active || !(stuck || (active > target && u.turn < 0)) || glm::distance(car.p, viewer) < farAway ||
                seen({car.p.x, .7f, car.p.y}, unseenSlack)) continue;
            if (u.turn >= 0) owner[u.turn] = -1;
            car.active = false;
            u = {};
            break;
        }
    }
};

Traffic::Traffic(const City& city, const RoomGeometry& room) : impl(std::make_shared<Impl>(city)) { impl->build(room); }

void Traffic::step(float dt, float hour, std::span<const Mover> movers, std::span<const Crosswalk> crosswalks, glm::vec2 viewer,
                   const Seen& seen) {
    auto& t = *impl;
    if (t.lanes.empty()) return;
    t.before = t.cars;
    t.now += dt;
    t.populate(dt, hour, movers, viewer, seen);
    t.grant();
    for (int i = 0; i < int(t.cars.size()); ++i) if (t.cars[i].active) t.drive(i, dt, movers, crosswalks);
}

std::span<const Traffic::Car> Traffic::cars() const { return impl->cars; }

bool Traffic::clear(glm::vec2 a, glm::vec2 b, float seconds) const {
    const auto& t = *impl;
    for (int i = 0; i < int(t.cars.size()); ++i) {
        const auto& car = t.cars[i];
        if (!car.active || segDistance(car.p, a, b) > 45) continue;
        const Box box = t.box(i, car);
        const int steps = std::max(1, int(glm::distance(a, b) / .5f));
        for (int k = 0; k <= steps; ++k)
            if (boxDistance(box, glm::mix(a, b, float(k) / float(steps))) < .05f) return false;
        // Quem ainda consegue parar vai ceder; só conta quem já não consegue.
        const auto& u = t.units[i];
        // Quem já cedeu demais passa agora.
        const float bumper = u.s + t.nose(i), stops = std::min(car.speed * seconds, car.speed * car.speed / 5 + 2.5f);
        const float reach = u.yielding > patience && u.turn >= 0 ? std::max(stops, 8.f) : stops;
        Frame from = t.along(u, bumper);
        for (float x = 0; x < reach; x += 1) {
            const Frame to = t.along(u, bumper + std::min(x + 1, reach));
            if (crossing(from.p, to.p, a, b) != inf) return false;
            from = to;
        }
    }
    return true;
}

bool Traffic::vehicleClear(vec2 a, vec2 b, float seconds, std::span<const Mover> vehicle) {
    const float horizon = std::min(seconds, 3.f);
    for (const Mover& m : vehicle) {
        const vec2 end = m.p + m.velocity * horizon;
        if (crossing(m.p, end, a, b) != inf ||
            std::min({segDistance(m.p, a, b), segDistance(end, a, b), segDistance(a, m.p, end),
                      segDistance(b, m.p, end)}) < m.radius + .45f) return false;
    }
    return true;
}

void Traffic::solids(std::vector<Body>& out) const {
    for (size_t i = 0; i < impl->cars.size(); ++i) if (const auto& car = impl->cars[i]; car.active) {
        const vec3 half = impl->city.vehicles[i].half;
        out.push_back({car.p, {half.z, half.x}, dirOf(car.yaw), 0, 2 * half.y});
    }
}

void Traffic::poses(float hour, float alpha, std::vector<ModelPose>& out) const {
    const bool lit = !during(6.5f, 17.5f, hour);
    const auto about = [](float angle, vec3 axis) { return glm::angleAxis(angle, axis); };
    const vec3 up(0, 1, 0), side(1, 0, 0);
    for (size_t i = 0; i < impl->cars.size(); ++i) {
        const auto& now = impl->cars[i];
        const auto& old = impl->before[i];
        if (!now.active || !old.active) continue;
        const auto& kind = impl->city.vehicles[i];
        const vec2 p = glm::mix(old.p, now.p, alpha);
        const auto turned = [&](float a, float b) { return a + turnOf(b - a) * alpha; };
        const glm::quat body = about(turned(old.yaw, now.yaw), up);
        const vec3 place(p.x, lift, p.y);
        out.push_back({uint32_t(kind.body), place, body});
        const float spin = turned(old.spin, now.spin), steer = turned(old.steer, now.steer);
        for (int w = 0; w < 4; ++w) {
            const bool left = w % 2 == 0, front = w < 2;
            const vec3 hub((left ? .5f : -.5f) * kind.track, kind.radius, front ? kind.front : kind.rear);
            glm::quat q = body;
            if (front) q = q * about(steer, up);
            q = q * about(spin, side);
            // A face de fora da roda é +X: a do lado direito vai virada.
            if (!left) q = q * about(pi, up);
            out.push_back({uint32_t(kind.wheels + w), place + body * hub, q});
        }
        if (lit) out.push_back({uint32_t(kind.lamps), place, body});
        if (now.braking) out.push_back({uint32_t(kind.brakes), place, body});
    }
}

float Traffic::idle() const {
    float most = 0;
    for (size_t i = 0; i < impl->cars.size(); ++i) if (impl->cars[i].active) most = std::max(most, impl->units[i].still);
    return most;
}

Json Traffic::save() const {
    const auto& t = *impl;
    Json rows = Json::array();
    for (size_t i = 0; i < t.cars.size(); ++i) {
        const auto& c = t.cars[i];
        const auto& u = t.units[i];
        if (!c.active) { rows.push_back(nullptr); continue; }
        rows.push_back({{"p", pair(c.p)}, {"velocity", pair(c.velocity)}, {"yaw", c.yaw}, {"steer", c.steer}, {"spin", c.spin},
                        {"braking", c.braking}, {"way", c.way}, {"at", u.at}, {"s", u.s}, {"v", u.v}, {"still", u.still},
                        {"yielding", u.yielding}, {"arrival", u.arrival == inf ? Json() : Json(u.arrival)}, {"turn", u.turn}});
    }
    return {{"counter", t.counter}, {"now", t.now}, {"wait", t.wait}, {"seeded", t.seeded}, {"cars", std::move(rows)}};
}

void Traffic::restore(const Json& state) {
    auto& t = *impl;
    t.counter = state.at("counter").get<uint64_t>();
    t.now = state.at("now").get<float>();
    t.wait = state.at("wait").get<float>();
    t.seeded = state.at("seeded").get<bool>();
    std::ranges::fill(t.owner, -1);
    for (size_t i = 0; i < t.cars.size(); ++i) {
        const auto& row = state.at("cars").at(i);
        Car c{};
        Unit u;
        if (!row.is_null()) {
            c.active = true;
            c.p = pair(row.at("p"));
            c.velocity = pair(row.at("velocity"));
            c.yaw = row.at("yaw").get<float>();
            c.steer = row.at("steer").get<float>();
            c.spin = row.at("spin").get<float>();
            c.braking = row.at("braking").get<bool>();
            c.way = row.at("way").get<int>();
            for (int k = 0; k < 3; ++k) u.at[k] = row.at("at").at(k).get<int>();
            u.s = row.at("s").get<float>();
            c.speed = u.v = row.at("v").get<float>();
            u.still = row.at("still").get<float>();
            u.yielding = row.at("yielding").get<float>();
            if (!row.at("arrival").is_null()) u.arrival = row.at("arrival").get<float>();
            u.turn = row.at("turn").get<int>();
            if (u.turn >= 0) t.owner[u.turn] = int(i);
        }
        t.cars[i] = t.before[i] = c;
        t.units[i] = u;
    }
}
} // namespace venn
