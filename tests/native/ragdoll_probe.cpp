// Banco de prova da queda física: derruba corpos do elenco em salas sintéticas e devolve o que cada queda fez.
// Compilado e conferido por test_ragdoll.py. Uso: probe elenco.vig pedido.json
#include "../../src/world/vg10.hpp"
#include "../../src/world/room.hpp"
#include "../../src/world/height_grid.hpp"
#include "../../src/actors/actors.hpp"
#include "../../src/world/navigation.hpp"
#include "../../src/physics/ragdoll.hpp"
#include "../../src/render/renderer.hpp"
#include <nlohmann/json.hpp>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iostream>

namespace {
using namespace venn;
using glm::vec3;
using glm::quat;
using ragdoll::Falls;
using ragdoll::Figure;
using ragdoll::Rig;
using Json = nlohmann::json;
using Poses = std::vector<ragdoll::Pose>;
using Clock = std::chrono::steady_clock;

constexpr float frame = 1.f / 60.f;
constexpr const char* who = "corpo";

vec3 vector(const Json& j) { return {j[0].get<float>(), j[1].get<float>(), j[2].get<float>()}; }
Json array(vec3 v) { return {v.x, v.y, v.z}; }
Poses copy(std::span<const ragdoll::Pose> p) { return {p.begin(), p.end()}; }
bool same(std::span<const ragdoll::Pose> a, std::span<const ragdoll::Pose> b) {
    return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size_bytes()) == 0;
}
float apart(std::span<const ragdoll::Pose> a, std::span<const ragdoll::Pose> b) {
    float far = 0;
    for (size_t j = 0; j < a.size(); ++j) far = std::max(far, glm::distance(a[j].origin, b[j].origin));
    return far;
}

// Um sólido cheio, para medir quanto a malha entra nele. `faces`: por onde se sai, em -x +x -y +y -z +z.
struct Solid { vec3 low, high; std::array<bool, 6> faces; };
struct Scene {
    Room room;
    View view{};
    std::vector<Solid> solids;
    vec3 feet{};
};
Scene build(const Json& item) {
    const auto kind = item.at("cenario").get<std::string>();
    Scene s;
    auto& room = s.room;
    vg10::layout(room);
    room.hasNavigation = true;
    const auto box = [&](vec3 low, vec3 high) {
        room.bodies.push_back({{(low.x + high.x) / 2, (low.z + high.z) / 2},
                               {(high.x - low.x) / 2, (high.z - low.z) / 2},
                               {1, 0}, low.y, high.y});
    };
    if (kind == "porta") {
        room.doors = 1;
        box({.55f, .015f, -.45f}, {.60f, 2.1f, .45f});
    }
    // Mesa, cadeira, tapete e rádio têm lugar fixo na lista; aqui ficam sob o piso.
    for (int i = 0; i < 4; ++i) box({-.01f, -.1f, -.01f}, {.01f, -.05f, .01f});
    room.zones.push_back({{-12, -12}, {12, 12}, 0, "sala"});
    room.slabs.push_back({{-12, -12}, {12, 12}, -.12f, 0});
    s.solids.push_back({{-20, -1, -20}, {20, 0, 20}, {false, false, false, true, false, false}});
    if (kind == "via-terreno") {
        room.zones.clear();
        room.slabs.clear();
        s.solids.clear();
        room.heightGrid = std::make_shared<HeightGrid>(HeightGrid{
            .origin = {-8, -8}, .spacing = 1, .nx = 16, .nz = 16,
            .heights = std::vector<float>(289, -2.f), .material = "solo",
            .roads = {{"prova", {{-8, 0}, {8, 0}}, {2, 2}, 4, false, {-12, -4}, {12, 4}}},
        });
        s.feet = {0, 2, 0};
    }
    if (kind == "parede") {
        box({.6f, 0, -6}, {.7f, 3, 6});
        s.solids.push_back({{.6f, 0, -6}, {.7f, 3, 6}, {true, true, false, true, true, true}});
    } else if (kind == "escada") {
        constexpr float from = 0, to = 3.6f;
        room.flights.push_back({{-.6f, .6f, from, to}, 0});
        room.zones.push_back({{-12, to}, {12, 12}, 3, "em cima"});
        room.slabs.push_back({{-12, to}, {12, 12}, 2.84f, 3});
        for (int i = 0; i < StairFlight::steps; ++i) {
            const float a = from + (to - from) * float(i) / StairFlight::steps,
                        b = from + (to - from) * float(i + 1) / StairFlight::steps;
            s.solids.push_back({{-.6f, 0, a}, {.6f, 3.f * float(i + 1) / StairFlight::steps, b},
                                {true, true, false, true, true, false}});
        }
        s.feet = {0, 0, 2.5f};
        s.feet.y = tread(room, {0, 3, 2.5f});
    }
    room.removed.assign(room.bodies.size(), 0);
    room.reindex();
    s.view.motion.fill({1, 0, 0, 0});
    if (kind == "porta" && item.value("aberta", false)) s.view.motion[0] = room.swung(0, 1.4f);
    return s;
}

