// Sonda do trânsito com pedestres: roda uma rede pequena e imprime um resumo em JSON.
// Entrada (stdin): city, bodies ([cx, cz, hx, hz, altura]: carros estacionados e postes), viewer, steps, hour, modo.
// Modos: "medida" (métricas), "determinismo" (duas execuções iguais), "salvar" (salvar e restaurar no meio).
#include "../../src/world/vg10.hpp"
#include "../../src/world/room.hpp"
#include "../../src/world/passersby.hpp"
#include "../../src/world/traffic.hpp"
#include <nlohmann/json.hpp>
#include <glm/geometric.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

using namespace venn;
using json = nlohmann::json;

namespace {
constexpr float dt = 1.f / 30.f;  // Passo fixo, igual ao jogo.
constexpr size_t fixedBodies = 4;  // Corpos de porta ficam antes dos estacionados, como em Room.

// Distância de um ponto à caixa girada; zero por dentro.
float boxDistance(glm::vec2 q, const Body& b) {
    glm::vec2 d = q - b.center;
    glm::vec2 ra{-b.axis.y, b.axis.x};
    float x = std::abs(glm::dot(d, b.axis)) - b.half.x;
    float y = std::abs(glm::dot(d, ra)) - b.half.y;
    return std::hypot(std::max(x, 0.f), std::max(y, 0.f));
}

Room makeRoom(const json& in) {
    Room room;
    vg10::layout(room);
    room.doors = 0;
    room.bodies.resize(fixedBodies);
    for (Body& b : room.bodies) b = {{1e4f, 1e4f}, {.1f, .1f}, {1, 0}, 0, 0};  // Longe da rede.
    for (const json& b : in.at("bodies")) room.bodies.push_back({{b[0], b[1]}, {b[2], b[3]}, {1, 0}, 0, b[4]});
    room.removed.resize(room.bodies.size());
    return room;
}

const std::vector<CharacterInfo>& cast() {
    static const std::vector<CharacterInfo> models{{"a", "a", 1.7f, .25f}, {"b", "b", 1.75f, .25f}};
    return models;
}

// Mundo completo: trânsito e pedestres sobre a mesma rede e os mesmos corpos.
struct World {
    City city;
    Room room;
    Traffic traffic;
    Passersby people;
    glm::vec2 viewer;
    Seen seen;

