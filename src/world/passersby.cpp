#include "passersby.hpp"
#include "navigation.hpp"
#include "traffic.hpp"
#include <nlohmann/json.hpp>
#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/vec3.hpp>
#include <algorithm>
#include <cmath>
#include <format>
#include <functional>
#include <numeric>
#include <string>

namespace venn {
namespace {
constexpr float tau = 6.28318531f;
constexpr float infinite = 1e30f;
constexpr float stationStep = .5f;  // Distância entre estações da calçada.
constexpr float crowdReach = 130.f;  // Até onde do jogador a rua se enche; além disso ninguém é simulado.
constexpr float minGap = .62f;      // Vão livre mínimo para uma pessoa passar.
constexpr float cellSize = 4.f;     // Grade dos obstáculos.
constexpr float snapReach = 4.f;    // Quanto a ponta de travessia procura a calçada.
constexpr float mergeReach = 3.f;   // Pontas de linhas diferentes que viram um nó.
constexpr float followGap = 1.1f;   // Quem vem logo atrás não ultrapassa o da frente.
constexpr float crossMargin = .5f; // Afastamento do eixo da travessia.
constexpr float turnRate = 4.19f;   // rad/s.

using Cells = std::unordered_map<uint64_t, std::vector<int>>;

glm::vec2 right(glm::vec2 d) { return {-d.y, d.x}; }
float yawOf(glm::vec2 d) { return std::atan2(d.x, d.y); }
int cellOf(float v) { return int(std::floor(v / cellSize)); }
uint64_t cellKey(int ix, int iy) { return (uint64_t(uint32_t(ix)) << 32) | uint32_t(iy); }

// Distância de um ponto à caixa girada (eixo local X = axis, meia-largura em half).
float boxDistance(glm::vec2 q, const Body& b) {
    glm::vec2 d = q - b.center;
    float x = std::abs(glm::dot(d, b.axis)) - b.half.x;
    float y = std::abs(glm::dot(d, right(b.axis))) - b.half.y;
    return std::hypot(std::max(x, 0.f), std::max(y, 0.f));
}

float segmentDistance(glm::vec2 q, glm::vec2 a, glm::vec2 b) {
    glm::vec2 ab = b - a;
    float len2 = glm::dot(ab, ab);
    float t = len2 > 0.f ? std::clamp(glm::dot(q - a, ab) / len2, 0.f, 1.f) : 0.f;
    return glm::distance(q, a + ab * t);
}

// Intervalo de τ em que c + u*τ está dentro da caixa, cortado em [lo, hi] pelos slabs dos dois eixos.
bool blockedRange(glm::vec2 c, glm::vec2 u, const Body& body, float lo, float hi, float& a, float& b) {
    float tmin = lo, tmax = hi;
    glm::vec2 d = c - body.center;
    for (int ax = 0; ax < 2; ++ax) {
        glm::vec2 axis = ax == 0 ? body.axis : right(body.axis);
        float h = ax == 0 ? body.half.x : body.half.y;
        float o = glm::dot(d, axis), v = glm::dot(u, axis);
        if (std::abs(v) < 1e-6f) {
            if (std::abs(o) > h) return false;
            continue;
        }
        float t1 = (-h - o) / v, t2 = (h - o) / v;
        tmin = std::max(tmin, std::min(t1, t2));
        tmax = std::min(tmax, std::max(t1, t2));
    }
    if (tmin > tmax) return false;
    a = tmin;
    b = tmax;
    return true;
}

struct Gap { float lo, hi; };

// Maior vão livre de τ em [from, to] ao longo de c + u*τ, sem os corpos de `near`.
Gap widestGap(glm::vec2 c, glm::vec2 u, float from, float to, const std::vector<Body>& obstacles,
              const std::vector<int>& near) {
    std::vector<std::pair<float, float>> spans;
    for (int k : near) {
        float a, b;
        if (blockedRange(c, u, obstacles[k], from, to, a, b)) spans.push_back({a, b});
    }
    std::sort(spans.begin(), spans.end());
    Gap best{from, from};
    float cur = from;
    for (auto [a, b] : spans) {
        if (a > cur && a - cur > best.hi - best.lo) best = {cur, a};
        cur = std::max(cur, b);
    }
    if (to - cur > best.hi - best.lo) best = {cur, to};
    return best;
}

// Junta os corpos da grade que tocam a área [lo, hi], sem repetir.
void gather(const Cells& cells, glm::vec2 lo, glm::vec2 hi, std::vector<int>& out) {
    out.clear();
    for (int ix = cellOf(lo.x); ix <= cellOf(hi.x); ++ix)
        for (int iy = cellOf(lo.y); iy <= cellOf(hi.y); ++iy) {
            auto it = cells.find(cellKey(ix, iy));
            if (it != cells.end()) out.insert(out.end(), it->second.begin(), it->second.end());
        }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
}

// Verdadeiro se p está a menos de width/2 + pad do eixo de outra via (except fica de fora).
// Do ponto à guia mais próxima; negativo dentro da pista.
float curb(const City& city, glm::vec2 p, int except) {
    float least = infinite;
    for (int wi = 0; wi < int(city.ways.size()); ++wi) {
        if (wi == except) continue;
        const City::Way& w = city.ways[wi];
        for (size_t k = 0; k + 1 < w.line.size(); ++k)
            least = std::min(least, segmentDistance(p, w.line[k], w.line[k + 1]) - w.width * .5f);
    }
    return least;
}
bool onRoad(const City& city, glm::vec2 p, int except, float pad) { return curb(city, p, except) < pad; }

struct Station { glm::vec2 p{}; float margin{}; bool ok{}; };

// Estação da calçada `side` de `wi` em s: o meio do maior vão livre, fora da pista.
Station stationAt(const City& city, const std::vector<Body>& obstacles, const Cells& cells, int wi, int side,
                  float s, std::vector<int>& near) {
    const City::Way& w = city.ways[wi];
    glm::vec2 c = w.point(s);
    glm::vec2 u = float(side) * right(w.heading(s));
    float half = w.width * .5f;
    float reach = half + w.sidewalk + 1.f;
    gather(cells, c - glm::vec2(reach), c + glm::vec2(reach), near);
    Gap gap = widestGap(c, u, half, half + w.sidewalk, obstacles, near);
    if (gap.hi - gap.lo < minGap) gap = widestGap(c, u, half - .3f, half + w.sidewalk, obstacles, near);
    float width = gap.hi - gap.lo;
    if (width < minGap) return {};
    float tau_ = (gap.lo + gap.hi) * .5f;
    if (tau_ < half) return {};  // Não fica na pista da própria via.
    glm::vec2 p = c + u * tau_;
    if (onRoad(city, p, wi, 0.f)) return {};
    return {p, std::min(.30f, width * .5f - .28f), true};
}

// Trecho de calçada ou travessia antes de virar aresta.
struct Line {
    std::vector<glm::vec2> pts;
    std::vector<float> margin;
    int way, side, crossing;
};

// Índice do primeiro acumulado >= u (cum é crescente); limitado ao último.
int weighted(const std::vector<float>& cum, float u) {
    size_t k = std::lower_bound(cum.begin(), cum.end(), u) - cum.begin();
    return int(std::min(k, cum.size() - 1));
}

nlohmann::json pairJson(glm::vec2 v) { return nlohmann::json::array({v.x, v.y}); }
glm::vec2 pairFrom(const nlohmann::json& j) { return {j.at(0).get<float>(), j.at(1).get<float>()}; }

nlohmann::json walkerJson(const Walker& w) {
    return {
        {"p", pairJson(w.p)},         {"prev", pairJson(w.prev)},   {"velocity", pairJson(w.velocity)},
        {"threat", pairJson(w.threat)}, {"look", pairJson(w.look)}, {"yaw", w.yaw},
        {"prevYaw", w.prevYaw},       {"pace", w.pace},             {"v", w.v},
        {"run", w.run},               {"scale", w.scale},           {"wet", w.wet},
        {"openDelay", w.openDelay},   {"timer", w.timer},           {"recheck", w.recheck},
        {"blocked", w.blocked},       {"s", w.s},                   {"cloth", w.cloth},
        {"model", w.model},           {"umbrellaSlot", w.umbrellaSlot}, {"edge", w.edge},
        {"dir", w.dir},               {"side", w.side},             {"act", int(w.act)},
        {"alive", w.alive},           {"umbrella", w.umbrella},     {"scared", w.scared},
        {"frozen", w.frozen},         {"fleeing", w.fleeing},       {"route", w.route},
        {"streetLook", pairJson(w.streetLook)}, {"streetGlance", w.streetGlance},
        {"beamGrace", w.beamGrace}, {"streetCue", int(w.streetCue)},
    };
}

Walker walkerFrom(const nlohmann::json& j) {
    Walker w;
    w.p = pairFrom(j.at("p"));
    w.prev = pairFrom(j.at("prev"));
    w.velocity = pairFrom(j.at("velocity"));
    w.threat = pairFrom(j.at("threat"));
    w.look = pairFrom(j.at("look"));
    w.yaw = j.at("yaw").get<float>();
    w.prevYaw = j.at("prevYaw").get<float>();
    w.pace = j.at("pace").get<float>();
    w.v = j.at("v").get<float>();
    w.run = j.at("run").get<float>();
    w.scale = j.at("scale").get<float>();
    w.wet = j.at("wet").get<float>();
    w.openDelay = j.at("openDelay").get<float>();
    w.timer = j.at("timer").get<float>();
    w.recheck = j.at("recheck").get<float>();
    w.blocked = j.at("blocked").get<float>();
    w.s = j.at("s").get<float>();
    w.cloth = j.at("cloth").get<uint8_t>();
    w.model = j.at("model").get<int>();
    w.umbrellaSlot = j.at("umbrellaSlot").get<int>();
    w.edge = j.at("edge").get<int>();
    w.dir = j.at("dir").get<int>();
    w.side = j.at("side").get<int>();
    w.act = Act(j.at("act").get<int>());
    w.alive = j.at("alive").get<bool>();
    w.umbrella = j.at("umbrella").get<bool>();
    w.scared = j.at("scared").get<bool>();
    w.frozen = j.at("frozen").get<bool>();
    w.fleeing = j.at("fleeing").get<bool>();
    w.route = j.at("route").get<std::vector<int>>();
    if (j.contains("streetLook")) {
        w.streetLook = pairFrom(j.at("streetLook"));
        w.streetGlance = j.at("streetGlance").get<float>();
        w.beamGrace = j.at("beamGrace").get<float>();
        w.streetCue = StreetCue(j.at("streetCue").get<int>());
    }
    return w;
}
}  // namespace

Passersby::Passersby(const City& city, const RoomGeometry& room, std::span<const CharacterInfo> models)
    : people_(city.people), open_(city.open), close_(city.close), peopleHours_(city.peopleHours),
      city_(&city), shops_(city.shops), umbrellas_(city.umbrellas), seed_(city.seed), models_(models.begin(), models.end()) {
    float acc = 0.f;
    for (const CharacterInfo& m : models_) {
        acc += m.height < 1.4f ? .3f : 1.f;
        modelCum_.push_back(acc);
    }
    buildObstacles(room);
    buildNetwork(city);
    buildGoals(city);
    g_.assign(nodes_.size(), 0.f);
    from_.assign(nodes_.size(), -1);
    mark_.assign(nodes_.size(), 0u);
}

// --- Aleatório: splitmix64 sobre a semente da cidade e um contador ---

uint64_t Passersby::next() {
    uint64_t z = seed_ + (++counter_) * 0x9E3779B97F4A7C15ull;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

float Passersby::unit() { return float(next() >> 40) / 16777216.f; }
float Passersby::roll(float lo, float hi) { return lo + (hi - lo) * unit(); }
int Passersby::pick(int n) { return int(next() % uint64_t(n)); }

// --- Construção do cenário ---

void Passersby::buildObstacles(const RoomGeometry& room) {
    for (int i = room.movingEnd(); i < int(room.bodies.size()); ++i) {
        const Body& b = room.bodies[i];
        if (room.removed[i] || b.top < .15f || b.bottom > 2.f) continue;
        int k = int(obstacles_.size());
        obstacles_.push_back(b);
        glm::vec2 ra = right(b.axis);
        glm::vec2 ext{std::abs(b.axis.x) * b.half.x + std::abs(ra.x) * b.half.y,
                      std::abs(b.axis.y) * b.half.x + std::abs(ra.y) * b.half.y};
        for (int ix = cellOf(b.center.x - ext.x); ix <= cellOf(b.center.x + ext.x); ++ix)
            for (int iy = cellOf(b.center.y - ext.y); iy <= cellOf(b.center.y + ext.y); ++iy)
                cells_[cellKey(ix, iy)].push_back(k);
    }
}

void Passersby::buildNetwork(const City& city) {
    wayPeople_.clear();
    for (const City::Way& w : city.ways) wayPeople_.push_back(w.people);

    std::vector<Line> lines;
    std::vector<int> near;
    for (int wi = 0; wi < int(city.ways.size()); ++wi) {
        const City::Way& w = city.ways[wi];
        if (w.sidewalk < .8f || w.line.size() < 2) continue;
        float len = w.length();
        for (int side : {1, -1}) {
            Line run{{}, {}, wi, side, -1};
            for (int k = 0;; ++k) {
                float s = std::min(k * stationStep, len);
                Station st = stationAt(city, obstacles_, cells_, wi, side, s, near);
                if (st.ok) {
                    run.pts.push_back(st.p);
                    run.margin.push_back(st.margin);
                } else {
                    if (run.pts.size() >= 2) lines.push_back(run);
                    run.pts.clear();
                    run.margin.clear();
                }
                if (s >= len) break;
            }
            if (run.pts.size() >= 2) lines.push_back(run);
        }
    }

    // Travessias: cada ponta vai para a calçada mais próxima; se cai no meio de uma linha, ela é dividida ali.
    std::vector<glm::vec2> splits;  // Onde uma travessia dividiu uma calçada: o ponto não se junta à esquina.
    auto snap = [&](glm::vec2 q, glm::vec2& out) {
        int bl = -1, bk = -1;
        float best = snapReach;
        for (int li = 0; li < int(lines.size()); ++li) {
            if (lines[li].crossing >= 0) continue;
            for (int k = 0; k < int(lines[li].pts.size()); ++k) {
                float d = glm::distance(q, lines[li].pts[k]);
                if (d < best) {
                    best = d;
                    bl = li;
                    bk = k;
                }
            }
        }
        if (bl < 0) return false;
        out = lines[bl].pts[bk];
        size_t n = lines[bl].pts.size();
        if (bk > 0 && size_t(bk) + 1 < n) {
            splits.push_back(out);
            Line tail{std::vector<glm::vec2>(lines[bl].pts.begin() + bk, lines[bl].pts.end()),
                      std::vector<float>(lines[bl].margin.begin() + bk, lines[bl].margin.end()),
                      lines[bl].way, lines[bl].side, -1};
            lines[bl].pts.resize(bk + 1);
            lines[bl].margin.resize(bk + 1);
            lines.push_back(std::move(tail));
        }
        return true;
    };
    for (int ci = 0; ci < int(city.crossings.size()); ++ci) {
        const City::Crossing& c = city.crossings[ci];
        const City::Way& w = city.ways[c.way];
        glm::vec2 along = glm::normalize(c.along);
        glm::vec2 across = right(along) * (c.length * .5f + w.sidewalk * .5f);
        glm::vec2 a, b;
        if (!snap(c.p + across, a) || !snap(c.p - across, b)) continue;
        if (glm::distance(a, b) < .5f) continue;
        lines.push_back(Line{{a, b}, {0.f, 0.f}, c.way, 0, ci});
    }

    // Pontas que estão a menos de mergeReach, e cujo meio não é pista, viram o mesmo nó.
    int n = int(lines.size());
    std::vector<int> parent(2 * n);
    std::iota(parent.begin(), parent.end(), 0);
    auto root = [&](int x) {
        while (parent[x] != x) {
            parent[x] = parent[parent[x]];
            x = parent[x];
        }
        return x;
    };
    auto endPos = [&](int id) { return (id & 1) ? lines[id >> 1].pts.back() : lines[id >> 1].pts.front(); };
    const auto firm = [&](glm::vec2 p) { return std::ranges::any_of(splits, [&](glm::vec2 q) { return glm::distance(p, q) < .01f; }); };
    for (int i = 0; i < 2 * n; ++i)
        for (int j = i + 1; j < 2 * n; ++j) {
            if ((i >> 1) == (j >> 1)) continue;
            glm::vec2 a = endPos(i), b = endPos(j);
            if (glm::distance(a, b) < (firm(a) || firm(b) ? .05f : mergeReach) && !onRoad(city, (a + b) * .5f, -1, 0.f))
                parent[root(i)] = root(j);
        }

    std::vector<glm::vec2> sum(2 * n, glm::vec2(0.f));
    std::vector<int> count(2 * n, 0), endNode(2 * n, -1), index(2 * n, -1);
    for (int id = 0; id < 2 * n; ++id) {
        int r = root(id);
        sum[r] += endPos(id);
        count[r]++;
    }
    for (int id = 0; id < 2 * n; ++id) {
        int r = root(id);
        if (index[r] < 0) {
            index[r] = int(nodes_.size());
            nodes_.push_back(Node{sum[r] / float(count[r]), 0.f, {}});
        }
        endNode[id] = index[r];
    }

    for (int li = 0; li < n; ++li) {
        const Line& L = lines[li];
        int a = endNode[2 * li], b = endNode[2 * li + 1];
        if (a == b) continue;
        Edge e;
        e.from = a;
        e.to = b;
        e.way = L.way;
        e.side = L.side;
        e.pts = L.pts;
        e.margin = L.margin;
        e.pts.front() = nodes_[a].p;
        e.pts.back() = nodes_[b].p;
        // Na travessia, quem vai e quem vem também passam um pelo outro.
        if (L.crossing >= 0) std::ranges::fill(e.margin, crossMargin);
        finish(e);
        int ei = int(edges_.size());
        if (L.crossing >= 0) {
            e.crosswalk = int(crosswalks_.size());
            const City::Crossing& c = city.crossings[L.crossing];
            const glm::vec2 across = glm::normalize(e.pts.back() - e.pts.front()) * (c.length / 2);
            crosswalks_.push_back(Crosswalk{c.p - across, c.p + across, 0, 0});
        } else {
            nodes_[a].weight += wayPeople_[L.way];
            nodes_[b].weight += wayPeople_[L.way];
        }
        nodes_[a].adj.push_back(ei);
        nodes_[b].adj.push_back(ei);
        edges_.push_back(std::move(e));
    }

    // Só a maior componente: o resto não é alcançável de onde as pessoas andam.
    int nodeCount = int(nodes_.size());
    std::vector<int> comp(nodeCount, -1);
    int best = -1, bestSize = 0;
    for (int s = 0; s < nodeCount; ++s) {
        if (comp[s] >= 0) continue;
        std::vector<int> stack{s};
        comp[s] = s;
        int size = 0;
        while (!stack.empty()) {
            int k = stack.back();
            stack.pop_back();
            ++size;
            for (int e : nodes_[k].adj) {
                const Edge& ed = edges_[e];
                int o = ed.from == k ? ed.to : ed.from;
                if (comp[o] < 0) {
                    comp[o] = s;
                    stack.push_back(o);
                }
            }
        }
        if (size > bestSize) {
            bestSize = size;
            best = s;
        }
    }
    std::vector<int> nodeNew(nodeCount, -1), edgeNew(edges_.size(), -1);
    int m = 0;
    for (int k = 0; k < nodeCount; ++k)
        if (comp[k] == best) nodeNew[k] = m++;
    int kept = 0;
    for (int e = 0; e < int(edges_.size()); ++e)
        if (nodeNew[edges_[e].from] >= 0) edgeNew[e] = kept++;

    std::vector<Node> nodes(m);
    for (int k = 0; k < nodeCount; ++k) {
        if (nodeNew[k] < 0) continue;
        Node& nn = nodes[nodeNew[k]];
        nn.p = nodes_[k].p;
        nn.weight = std::max(nodes_[k].weight, .01f);
        for (int e : nodes_[k].adj)
            if (edgeNew[e] >= 0) nn.adj.push_back(edgeNew[e]);
    }
    std::vector<Edge> edges(kept);
    std::vector<Crosswalk> crosswalks;
    for (int e = 0; e < int(edges_.size()); ++e) {
        if (edgeNew[e] < 0) continue;
        Edge& ne = edges[edgeNew[e]];
        ne = std::move(edges_[e]);
        ne.from = nodeNew[ne.from];
        ne.to = nodeNew[ne.to];
        if (ne.crosswalk >= 0) {
            crosswalks.push_back(crosswalks_[ne.crosswalk]);
            ne.crosswalk = int(crosswalks.size()) - 1;
        }
    }
    nodes_ = std::move(nodes);
    edges_ = std::move(edges);
    crosswalks_ = std::move(crosswalks);
}

void Passersby::buildGoals(const City& city) {
    for (const City::Shop& s : city.shops) {
        int best = -1;
        float bd = 10.f;
        for (int k = 0; k < int(nodes_.size()); ++k) {
            float d = glm::distance(s.p, nodes_[k].p);
            if (d < bd) {
                bd = d;
                best = k;
            }
        }
        if (best >= 0) shopNode_.push_back(best);
    }
    float acc = 0.f;
    for (int e = 0; e < int(edges_.size()); ++e) {
        if (edges_[e].crosswalk >= 0) continue;
        spawnEdges_.push_back(e);
        acc += edges_[e].len;
        spawnCum_.push_back(acc);
    }
    acc = 0.f;
    for (const Node& n : nodes_) {
        acc += n.weight;
        goalCum_.push_back(acc);
    }
}

void Passersby::finish(Edge& e) {
    e.at.assign(1, 0.f);
    for (size_t k = 1; k < e.pts.size(); ++k) e.at.push_back(e.at.back() + glm::distance(e.pts[k - 1], e.pts[k]));
    e.len = e.at.back();
}

// --- Consultas ---

Passersby::Pose Passersby::pose(int ei, float s) const {
    const Edge& e = edges_[ei];
    size_t k = std::upper_bound(e.at.begin(), e.at.end(), s) - e.at.begin();
    size_t j = std::clamp<size_t>(k == 0 ? 0 : k - 1, 0, e.pts.size() - 2);
    float span = e.at[j + 1] - e.at[j];
    float f = span > 0.f ? std::clamp((s - e.at[j]) / span, 0.f, 1.f) : 0.f;
    glm::vec2 d = e.pts[j + 1] - e.pts[j];
    return {glm::mix(e.pts[j], e.pts[j + 1], f), d / glm::length(d), glm::mix(e.margin[j], e.margin[j + 1], f)};
}

int Passersby::count() const {
    int n = 0;
    for (const Walker& w : walkers_) n += w.alive ? 1 : 0;
    return n;
}

int Passersby::targetCount(float hour, float rain) const {
    return int(std::round(people_ * hourly(peopleHours_, hour) * (rain > .3f ? .65f : 1.f)));
}

int Passersby::edgeBetween(int a, int b) const {
    for (int e : nodes_[a].adj) {
        const Edge& ed = edges_[e];
        if ((ed.from == a && ed.to == b) || (ed.from == b && ed.to == a)) return e;
    }
    return -1;
}

bool Passersby::hits(int self, glm::vec2 q) const {
    const glm::vec2 from = self < 0 ? q : walkers_[self].p;
    // Quem já está perto demais pode se afastar, nunca chegar mais.
    const auto closer = [&](float now, float before, float least) { return now < least && (self < 0 || now < before + 1e-4f); };
    for (int j = 0; j < int(walkers_.size()); ++j) {
        const Walker& o = walkers_[j];
        if (j == self || !o.alive) continue;
        // Além de onde está, a pessoa vai estar um pouco adiante: quem anda ao encontro não se encontra no passo.
        const glm::vec2 soon = o.p + o.velocity * .2f;
        if (closer(glm::distance(q, o.p), glm::distance(from, o.p), .54f) ||
            closer(glm::distance(q, soon), glm::distance(from, soon), .54f)) return true;
    }
    if (closer(glm::distance(q, player_), glm::distance(from, player_), .57f)) return true;
    for (const Mover& m : movers_)
        if (closer(glm::distance(q, m.p), glm::distance(from, m.p), m.radius + .27f)) return true;
    for (const Body& car : cars_)
        if (closer(boxDistance(q, car), boxDistance(from, car), .37f)) return true;
    for (int ix = cellOf(q.x - .27f); ix <= cellOf(q.x + .27f); ++ix)
        for (int iy = cellOf(q.y - .27f); iy <= cellOf(q.y + .27f); ++iy) {
            auto it = cells_.find(cellKey(ix, iy));
            if (it == cells_.end()) continue;
            for (int k : it->second)
                if (closer(boxDistance(q, obstacles_[k]), boxDistance(from, obstacles_[k]), .27f)) return true;
        }
    return false;
}

bool Passersby::roadClear(glm::vec2 a, glm::vec2 b, float seconds) const {
    if (!Traffic::vehicleClear(a, b, seconds, vehicle_)) return false;
    if (traffic_ && !traffic_->clear(a, b, seconds)) return false;
    for (int k = 0; k <= 5; ++k) {
        glm::vec2 q = glm::mix(a, b, k / 5.f);
        for (const Body& car : cars_)
            if (boxDistance(q, car) < .45f) return false;
    }
    return true;
}

bool Passersby::laneFree(int self, int side) const {
    const Walker& w = walkers_[self];
    const Edge& e = edges_[w.edge];
    // Agora, onde a pessoa está ao trocar de faixa, e 1 m à frente: a faixa nova precisa estar livre nos dois.
    float ahead = std::clamp(w.s + w.dir * 1.f, 0.f, e.len);
    for (float at : {w.s, ahead}) {
        Pose pz = pose(w.edge, at);
        if (hits(self, pz.p + right(pz.t) * (float(side * w.dir) * pz.margin))) return false;
    }
    return true;
}

// --- Rotas ---

void Passersby::explore(int from, float maxCost, int goal) {
    if (++epoch_ == 0) {
        std::fill(mark_.begin(), mark_.end(), 0u);
        epoch_ = 1;
    }
    const auto cmp = std::greater<>{};
    heap_.clear();
    mark_[from] = epoch_;
    g_[from] = 0.f;
    from_[from] = -1;
    heap_.push_back({0.f, from});
    while (!heap_.empty()) {
        std::pop_heap(heap_.begin(), heap_.end(), cmp);
        auto [d, n] = heap_.back();
        heap_.pop_back();
        if (d > g_[n]) continue;
        if (n == goal) return;
        for (int e : nodes_[n].adj) {
            const Edge& ed = edges_[e];
            int o = ed.from == n ? ed.to : ed.from;
            float nd = d + ed.len;
            if (nd > maxCost) continue;
            if (mark_[o] != epoch_) {
                mark_[o] = epoch_;
                g_[o] = infinite;
            }
            if (nd < g_[o]) {
                g_[o] = nd;
                from_[o] = n;
                heap_.push_back({nd, o});
                std::push_heap(heap_.begin(), heap_.end(), cmp);
            }
        }
    }
}

int Passersby::farthest(glm::vec2 from) const {
    int best = -1;
    float bd = -1.f;
    for (int n = 0; n < int(nodes_.size()); ++n) {
        if (mark_[n] != epoch_) continue;
        float d = glm::distance(nodes_[n].p, from);
        if (d > bd) {
            bd = d;
            best = n;
        }
    }
    return best;
}

// Rota de `from` até `goal`: o último elemento é o próximo nó depois de `from`.
void Passersby::buildRoute(std::vector<int>& route, int from, int goal) const {
    route.clear();
    for (int n = goal; n != from; n = from_[n]) route.push_back(n);
}

int Passersby::chooseGoal() {
    if (!shopNode_.empty() && during(open_, close_, hour_) && unit() < .5f)
        return shopNode_[pick(int(shopNode_.size()))];
    return weighted(goalCum_, unit() * goalCum_.back());
}

void Passersby::planAfter(Walker& w, int node) {
    if (w.fleeing) {
        explore(node, 80.f, -1);
        int target = farthest(w.threat);
        if (target != node) {
            buildRoute(w.route, node, target);
            return;
        }
    } else {
        for (int attempt = 0; attempt < 4; ++attempt) {
            int goal = chooseGoal();
            if (goal < 0 || goal == node) continue;
            explore(node, infinite, goal);
            if (mark_[goal] != epoch_) continue;
            buildRoute(w.route, node, goal);
            return;
        }
    }
    const std::vector<int>& adj = nodes_[node].adj;
    int e = adj[pick(int(adj.size()))];
    const Edge& ed = edges_[e];
    w.route.assign(1, ed.from == node ? ed.to : ed.from);
}

void Passersby::startFlee(int i) {
    Walker& w = walkers_[i];
    w.fleeing = true;
    w.act = Act::Flee;
    w.run = roll(3.2f, 4.2f);
    w.timer = roll(20.f, 35.f);
    const Edge& e = edges_[w.edge];
    if (e.crosswalk >= 0) return;  // Quem já está na travessia termina de atravessar pela rota.
    // Dá as costas à ameaça: vira se ela está à frente, mantendo a faixa física.
    if (glm::dot(pose(w.edge, w.s).t * float(w.dir), w.threat - w.p) > 0.f) {
        w.dir = -w.dir;
        w.side = -w.side;
    }
    int target = w.dir > 0 ? e.to : e.from;
    explore(target, 80.f, -1);
    int best = farthest(w.threat);
    buildRoute(w.route, target, best);
    w.route.push_back(target);
}

// --- Passo de cada pessoa ---

void Passersby::makeWalker(Walker& w, int edge, float s, int dir) {
    w = Walker{};
    const Edge& e = edges_[edge];
    w.alive = true;
    w.edge = edge;
    w.s = s;
    w.dir = dir;
    w.side = 1;
    Pose pz = pose(edge, s);
    w.p = pz.p + right(pz.t) * (float(w.side * dir) * pz.margin);
    w.prev = w.p;
    w.yaw = yawOf(pz.t * float(dir));
    w.prevYaw = w.yaw;
    w.model = weighted(modelCum_, unit() * modelCum_.back());
    w.scale = roll(.95f, 1.06f);
    w.pace = roll(1.05f, 1.5f);
    w.v = w.pace;
    w.cloth = pick(6) == 0 ? 0 : uint8_t(1 + pick(15));
    w.umbrella = umbrellas_.count > 0 && unit() < .7f;
    // Cada peça só se desenha uma vez: sem guarda-chuva livre, a pessoa anda sem.
    const int first = w.umbrella ? pick(umbrellas_.count) : 0;
    bool free = false;
    for (int k = 0; w.umbrella && !free && k < umbrellas_.count; ++k) {
        w.umbrellaSlot = umbrellas_.first + (first + k) % umbrellas_.count;
        free = std::ranges::none_of(walkers_, [&](const Walker& o) {
            return &o != &w && o.alive && o.umbrella && o.umbrellaSlot == w.umbrellaSlot;
        });
    }
    w.umbrella = free;
    w.openDelay = roll(2.f, 6.f);
    w.route.assign(1, dir > 0 ? e.to : e.from);
}

bool Passersby::trySpawn(const Seen& seen) {
    if (spawnEdges_.empty()) return false;
    int e = spawnEdges_[weighted(spawnCum_, unit() * spawnCum_.back())];
    float s = roll(0.f, edges_[e].len);
    int dir = unit() < .5f ? 1 : -1;
    Pose pz = pose(e, s);
    glm::vec2 p = pz.p + right(pz.t) * (float(dir) * pz.margin);
    if (glm::distance(p, player_) <= 18.f || glm::distance(p, player_) > crowdReach || hits(-1, p) || seen(glm::vec3(p.x, 1.f, p.y), 1.f)) return false;
    int slot = -1;
    for (int k = 0; k < int(walkers_.size()); ++k)
        if (!walkers_[k].alive) {
            slot = k;
            break;
        }
    if (slot < 0) {
        walkers_.emplace_back();
        slot = int(walkers_.size()) - 1;
    }
    makeWalker(walkers_[slot], e, s, dir);
    return true;
}

void Passersby::despawn(const Seen& seen) {
    int n = int(walkers_.size());
    if (n == 0) return;
    int start = pick(n);
    for (int k = 0; k < n; ++k) {
        Walker& w = walkers_[(start + k) % n];
        if (w.alive && !seen(glm::vec3(w.p.x, 1.f, w.p.y), 1.f)) {
            w.alive = false;
            return;
        }
    }
}

void Passersby::alarm(const Threat& threat) {
    for (Walker& w : walkers_) {
        if (!w.alive || w.fleeing) continue;
        if (glm::distance(w.p, threat.p) > threat.reach) continue;
        w.scared = true;
        w.threat = threat.p;
        w.frozen = !threat.shot && unit() < .4f;
        w.act = Act::Look;
        w.timer = roll(.3f, .8f);
    }
}

void Passersby::notice(size_t index, StreetCue cue, glm::vec2 source) {
    Walker& w = walkers_[index];
    if (cue == StreetCue::Headlights) {
        const bool sameBeam = w.beamGrace > 0.f;
        w.beamGrace = .25f;
        if (sameBeam || (w.streetGlance > 0.f && w.streetCue == StreetCue::Horn)) return;
    }
    if (w.scared || w.fleeing) return;
    w.streetCue = cue;
    w.streetLook = source;
    w.streetGlance = cue == StreetCue::Horn ? .9f : .55f;
#ifdef VIGILIA_DEVELOPMENT
    if (cue == StreetCue::Horn) ++w.heardHorns;
    else ++w.seenBeams;
#endif
}

void Passersby::think(int i, float dt) {
    Walker& w = walkers_[i];
    w.wet = rain_ > .25f ? w.wet + dt : 0.f;
    w.timer -= dt;
    w.recheck -= dt;
    w.beamGrace = std::max(0.f, w.beamGrace - dt);
    w.streetGlance = std::max(0.f, w.streetGlance - dt);

    if (w.scared && !w.fleeing) {
        w.v = std::max(0.f, w.v - 4.f * dt);
        if (w.timer <= 0.f) {
            if (w.frozen) {
                w.frozen = false;
                w.act = Act::Pause;
                w.timer = roll(1.f, 2.f);
            } else {
                startFlee(i);
            }
        }
        return;
    }
    if (w.fleeing) {
        if (w.timer > 0.f) {
            w.v += (w.run - w.v) * std::min(1.f, 2.f * dt);
            return;
        }
        w.fleeing = false;
        w.scared = false;
        w.act = edges_[w.edge].crosswalk >= 0 ? Act::Cross : Act::Walk;
    }

    if ((w.act == Act::Pause || w.act == Act::Look || w.act == Act::Window) && w.timer <= 0.f) w.act = Act::Walk;

    const Edge& e = edges_[w.edge];
    float rem = w.dir > 0 ? e.len - w.s : w.s;

    // Quem já entrou na faixa termina de atravessar; quem espera decide antes de entrar na aresta.
    if (e.crosswalk >= 0) {
        w.act = Act::Cross;
    } else if (w.act == Act::Walk || w.act == Act::Wait) {
        int cross = -1;
        if (rem < 1.5f && w.route.size() >= 2) {
            int nx = edgeBetween(w.route.back(), w.route[w.route.size() - 2]);
            if (edges_[nx].crosswalk >= 0) cross = nx;
        }
        if (cross >= 0) {
            const Edge& c = edges_[cross];
            w.act = roadClear(c.pts.front(), c.pts.back(), c.len / 1.2f + 1.5f) ? Act::Walk : Act::Wait;
        } else if (w.act == Act::Wait) {
            w.act = Act::Walk;
        }
    }

    if (w.act == Act::Walk) {
        if (w.recheck <= 0.f && glm::distance(w.p, player_) < 2.5f) {
            w.act = Act::Look;
            w.timer = roll(2.f, 3.f);
            w.recheck = 6.f;
            w.look = player_;
        } else if (w.recheck <= 0.f && during(open_, close_, hour_)) {
            for (const City::Shop& s : shops_) {
                if (glm::distance(w.p, s.p) >= 2.5f) continue;
                w.recheck = 6.f;
                if (unit() < .5f) {
                    w.act = Act::Window;
                    w.look = s.p - s.out;
                    w.timer = roll(5.f, 15.f);
                }
                break;
            }
        }
        const int home = e.side * w.dir;  // Lado da calçada da casa, no sentido de andar.
        if (w.act == Act::Walk && e.crosswalk < 0 && unit() < .02f * dt && laneFree(i, home)) {
            w.act = Act::Pause;
            w.timer = roll(3.f, 10.f);
            w.side = home;  // Para na calçada do lado da casa, sem invadir a faixa de quem vem.
        }
        if (w.act == Act::Walk && w.side != 1 && laneFree(i, 1)) w.side = 1;  // Volta à direita.
    }

    float target = 0.f;
    switch (w.act) {
        case Act::Walk:
        case Act::Look:
            target = w.pace * (rain_ > .25f && !w.umbrella ? 1.25f : 1.f);
            break;
        case Act::Cross:
            target = w.pace;
            break;
        default:
            break;
    }
    if (w.streetGlance > 0.f && e.crosswalk < 0)
        target *= w.streetCue == StreetCue::Horn ? .65f : .85f;
    w.v = w.act == Act::Wait ? 0.f : w.v + (target - w.v) * std::min(1.f, 2.f * dt);
}

void Passersby::arrive(int i, int node) {
    Walker& w = walkers_[i];
    if (!w.route.empty() && w.route.back() == node) w.route.pop_back();
    if (w.route.empty()) planAfter(w, node);
    const int ei = edgeBetween(node, w.route.back());
    const Edge& e = edges_[ei];
    const bool crosses = e.crosswalk >= 0;
    if (crosses && !roadClear(e.pts.front(), e.pts.back(), e.len / 1.2f + 1.5f)) {
        w.route.push_back(node);  // Espera ainda na calçada.
        if (!w.fleeing) w.act = Act::Wait;
        return;
    }
    w.edge = ei;
    w.dir = e.from == node ? 1 : -1;
    w.s = w.dir > 0 ? 0.f : e.len;
    if (!w.fleeing) w.act = crosses ? Act::Cross : w.act == Act::Cross ? Act::Walk : w.act;
}

void Passersby::followers() {
    for (Walker& a : walkers_) {
        if (!a.alive) continue;
        for (const Walker& b : walkers_) {
            if (!b.alive || &a == &b || b.edge != a.edge || b.dir != a.dir || b.side != a.side) continue;
            float ahead = (b.s - a.s) * float(a.dir);
            if (ahead > 0.f && ahead <= followGap) a.v = std::min(a.v, b.v);
        }
    }
}

void Passersby::move(int i, float dt) {
    Walker& w = walkers_[i];
    if (!w.alive) return;
    const Edge& e = edges_[w.edge];
    // Mira um ponto da própria linha logo adiante: cantos e trocas de lado saem andando.
    const auto line = [&](float s) {
        const Pose at = pose(w.edge, std::clamp(s, 0.f, e.len));
        return at.p + right(at.t) * (float(w.side * w.dir) * at.margin);
    };
    // Recua um passo, reto ou de lado, sem perder o ponto do caminho.
    const auto giveWay = [&](glm::vec2 away) {
        const float far = glm::length(away);
        if (far < 1e-3f) return false;
        for (const glm::vec2 way : {away, right(away), -right(away)}) {
            const glm::vec2 back = w.p + way * (.7f * dt / far);
            const float edge = curb(*city_, back, -1);
            if (hits(i, back) || (edge < .5f && edge < curb(*city_, w.p, -1))) continue;
            w.velocity = (back - w.p) / dt;
            w.p = back;
            w.blocked = 0.f;
            return true;
        }
        return false;
    };
    if (w.act != Act::Cross) {
        // Carro virando rente à guia: quem está encostado nele o deixa passar.
        for (const Body& car : cars_) {
            if (boxDistance(w.p, car) > .36f) continue;
            const glm::vec2 l{glm::dot(w.p - car.center, car.axis), glm::dot(w.p - car.center, right(car.axis))};
            const glm::vec2 out = l - glm::clamp(l, -car.half, car.half);
            if (giveWay(car.axis * out.x + right(car.axis) * out.y)) return;
        }
        // Quem sai da travessia e não acha lugar na calçada tem a vez.
        for (const Walker& o : walkers_)
            if (o.alive && o.act == Act::Cross && o.blocked > .5f && glm::distance(o.p, w.p) < 1.4f && giveWay(w.p - o.p)) return;
    }
    const Pose here = pose(w.edge, w.s);
    const float ahead = w.s + .6f * float(w.dir);
    glm::vec2 q = w.p;
    bool hit = w.v > 0.f;
    const glm::vec2 facing{std::sin(w.yaw), std::cos(w.yaw)};
    glm::vec2 heading{}; // Para onde quer ir neste passo; o corpo vira para lá mesmo quando ainda não anda.
    // Se a linha esbarra em algo, segue reto ou chega ao meio da passagem.
    for (const glm::vec2 way : {line(ahead) - w.p, here.t * float(w.dir), pose(w.edge, std::clamp(ahead, 0.f, e.len)).p - w.p}) {
        if (!hit) break;
        const float reach = glm::length(way);
        heading = way;
        q = reach > 1e-5f ? w.p + way * (std::min(reach, w.v * dt) / reach) : w.p;
        hit = hits(i, q);
    }
    // A escolha do caminho vale para o passo inteiro; anda só o que o corpo já virado permite.
    if (const float reach = glm::length(heading); !hit && reach > 1e-5f)
        q = glm::mix(w.p, q, facingPace(std::acos(std::clamp(glm::dot(heading, facing) / reach, -1.f, 1.f))));
    const float cs = std::clamp(w.s + glm::dot(q - here.p, here.t), 0.f, e.len);
    const bool arrives = (w.dir > 0 ? e.len - cs : cs) < .1f;
    if (hit) {
        w.blocked += dt;
        w.v = 0.f;
        if (w.blocked >= 1.f && w.blocked - dt < 1.f && laneFree(i, -w.side)) w.side = -w.side;
        if (std::floor(w.blocked / 4.f) > std::floor((w.blocked - dt) / 4.f)) {
            // Vira e mantém a faixa física: a pessoa não pula de lado.
            w.dir = -w.dir;
            w.side = -w.side;
            w.route.assign(1, w.dir > 0 ? e.to : e.from);
        }
    } else {
        w.blocked = 0.f;
        w.s = cs;
        w.velocity = (q - w.p) / dt;
        w.p = q;
        if (arrives) arrive(i, w.dir > 0 ? e.to : e.from);
    }

    if (hit) w.velocity = {};

    float want = w.yaw;
    bool turn = true;
    if (w.act == Act::Window) {
        want = yawOf(w.look - w.p);
    } else if (w.scared && !w.fleeing) {
        want = yawOf(w.threat - w.p);
    } else if (w.act == Act::Pause) {
        turn = false;
    } else if (!hit && glm::length(heading) > 1e-5f) {
        want = yawOf(heading);
    } else {
        turn = false;
    }
    if (turn) {
        float d = std::remainder(want - w.yaw, tau);
        float lim = turnRate * dt;
        w.yaw = std::remainder(w.yaw + std::clamp(d, -lim, lim), tau);
    }
}

void Passersby::step(float dt, float hour, float rain, glm::vec2 player, std::span<const Mover> movers,
                     std::span<const Body> cars, const Traffic* traffic, const Seen& seen, std::span<const Mover> vehicle) {
    player_ = player;
    rain_ = rain;
    hour_ = hour;
    movers_ = movers;
    vehicle_ = vehicle;
    cars_ = cars;
    traffic_ = traffic;

    int target = targetCount(hour, rain);
    if (!seeded_) {
        for (int k = 0; k < 200 && count() < target; ++k) trySpawn(seen);
        seeded_ = true;
    }
    for (Walker& w : walkers_)  // Longe demais ou preso há muito, sem ninguém vendo: segue a vida em outro lugar.
        if (w.alive && (w.blocked > 20.f || glm::distance(w.p, player_) > crowdReach + 20.f) && !seen(glm::vec3(w.p.x, 1.f, w.p.y), 1.f)) w.alive = false;
    if (count() < target)
        trySpawn(seen);
    else if (count() > target)
        despawn(seen);

    int n = int(walkers_.size());
    for (Walker& w : walkers_) {
        w.prev = w.p;
        w.prevYaw = w.yaw;
    }
    for (int i = 0; i < n; ++i)
        if (walkers_[i].alive) think(i, dt);
    followers();
    for (int i = 0; i < n; ++i)
        if (walkers_[i].alive) move(i, dt);

    for (Crosswalk& c : crosswalks_) {
        c.waiting = 0;
        c.crossing = 0;
    }
    for (const Walker& w : walkers_) {
        if (!w.alive) continue;
        const Edge& e = edges_[w.edge];
        if (e.crosswalk >= 0 && (w.act == Act::Cross || w.fleeing)) {
            // Na pista ou entrando nela; quem já subiu do outro lado não segura carro.
            Crosswalk& c = crosswalks_[e.crosswalk];
            const glm::vec2 from = w.dir > 0 ? c.a : c.b, to = w.dir > 0 ? c.b : c.a;
            const float done = glm::dot(w.p - from, glm::normalize(to - from));
            c.crossing += done < glm::distance(from, to) + .1f && (done > -.1f || w.v > .1f);
        }
        if (w.act == Act::Wait) {
            int cw = e.crosswalk;
            if (cw < 0 && w.route.size() >= 2)
                cw = edges_[edgeBetween(w.route.back(), w.route[w.route.size() - 2])].crosswalk;
            if (cw >= 0) crosswalks_[cw].waiting++;
        }
    }
}

// --- Saída para o quadro ---

void Passersby::movers(std::vector<Mover>& out) const {
    for (const Walker& w : walkers_)
        if (w.alive) out.push_back(Mover{w.p, w.velocity, .25f * w.scale});
}

void Passersby::actors(float alpha, std::vector<PlacedActor>& out) const {
    for (int i = 0; i < int(walkers_.size()); ++i) {
        const Walker& w = walkers_[i];
        if (!w.alive) continue;
        PlacedActor a;
        a.id = std::format("rua/{:02d}", i);
        a.modelId = models_[w.model].id;
        glm::vec2 p = glm::mix(w.prev, w.p, alpha);
        a.feet = {p.x, 0.f, p.y};
        a.yaw = w.prevYaw + std::remainder(w.yaw - w.prevYaw, tau) * alpha;
        a.scale = w.scale;
        a.cloth = w.cloth;
        a.crowd = true;
        a.face.mood = w.scared ? Mood::Fear : Mood::Neutral;
        a.face.gaze = w.fleeing ? Gaze::Ahead : (w.act == Act::Look ? Gaze::Player : Gaze::Free);
        if (w.streetGlance > 0.f && !w.scared && !w.fleeing) {
            const glm::vec2 toward = w.streetLook - p;
            if (const float length = glm::length(toward); length > .01f) {
                // O rig olha um ponto próximo na direção percebida; o alvo no mundo não muda.
                const glm::vec2 turn = toward * (2.f / length);
                a.attention = a.feet + glm::vec3(turn.x,1.35f * w.scale,turn.y);
                a.face.gaze = Gaze::Perceived;
            }
        }
        out.push_back(a);
    }
}

void Passersby::poses(float alpha, std::vector<ModelPose>& out) const {
    for (const Walker& w : walkers_) {
        if (!w.alive || !w.umbrella || w.wet < w.openDelay) continue;
        glm::vec2 p = glm::mix(w.prev, w.p, alpha);
        float yaw = w.prevYaw + std::remainder(w.yaw - w.prevYaw, tau) * alpha;
        glm::vec2 f{std::sin(yaw), std::cos(yaw)};
        ModelPose mp;
        mp.slot = uint32_t(w.umbrellaSlot);
        mp.position = {p.x + f.x * .1f, 1.18f * w.scale * models_[w.model].height / 1.7f, p.y + f.y * .1f};
        mp.rotation = glm::angleAxis(yaw, glm::vec3(0.f, 1.f, 0.f));
        out.push_back(mp);
    }
}

nlohmann::json Passersby::save() const {
    nlohmann::json walkers = nlohmann::json::array();
    for (const Walker& w : walkers_) walkers.push_back(walkerJson(w));
    return {{"seeded", seeded_}, {"counter", counter_}, {"walkers", walkers}};
}

void Passersby::restore(const nlohmann::json& data) {
    seeded_ = data.at("seeded").get<bool>();
    counter_ = data.at("counter").get<uint64_t>();
    walkers_.clear();
    for (const nlohmann::json& o : data.at("walkers")) walkers_.push_back(walkerFrom(o));
}
}  // namespace venn