// Maior profundidade de um ponto da malha dentro dos sólidos.
float inside(const Scene& scene, const Rig& rig, std::span<const ragdoll::Pose> pose) {
    float worst = 0;
    for (size_t j = 0; j < pose.size(); ++j) {
        const quat turn = pose[j].rotation * glm::conjugate(rig.rest[j].rotation);
        for (const vec3 q : rig.flesh[j]) {
            const vec3 p = pose[j].origin + turn * (q - rig.rest[j].origin);
            for (const auto& [low, high, faces] : scene.solids) {
                if (glm::any(glm::lessThan(p, low)) || glm::any(glm::greaterThan(p, high))) continue;
                float depth = 1e9f;
                for (int axis = 0; axis < 3; ++axis) {
                    if (faces[size_t(2 * axis)]) depth = std::min(depth, p[axis] - low[axis]);
                    if (faces[size_t(2 * axis + 1)]) depth = std::min(depth, high[axis] - p[axis]);
                }
                worst = std::max(worst, depth);
            }
        }
    }
    return worst;
}
// Menor dobra dos joelhos e cotovelos, em graus: 0 esticado, negativo para o lado errado.
float bend(const Rig& rig, std::span<const ragdoll::Pose> pose) {
    using namespace motion;
    struct Limb { uint32_t top, middle, tip; float toward; };
    float least = 1e9f;
    for (const auto [top, middle, tip, toward] :
         {Limb{RightHip, RightKnee, RightAnkle, -1}, Limb{LeftHip, LeftKnee, LeftAnkle, -1},
          Limb{RightShoulder, RightElbow, RightWrist, 1}, Limb{LeftShoulder, LeftElbow, LeftWrist, 1}}) {
        const uint32_t a = rig.roles[top], b = rig.roles[middle], c = rig.roles[tip];
        if (a == None || b == None || c == None) continue;
        const vec3 rest = glm::normalize(glm::cross(rig.rest[c].origin - rig.rest[b].origin, vec3{0, 0, toward}));
        const vec3 axis = pose[a].rotation * glm::conjugate(rig.rest[a].rotation) * rest;
        const vec3 u = glm::normalize(pose[b].origin - pose[a].origin),
                   v = glm::normalize(pose[c].origin - pose[b].origin);
        least = std::min(least, glm::degrees(std::atan2(glm::dot(glm::cross(u, v), axis), glm::dot(u, v))));
    }
    return least;
}
// Quanto as juntas se soltaram: a maior mudança de distância entre cada junta e a que a leva.
float loose(const Rig& rig, std::span<const ragdoll::Pose> from, std::span<const ragdoll::Pose> to) {
    float worst = 0;
    for (size_t j = 0; j < to.size(); ++j)
        if (const int32_t p = rig.parents[j]; p >= 0)
            worst = std::max(worst, std::abs(glm::distance(to[j].origin, to[size_t(p)].origin) -
                                             glm::distance(from[j].origin, from[size_t(p)].origin)));
    return worst;
}
bool finite(std::span<const ragdoll::Pose> pose) {
    return std::ranges::all_of(pose, [](const ragdoll::Pose& p) {
        return std::isfinite(glm::dot(p.origin, p.origin)) && std::isfinite(glm::dot(p.rotation, p.rotation));
    });
}

