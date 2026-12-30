// Sonda de pedestres: lê um cenário em JSON na entrada e imprime métricas em JSON na saída.
#include "../../src/world/vg10.hpp"
#include "../../src/world/room.hpp"
#include "../../src/world/city.hpp"
#include "../../src/world/passersby.hpp"
#include <nlohmann/json.hpp>
#include <chrono>
#include <cmath>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>

using nlohmann::json;
using namespace venn;

namespace {
struct Car {
    glm::vec2 base, axis, half;
    float speed = 0.f, lo = 0.f, hi = 0.f, s = 0.f;
    int dir = 1;
    bool on = false;

    void advance(float dt) {
        if (!on) return;
        s += float(dir) * speed * dt;
        if (s > hi) { s = hi; dir = -1; }
        if (s < lo) { s = lo; dir = 1; }
    }
    Body body() const {
        return Body{base + axis * s, half, axis, 0.f, 1.5f};
    }
};

// Métricas acumuladas por um trecho de simulação.
struct Run {
    std::vector<uint8_t> prevAlive;
    std::vector<float> waitRun, prevWet;
    std::vector<uint8_t> opened;
    float maxWait = 0.f, minDist = 1e9f, openMin = 1e9f, openMax = 0.f;
    int overlapSteps = 0, stuck = 0, appear = 0, crossWithCar = 0, steps = 0, opens = 0;
    double ms = 0.0;
    long long acts[7] = {};
};

float carDistance(glm::vec2 q, const Body& b) {
    glm::vec2 d = q - b.center;
    glm::vec2 ra{-b.axis.y, b.axis.x};
    float x = std::abs(glm::dot(d, b.axis)) - b.half.x;
    float y = std::abs(glm::dot(d, ra)) - b.half.y;
    return std::hypot(std::max(x, 0.f), std::max(y, 0.f));
}

void advance(Passersby& p, Run& r, int n, float dt, float hour, float rain, glm::vec2 player, Car& car,
             const Seen& seen) {
    for (int step = 0; step < n; ++step) {
        car.advance(dt);
        std::vector<Body> cars;
        if (car.on) cars.push_back(car.body());

        auto t0 = std::chrono::steady_clock::now();
        p.step(dt, hour, rain, player, {}, cars, nullptr, seen);
        auto t1 = std::chrono::steady_clock::now();
        r.ms += std::chrono::duration<double, std::milli>(t1 - t0).count();
        r.steps++;

        auto ws = p.walkers();
        if (r.prevAlive.size() < ws.size()) {
            r.prevAlive.resize(ws.size(), 0);
            r.waitRun.resize(ws.size(), 0.f);
            r.prevWet.resize(ws.size(), 0.f);
            r.opened.resize(ws.size(), 0);
        }
        for (size_t i = 0; i < ws.size(); ++i) {
            const Walker& w = ws[i];
            bool pa = r.prevAlive[i];
            if (pa && !w.alive && w.blocked > 20.f) r.stuck++;
            if (!pa && w.alive) {
                if (seen(glm::vec3(w.p.x, 1.f, w.p.y), 1.f)) r.appear++;
                r.waitRun[i] = 0.f;
                r.opened[i] = 0;
            }
            r.prevAlive[i] = w.alive;
            if (!w.alive) {
                r.waitRun[i] = 0.f;
                continue;
            }
            r.acts[int(w.act)]++;
            bool waiting = w.blocked > 0.f || w.act == Act::Wait;
            r.waitRun[i] = waiting ? r.waitRun[i] + dt : 0.f;
            r.maxWait = std::max(r.maxWait, r.waitRun[i]);
            if (w.act == Act::Cross)
                for (const Body& b : cars)
                    if (carDistance(w.p, b) < 2.f) r.crossWithCar++;
            if (w.umbrella && w.wet >= w.openDelay && !r.opened[i]) {
                r.opened[i] = 1;
                r.opens++;
                r.openMin = std::min(r.openMin, w.wet);
                r.openMax = std::max(r.openMax, w.wet);
            }
        }
        for (size_t i = 0; i < ws.size(); ++i) {
            if (!ws[i].alive) continue;
            for (size_t j = i + 1; j < ws.size(); ++j) {
                if (!ws[j].alive) continue;
                float d = glm::distance(ws[i].p, ws[j].p);
                r.minDist = std::min(r.minDist, d);
                if (d < .5f) r.overlapSteps++;
            }
        }
    }
}

int aliveCount(const Passersby& p) {
    int n = 0;
    for (const Walker& w : p.walkers()) n += w.alive ? 1 : 0;
    return n;
}

json summary(const Run& r, const Passersby& p) {
    json acts = json::object();
    const char* names[] = {"walk", "wait", "cross", "pause", "window", "look", "flee"};
    for (int k = 0; k < 7; ++k) acts[names[k]] = r.acts[k];
    return {
        {"steps", r.steps},
        {"msPerStep", r.steps ? r.ms / r.steps : 0.0},
        {"alive", aliveCount(p)},
        {"overlapSteps", r.overlapSteps},
        {"minDist", r.minDist},
        {"maxWait", r.maxWait},
        {"stuck", r.stuck},
        {"appearInView", r.appear},
        {"crossWithCar", r.crossWithCar},
        {"opens", r.opens},
        {"openWetMin", r.openMin},
        {"openWetMax", r.openMax},
        {"acts", acts},
    };
}
}  // namespace