    World(const City& c, const json& in)
        : city(c), room(makeRoom(in)), traffic(city, room), people(city, room, cast()),
          viewer{in.at("viewer")[0].get<float>(), in.at("viewer")[1].get<float>()} {
        seen = [this](glm::vec3 p, float slack) { return glm::distance(glm::vec2(p.x, p.z), viewer) < 60.f + slack; };
    }
};

// Métricas acumuladas por um trecho de simulação.
struct Stats {
    int carHit = 0, pedHit = 0, poleHit = 0, stuck = 0;
    float idle = 0.f, maxWait = 0.f;
    size_t crowd = 0;
    double msCar = 0.0, msPed = 0.0;
    long steps = 0;
    std::vector<double> km;
    std::vector<uint8_t> alive;
    std::vector<float> waitRun;
};

void advance(World& w, Stats& s, int steps, float hour) {
    std::vector<Mover> movers;
    std::vector<Body> solids;
    for (int i = 0; i < steps; ++i) {
        movers.clear();
        w.people.movers(movers);
        auto t0 = std::chrono::steady_clock::now();
        w.traffic.step(dt, hour, movers, w.people.crosswalks(), w.viewer, w.seen);
        auto t1 = std::chrono::steady_clock::now();
        solids.clear();
        w.traffic.solids(solids);
        w.people.step(dt, hour, 0.f, w.viewer, {}, solids, &w.traffic, w.seen);
        auto t2 = std::chrono::steady_clock::now();
        s.msCar += std::chrono::duration<double, std::milli>(t1 - t0).count();
        s.msPed += std::chrono::duration<double, std::milli>(t2 - t1).count();
        ++s.steps;

        // Colisão: canto de caixa dentro de outra caixa, de poste ou de pedestre.
        movers.clear();
        w.people.movers(movers);
        s.crowd = std::max(s.crowd, movers.size());
        for (size_t x = 0; x < solids.size(); ++x) {
            const Body& car = solids[x];
            glm::vec2 side{-car.axis.y, car.axis.x};
            for (float e : {-1.f, 1.f})
                for (float f : {-1.f, 1.f}) {
                    glm::vec2 q = car.center + car.axis * (car.half.x * e) + side * (car.half.y * f);
                    for (size_t y = 0; y < solids.size(); ++y)
                        if (y != x && boxDistance(q, solids[y]) <= 0.f) ++s.carHit;
                    for (size_t y = fixedBodies; y < w.room.bodies.size(); ++y)
                        if (boxDistance(q, w.room.bodies[y]) <= 0.f) ++s.poleHit;
                }
            for (const Mover& m : movers)
                if (boxDistance(m.p, car) < m.radius - .02f) ++s.pedHit;
        }

        // Carro ativo anda; idle é o maior tempo parado agora.
        const auto cars = w.traffic.cars();
        if (s.km.size() < cars.size()) s.km.resize(cars.size(), 0.0);
        for (size_t k = 0; k < cars.size(); ++k)
            if (cars[k].active) s.km[k] += cars[k].speed * dt / 1000.0;
        s.idle = std::max(s.idle, w.traffic.idle());

        // Espera contínua de cada pedestre e travamento (morto por bloqueio prolongado).
        const auto walkers = w.people.walkers();
        if (s.alive.size() < walkers.size()) {
            s.alive.resize(walkers.size(), 0);
            s.waitRun.resize(walkers.size(), 0.f);
        }
        for (size_t k = 0; k < walkers.size(); ++k) {
            const Walker& p = walkers[k];
            if (s.alive[k] && !p.alive && p.blocked > 20.f) ++s.stuck;
            s.alive[k] = p.alive;
            if (!p.alive) {
                s.waitRun[k] = 0.f;
                continue;
            }
            bool waiting = p.blocked > 0.f || p.act == Act::Wait;
            s.waitRun[k] = waiting ? s.waitRun[k] + dt : 0.f;
            s.maxWait = std::max(s.maxWait, s.waitRun[k]);
        }
    }
}

json summary(const Stats& s, const World& w) {
    json km = json::array();
    for (double k : s.km) km.push_back(k);
    int active = 0;
    for (const auto& c : w.traffic.cars()) active += c.active ? 1 : 0;
    int alive = 0;
    for (const auto& p : w.people.walkers()) alive += p.alive ? 1 : 0;
    return {
        {"carHit", s.carHit}, {"pedHit", s.pedHit}, {"poleHit", s.poleHit}, {"stuck", s.stuck},
        {"idle", s.idle}, {"maxWait", s.maxWait}, {"crowd", s.crowd},
        {"msCar", s.steps ? s.msCar / s.steps : 0.0}, {"msPed", s.steps ? s.msPed / s.steps : 0.0},
        {"km", km}, {"active", active}, {"alive", alive},
    };
}

std::string digest(const World& w) { return w.traffic.save().dump() + w.people.save().dump(); }
}  // namespace

int main() {
    std::string text((std::istreambuf_iterator<char>(std::cin)), std::istreambuf_iterator<char>());
    json in = json::parse(text);
    City city = cityOf(in.at("city"));
    const int steps = in.at("steps").get<int>();
    const float hour = in.at("hour").get<float>();
    const std::string modo = in.at("modo").get<std::string>();

    json out;
    if (modo == "medida") {
        World w(city, in);
        Stats s;
        advance(w, s, steps, hour);
        out = summary(s, w);
    } else if (modo == "viagem") {
        World w(city, in);
        for (const auto& point : in.at("destinos")) {
            w.viewer = {point[0].get<float>(), point[1].get<float>()};
            Stats s;
            advance(w, s, steps, hour);
            auto result = summary(s, w);
            for (const auto& car : w.traffic.cars())
                if (car.active) result["distancias"].push_back(glm::distance(car.p, w.viewer));
            out.push_back(std::move(result));
        }
    } else if (modo == "determinismo") {
        World a(city, in), b(city, in);
        Stats sa, sb;
        advance(a, sa, steps, hour);
        advance(b, sb, steps, hour);
        out["same"] = digest(a) == digest(b);
    } else if (modo == "salvar") {
        World straight(city, in);
        Stats s1;
        advance(straight, s1, steps, hour);

        World first(city, in);
        Stats s2;
        advance(first, s2, steps / 2, hour);
        json saved = {{"traffic", first.traffic.save()}, {"people", first.people.save()}};
        World second(city, in);
        second.traffic.restore(saved["traffic"]);
        second.people.restore(saved["people"]);
        Stats s3;
        advance(second, s3, steps - steps / 2, hour);
        out["same"] = digest(straight) == digest(second);
    }
    std::cout << out.dump() << '\n';
}