struct Stage {
    Actors& actors;
    std::string model;
    bool person;
    // Põe o corpo em cena num quadro.
    void frameAt(std::string_view id, vec3 feet, float yaw, float dt) {
        if (person) {
            PlacedActor actor;
            actor.id = id;
            actor.modelId = model;
            actor.feet = feet;
            actor.yaw = yaw;
            actors.animate(feet + vec3{0, 1.6f, 2}, dt, {}, std::span{&actor, 1});
        } else {
            CreaturePose pose;
            pose.id = id;
            pose.species = model;
            pose.feet = feet;
            pose.orientation = glm::angleAxis(yaw, vec3{0, 1, 0});
            actors.animate(feet + vec3{0, 1.6f, 2}, dt, {}, {}, nullptr, std::span{&pose, 1});
        }
    }
};
std::unique_ptr<Falls> again(const Json& saved, const Rig* rig, const Scene& scene) {
    auto falls = std::make_unique<Falls>();
    falls->load(saved, [&](std::string_view) { return rig; }, scene.room, scene.view);
    return falls;
}
int drop(Falls& falls, auto&& each) { // Quadros até assentar.
    int n = 0;
    for (; n < 480 && !falls.settled(who); ++n) {
        falls.advance(frame);
        each(n);
    }
    return n;
}