int main() {
    std::string text((std::istreambuf_iterator<char>(std::cin)), std::istreambuf_iterator<char>());
    json in = json::parse(text);
    City city = cityOf(in.at("city"));
    auto shared = std::make_shared<const City>(city);

    Room room;
    vg10::layout(room);
    room.city = shared;
    room.doors = 0;
    for (const json& b : in.at("bodies")) {
        Body body;
        body.center = {b.at("center")[0].get<float>(), b.at("center")[1].get<float>()};
        body.half = {b.at("half")[0].get<float>(), b.at("half")[1].get<float>()};
        body.axis = {b.at("axis")[0].get<float>(), b.at("axis")[1].get<float>()};
        body.bottom = b.at("bottom").get<float>();
        body.top = b.at("top").get<float>();
        room.bodies.push_back(body);
    }
    room.removed.assign(room.bodies.size(), 0);

    std::vector<CharacterInfo> models;
    for (const json& m : in.at("models"))
        models.push_back(CharacterInfo{m.at("id"), m.at("name"), m.at("height"), m.at("radius")});

    glm::vec2 player{in.at("player")[0].get<float>(), in.at("player")[1].get<float>()};
    glm::vec2 far{60, 60};  // Perto o bastante para a rua se encher, longe das calçadas.
    Car none;
    Car moving;
    if (in.contains("car")) {
        const json& c = in.at("car");
        moving.base = {c.at("base")[0].get<float>(), c.at("base")[1].get<float>()};
        moving.axis = {c.at("axis")[0].get<float>(), c.at("axis")[1].get<float>()};
        moving.half = {c.at("half")[0].get<float>(), c.at("half")[1].get<float>()};
        moving.speed = c.at("speed").get<float>();
        moving.lo = c.at("lo").get<float>();
        moving.hi = c.at("hi").get<float>();
        moving.on = true;
    }

    auto seenFrom = [](glm::vec2 at) {
        return Seen([at](glm::vec3 q, float r) { return glm::distance(glm::vec2(q.x, q.z), at) < 25.f + r; });
    };
    json out;

    // Meia hora: tráfego normal de pessoas, sem ninguém vendo.
    {
        Passersby p(city, room, models);
        Run r;
        Car c = none;
        advance(p, r, 18000, .1f, 14.f, 0.f, far, c, seenFrom(far));
        out["meia-hora"] = summary(r, p);
    }

    // Tiro: alarme em volta do jogador; 2 s depois ninguém a <20 m deve estar andando.
    {
        Passersby p(city, room, models);
        Run r;
        Car c = none;
        advance(p, r, 600, .1f, 14.f, 0.f, player, c, seenFrom(player));
        p.alarm(Threat{player, 20.f, true});
        advance(p, r, 20, .1f, 14.f, 0.f, player, c, seenFrom(player));
        int walking = 0, fleeing = 0;
        for (const Walker& w : p.walkers()) {
            if (!w.alive || glm::distance(w.p, player) >= 20.f) continue;
            if (w.act == Act::Walk) walking++;
            if (w.act == Act::Flee) fleeing++;
        }
        out["tiro"] = summary(r, p);
        out["tiro"]["walkingNear"] = walking;
        out["tiro"]["fleeingNear"] = fleeing;
    }

    // Chuva: guarda-chuvas abrem entre 2 e 6 s depois de molhar.
    {
        Passersby p(city, room, models);
        Run r;
        Car c = none;
        advance(p, r, 3000, .1f, 14.f, 1.f, far, c, seenFrom(far));
        out["chuva"] = summary(r, p);
    }

    // Madrugada: depois de um dia cheio, a hora 3 esvazia o bairro.
    {
        Passersby p(city, room, models);
        Run r;
        Car c = none;
        advance(p, r, 300, .1f, 14.f, 0.f, far, c, seenFrom(far));
        Run night;
        advance(p, night, 600, .1f, 3.f, 0.f, far, c, seenFrom(far));
        out["madrugada"] = summary(night, p);
    }

    // Cruzamento: um carro passa e volta na via; ninguém deve atravessar a menos de 2 m dele.
    if (in.contains("car")) {
        Passersby p(city, room, models);
        Run r;
        Car c = moving;
        advance(p, r, 3000, .1f, 14.f, 0.f, far, c, seenFrom(far));
        out["cruzamento"] = summary(r, p);
    }

    // Determinismo: duas execuções iguais devem dar o mesmo estado.
    {
        Passersby a(city, room, models), b(city, room, models);
        Run ra, rb;
        Car c1 = none, c2 = none;
        advance(a, ra, 3000, .1f, 14.f, 0.f, far, c1, seenFrom(far));
        advance(b, rb, 3000, .1f, 14.f, 0.f, far, c2, seenFrom(far));
        out["determinismo"] = {{"same", a.save().dump() == b.save().dump()}, {"alive", aliveCount(a)}};
    }

    // Salvar e restaurar: 300 + salvo + 300 deve dar o mesmo que 600 seguidos.
    {
        Passersby straight(city, room, models);
        Run rs;
        Car c1 = none;
        advance(straight, rs, 600, .1f, 14.f, 0.f, far, c1, seenFrom(far));

        Passersby first(city, room, models);
        Run r1;
        Car c2 = none;
        advance(first, r1, 300, .1f, 14.f, 0.f, far, c2, seenFrom(far));
        json saved = first.save();

        Passersby second(city, room, models);
        second.restore(saved);
        Run r2;
        Car c3 = none;
        advance(second, r2, 300, .1f, 14.f, 0.f, far, c3, seenFrom(far));
        out["salvar"] = {{"same", straight.save().dump() == second.save().dump()}, {"alive", aliveCount(second)}};
    }

    std::cout << out.dump() << "\n";
    return 0;
}