Json run(const Json& item, Actors& actors) {
    Scene scene = build(item);
    const auto model = item.at("modelo").get<std::string>();
    Stage stage{actors, model, actors.findCharacter(model) != nullptr};
    const float yaw = item.value("giro", 0.f);
    const vec3 velocity = item.contains("velocidade") ? vector(item["velocidade"]) : vec3{0.f};
    actors.setFalls(nullptr);
    actors.setGround([&](vec3 p) { return tread(scene.room, p); });
    const vec3 along{velocity.x, 0, velocity.z};
    for (int i = 40; i >= 0; --i) {
        vec3 feet = scene.feet - along * (float(i) * frame);
        if (!scene.room.flights.empty()) feet.y = tread(scene.room, {feet.x, 3.f, feet.z});
        stage.frameAt(who, feet, yaw, frame);
    }
    Json out{{"nome", item.at("nome")}};
    const bool road = item.at("cenario") == "via-terreno";
    auto figure = road ? actors.figure(model, scene.feet, quat{1, 0, 0, 0}) : actors.figure(who);
    if (!figure) return out["erro"] = "sem figura", out;
    // Um bicho qualquer: o mesmo esqueleto sem os papéis de gente, no tamanho pedido.
    Rig beast;
    const bool wild = item.contains("bicho");
    if (wild) actors.setGround({}); // Sai antes da volta, e a cena não vive depois daqui.
    if (wild) {
        const float size = item["bicho"].get<float>();
        beast = *figure->rig;
        beast.roles.fill(motion::None);
        for (auto& rest : beast.rest) rest.origin *= size;
        for (auto& points : beast.flesh)
            for (auto& p : points) p *= size;
        for (auto& p : figure->world) p.origin = scene.feet + (p.origin - scene.feet) * size;
        figure->rig = &beast;
    }
    const Rig& rig = *figure->rig;
    std::optional<ragdoll::Impulse> hit;
    if (item.contains("impulso")) {
        const auto& i = item["impulso"];
        const vec3 hips = figure->world[rig.roles[0] == motion::None ? rig.order[0] : rig.roles[0]].origin;
        hit = {hips + vector(i.at("ponto")), vector(i.at("direcao")), i.at("forca").get<float>()};
    }
    Falls falls;
    out["comecou"] = falls.start(who, *figure, velocity, scene.room, scene.view, hit);
    if (!falls.has(who)) return out;
    const Poses first = copy(falls.pose(who));
    out["parte_da_pose"] = apart(first, figure->world);
    out["dobra_inicial"] = bend(rig, first);
    out["dentro_inicial"] = inside(scene, rig, first);
    float deepest = 0, least = 1e9f, slack = 0, jump = 0;
    bool sane = true;
    Json middle;
    Poses halfway;
    const int frames = drop(falls, [&](int n) {
        const auto pose = falls.pose(who);
        sane = sane && finite(pose);
        deepest = std::max(deepest, inside(scene, rig, pose));
        least = std::min(least, bend(rig, pose));
        slack = std::max(slack, loose(rig, first, pose));
        if (!n) for (size_t j = 0; j < pose.size(); ++j)
            jump = std::max(jump, glm::distance(pose[j].origin, first[j].origin) - glm::length(velocity) * frame);
        if (n == 29) {
            middle = falls.save();
            halfway = copy(pose);
        }
    });
    const Poses last = copy(falls.pose(who));
    const Json final = falls.save();
    float low = 1e9f, high = -1e9f;
    for (const auto& p : last) {
        low = std::min(low, p.origin.y);
        high = std::max(high, p.origin.y);
    }
    out["assentou"] = falls.settled(who);
    out["tempo"] = float(frames) * frame;
    out["finito"] = sane;
    out["dentro"] = deepest;
    out["dentro_final"] = inside(scene, rig, last);
    out["dobra"] = least;
    out["folga"] = slack;
    out["tranco"] = jump;
    out["quadril"] = array(*falls.hips(who));
    if (road) return out;
    if (rig.roles[motion::Hips] != motion::None) {
        // Gente: a junta mais alta do tronco em repouso, e a coxa do rig para medir a altura em proporção dela.
        float chest = -1e9f, thigh = 0.f;
        for (uint32_t role = motion::Chest; role <= motion::Chest4; ++role) {
            const uint32_t j = rig.roles[role];
            if (j != motion::None && !figure->lost[j]) chest = std::max(chest, last[j].origin.y);
        }
        for (const auto [hip, knee] : {std::array{motion::RightHip, motion::RightKnee},
                                       std::array{motion::LeftHip, motion::LeftKnee}}) {
            const uint32_t a = rig.roles[hip], b = rig.roles[knee];
            if (a != motion::None && b != motion::None)
                thigh = std::max(thigh, glm::distance(rig.rest[a].origin, rig.rest[b].origin));
        }
        out["peito"] = chest;
        out["coxa"] = thigh;
    }
    out["alturas"] = {low, high};
    out["bytes"] = final.dump().size();

    Falls twin;
    twin.start(who, *figure, velocity, scene.room, scene.view, hit);
    drop(twin, [](int) {});
    out["repete"] = twin.save().dump() == final.dump();

    if (!middle.is_null()) {
        auto resumed = again(Json::parse(middle.dump()), &rig, scene);
        out["ida_e_volta"] = resumed->save().dump() == middle.dump() && same(resumed->pose(who), halfway);
        drop(*resumed, [](int) {});
        out["retoma"] = resumed->save().dump() == final.dump();
        out["desvio"] = apart(resumed->pose(who), last);
    }
    auto rested = again(Json::parse(final.dump()), &rig, scene);
    out["final_igual"] = rested->save().dump() == final.dump() && same(rested->pose(who), last);
    rested->advance(1.f);
    out["parado"] = same(rested->pose(who), last);

    if (wild) return out;
    // O elenco mostra a queda e, solto, volta a ficar de pé aos poucos.
    actors.setFalls(&falls);
    stage.frameAt(who, scene.feet, yaw, frame);
    const auto shown = actors.figure(who);
    out["mostra"] = shown ? apart(shown->world, last) : 1e9f;
    falls.release(who);
    out["solto"] = !falls.has(who);
    Poses before = last;
    float stride = 0;
    for (int i = 0; i < 90; ++i) {
        stage.frameAt(who, scene.feet, yaw, frame);
        const auto now = actors.figure(who);
        if (!now) break;
        stride = std::max(stride, apart(now->world, before));
        before = now->world;
    }
    out["volta"] = stride;
    out["de_pe"] = apart(before, figure->world);
    actors.setFalls(nullptr);
    actors.setGround({});
    return out;
}

Json cost(const Json& item, Actors& actors) {
    const Scene scene = build({{"cenario", "plano"}});
    Stage stage{actors, item.at("modelo").get<std::string>(), true};
    for (int i = 0; i < 40; ++i) stage.frameAt(who, {}, 0, frame);
    const auto figure = actors.figure(who).value();
    const auto since = [](Clock::time_point t) {
        return std::chrono::duration<double, std::micro>(Clock::now() - t).count();
    };
    Json out = Json::array();
    for (const int count : item.at("corpos").get<std::vector<int>>()) {
        Falls falls;
        auto t = Clock::now();
        for (int i = 0; i < count; ++i) {
            Figure one = figure;
            for (auto& p : one.world) p.origin += vec3{1.2f * float(i % 4), 0, 1.2f * float(i / 4)};
            falls.start(who + std::to_string(i), one, {0, 0, 1}, scene.room, scene.view);
        }
        const double begin = since(t) / count;
        double total = 0, worst = 0;
        int n = 0;
        const auto falling = [&] {
            for (int i = 0; i < count; ++i) if (!falls.settled(who + std::to_string(i))) return true;
            return false;
        };
        for (; falling() && n < 480; ++n) {
            t = Clock::now();
            falls.advance(frame);
            const double us = since(t);
            total += us;
            worst = std::max(worst, us);
        }
        t = Clock::now();
        for (int i = 0; i < 100; ++i) falls.advance(frame);
        out.push_back({{"corpos", count}, {"inicio_us", begin}, {"media_us", total / n}, {"pior_us", worst},
                       {"assentados_us", since(t) / 100}});
    }
    return out;
}

// O que a queda recusa, sem mudar o que já tinha.
Json refusals(const Json& item, Actors& actors) {
    const Scene scene = build({{"cenario", "plano"}});
    Stage stage{actors, item.at("modelo").get<std::string>(), true};
    for (int i = 0; i < 5; ++i) stage.frameAt(who, {}, 0, frame);
    const auto figure = actors.figure(who).value();
    Falls falls;
    Json out;
    out["repetido"] = falls.start(who, figure, {}, scene.room, scene.view)
                      && !falls.start(who, figure, {}, scene.room, scene.view);
    falls.advance(.2f);
    const Json good = falls.save();
    const auto refused = [&](auto&& spoil) {
        Json bad = good;
        spoil(bad["corpos"][0]);
        try {
            falls.load(bad, [&](std::string_view m) { return actors.rig(m); }, scene.room, scene.view);
            return false;
        } catch (const std::invalid_argument&) {
            return falls.save().dump() == good.dump();
        }
    };
    out["nulo"] = refused([](Json& c) { c["partes"][0][1] = nullptr; });
    out["modelo"] = refused([](Json& c) { c["modelo"] = "ninguem"; });
    out["junta_a_mais"] = refused([](Json& c) { c["ossos"].push_back(c["ossos"][0]); });
    out["parte_a_menos"] = refused([](Json& c) { c["partes"].erase(0); });
    out["sem_campo"] = refused([](Json& c) { c.erase("tempo"); });
    Rig small;
    small.model = "dois";
    small.parents = {-1, 0};
    small.order = {0, 1};
    small.rest.resize(2);
    small.flesh.resize(2);
    small.roles.fill(motion::None);
    out["poucas_juntas"] = !falls.start("dois", {&small, Poses(2), {0, 0}}, {}, scene.room, scene.view);
    // Criatura cujo corpo mudou no editor é pulada, sem lançar: o save segue sem o corpo.
    Rig beast = *figure.rig;
    beast.roles.fill(motion::None);
    Falls wild;
    wild.start(who, figure, {}, scene.room, scene.view);
    wild.advance(.2f);
    Json changed = wild.save();
    changed["corpos"][0]["ossos"].push_back(changed["corpos"][0]["ossos"][0]);
    Falls reloaded;
    try {
        reloaded.load(changed, [&](std::string_view) { return &beast; }, scene.room, scene.view);
        out["criatura_pulada"] = !reloaded.has(who) && reloaded.save()["corpos"].empty();
    } catch (const std::invalid_argument&) {
        out["criatura_pulada"] = false;
    }
    return out;
}
} // namespace

int main(int argc, char** argv) try {
    if (argc != 3) throw std::invalid_argument("uso: probe elenco.vig pedido.json");
    const Json request = Json::parse(std::ifstream(argv[2]));
    Actors actors(argv[1]);
    Json out{{"casos", Json::array()}};
    for (const auto& item : request.at("casos")) out["casos"].push_back(run(item, actors));
    if (request.contains("custo")) out["custo"] = cost(request["custo"], actors);
    if (request.contains("recusas")) out["recusas"] = refusals(request["recusas"], actors);
    std::cout << out.dump() << '\n';
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
