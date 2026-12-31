// O caminho do jogo, sem GPU: a partida liga o pacote de animação, guarda o estado por NPC e Actors desenha a
// pose. Dois NPCs do elenco preparado usam o mesmo controlador; os clipes são sintéticos e levantam o quadril.
// Ligada aos objetos de engine/build, com as opções do jogo. Argumentos: elenco.vig e uma pasta temporária.
#include "../../src/actors/actors.hpp"
#include "../../src/animation/motion.hpp"
#include "../../src/gameplay/exploration.hpp"
#include "../../src/physics/ragdoll.hpp"
#include "../../src/render/renderer.hpp"

#include <glm/gtc/quaternion.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <tuple>
#include <cstdlib>
#include <fstream>
#include <iostream>

namespace {
using namespace venn;
using nlohmann::json;

void check(bool ok, const std::string& message) {
    if (ok) return;
    std::cerr << "FALHOU: " << message << '\n';
    std::exit(1);
}

// Dois clipes parados, iguais à pose de pé do modelo, com o quadril 0,2 m e 0,7 m acima.
void writePackage(const std::filesystem::path& folder, const Actors& actors, const std::string& model) {
    const ragdoll::Rig& rig = *actors.rig(model);
    const auto standing = actors.figure(model, glm::vec3{0.f}, glm::quat{1, 0, 0, 0});
    check(standing.has_value(), "modelo sem figura");
    std::ofstream data(folder / "animacao.bin", std::ios::binary);
    json clips;
    uint64_t offset = 0;
    for (const auto& [id, lift] : {std::pair{"baixo", .2f}, std::pair{"alto", .7f}}) {
        std::vector<float> frame;
        for (size_t j = 0; j < rig.parents.size(); ++j) {
            glm::vec3 origin = standing->world[j].origin;
            glm::quat turn = standing->world[j].rotation;
            if (const int parent = rig.parents[j]; parent >= 0) {
                const auto& up = standing->world[size_t(parent)];
                origin = glm::conjugate(up.rotation) * (origin - up.origin);
                turn = glm::conjugate(up.rotation) * turn;
            } else origin.y += lift;
            frame.insert(frame.end(), {origin.x, origin.y, origin.z, turn.x, turn.y, turn.z, turn.w});
        }
        clips[id] = {{"frames", 2}, {"offset", offset}};
        for (int i = 0; i < 2; ++i)
            data.write(reinterpret_cast<const char*>(frame.data()), std::streamsize(frame.size() * sizeof(float)));
        offset += 2 * frame.size() * sizeof(float);
    }
    json graph = json::parse(R"({"entry":"auto",
      "parameters":{"alto":{"type":"trigger"},"baixo":{"type":"trigger"},"voltar":{"type":"trigger"}},
      "states":{"auto":{"type":"auto"},"alto":{"type":"clip","clip":"alto"},"baixo":{"type":"clip","clip":"baixo"}}})");
    for (const char* state : {"alto", "baixo"})
        for (const auto& [from, to, when] : {std::tuple{"auto", state, state}, std::tuple{state, "auto", "voltar"}})
            graph["transitions"].push_back(
                {{"from", from}, {"to", to}, {"when", {{{"param", when}}}}, {"duration", .4}, {"curve", "linear"}});
    const json timing{{"duration", 1}, {"loop", true}};
    std::ofstream(folder / "animacao.json")
        << json{{"format", 1},
                {"clips", {{"baixo", timing}, {"alto", timing}}},
                {"controllers", {{"morador", graph}}},
                {"models", {{model, "morador"}}},
                {"poses", {{model, {{"parents", rig.parents}, {"clips", clips}}}}}};
}
// Locomoção por árvores de mistura no corpo desenhado. As passadas são sintéticas, por IK no rig do modelo: no apoio
// o pé recua em linha reta na velocidade do clipe; no balanço sai e chega parado em relação ao chão. Tudo que se mede
// sai de Actors::figure.
struct Gait { const char* id; float speed, degrees, duration; };
constexpr Gait Gaits[]{{"marcha", 1.f, 0.f, 1.f}, {"corrida", 1.7f, 0.f, .7f}, {"direita", .6f, 90.f, 1.f},
                       {"tras", .8f, 180.f, 1.f}, {"esquerda", .6f, 270.f, 1.f}};
constexpr float Lift = .08f;
constexpr uint32_t ClipFrames = 61;

std::pair<glm::vec3, glm::vec3> axes(const ragdoll::Rig& rig, const ragdoll::Figure& standing) {
    const auto at = [&](motion::Joint role) {
        check(rig.roles[role] != motion::None, "rig sem perna completa");
        return standing.world[rig.roles[role]].origin;
    };
    glm::vec3 right = at(motion::RightHip) - at(motion::LeftHip);
    right.y = 0.f;
    right = glm::normalize(right);
    const glm::vec3 forward = glm::cross(glm::vec3{0, 1, 0}, right);
    check(glm::dot(forward, at(motion::RightToe) - at(motion::RightAnkle)) > 0.f, "frente do rig");
    return {right, forward};
}

glm::quat between(glm::vec3 from, glm::vec3 to) {
    from = glm::normalize(from);
    to = glm::normalize(to);
    return glm::normalize(glm::quat(1.f + glm::dot(from, to), glm::cross(from, to)));
}

// Tornozelo na fase dada, em relação à pose de pé: quanto avança na direção da passada e quanto sobe.
std::pair<float, float> swing(const Gait& gait, float q) {
    const float reach = gait.speed * gait.duration * .5f; // Percurso do pé no apoio.
    if (q < .5f) return {reach * (.5f - 2.f * q), 0.f};
    const float x = 2.f * q - 1.f;
    return {2.f * reach * x * x * x * (10.f + x * (6.f * x - 15.f)) - reach * x - reach * .5f,
            Lift * .5f * (1.f - std::cos(2.f * std::numbers::pi_v<float> * x))};
}

glm::vec3 heading(const ragdoll::Rig& rig, const ragdoll::Figure& standing, const Gait& gait) {
    const auto [right, forward] = axes(rig, standing);
    const float radians = glm::radians(gait.degrees);
    return forward * std::cos(radians) + right * std::sin(radians);
}

// Quanto o quadril desce para as pernas deste rig alcançarem todas as passadas com 2% de folga.
float crouchFor(const ragdoll::Rig& rig, const ragdoll::Figure& standing) {
    float crouch = .02f;
    for (const Gait& gait : Gaits) {
        const glm::vec3 travel = heading(rig, standing, gait);
        for (const auto& [hipRole, kneeRole, ankleRole] :
             {std::tuple{motion::LeftHip, motion::LeftKnee, motion::LeftAnkle},
              std::tuple{motion::RightHip, motion::RightKnee, motion::RightAnkle}}) {
            const glm::vec3 hip = standing.world[rig.roles[hipRole]].origin;
            const glm::vec3 knee = standing.world[rig.roles[kneeRole]].origin;
            const glm::vec3 ankle = standing.world[rig.roles[ankleRole]].origin;
            const float length = .98f * (glm::distance(hip, knee) + glm::distance(knee, ankle));
            for (uint32_t i = 0; i < ClipFrames; ++i) {
                const auto [along, lift] = swing(gait, float(i) / float(ClipFrames - 1));
                const glm::vec3 to = ankle + travel * along + glm::vec3{0.f, lift, 0.f} - hip;
                const float flat = glm::length(glm::vec2{to.x, to.z});
                check(flat < length, "passada longa demais para a perna");
                crouch = std::max(crouch, -to.y - std::sqrt(length * length - flat * flat));
            }
        }
    }
    return crouch;
}

// Um quadro (translação local e quaternion por junta) da passada na fase dada; sem passada, a pose de pé.
std::vector<float> pose(const ragdoll::Rig& rig, const ragdoll::Figure& standing, const Gait* gait, float phase,
                        float crouch) {
    const size_t count = rig.parents.size();
    std::vector<glm::vec3> origin(count), place(count);
    std::vector<glm::quat> turn(count), facing(count);
    for (size_t j = 0; j < count; ++j) {
        origin[j] = standing.world[j].origin;
        turn[j] = standing.world[j].rotation;
        if (const int parent = rig.parents[j]; parent >= 0) {
            const auto& up = standing.world[size_t(parent)];
            origin[j] = glm::conjugate(up.rotation) * (origin[j] - up.origin);
            turn[j] = glm::conjugate(up.rotation) * turn[j];
        } else if (gait) origin[j].y -= crouch;
    }
    const auto solve = [&] {
        for (const uint32_t j : rig.order) {
            const int parent = rig.parents[j];
            place[j] = parent < 0 ? origin[j] : place[size_t(parent)] + facing[size_t(parent)] * origin[j];
            facing[j] = parent < 0 ? turn[j] : facing[size_t(parent)] * turn[j];
        }
    };
    const auto aim = [&](uint32_t joint, glm::quat wanted) {
        const int parent = rig.parents[joint];
        turn[joint] = parent < 0 ? wanted : glm::conjugate(facing[size_t(parent)]) * wanted;
        solve();
    };
    if (gait) {
        solve();
        const glm::vec3 forward = axes(rig, standing).second;
        const glm::vec3 travel = heading(rig, standing, *gait);
        for (const auto& [hipRole, kneeRole, ankleRole, offset] :
             {std::tuple{motion::LeftHip, motion::LeftKnee, motion::LeftAnkle, 0.f},
              std::tuple{motion::RightHip, motion::RightKnee, motion::RightAnkle, .5f}}) {
            const uint32_t hip = rig.roles[hipRole], knee = rig.roles[kneeRole], ankle = rig.roles[ankleRole];
            const auto [along, lift] = swing(*gait, std::fmod(phase + offset, 1.f));
            const glm::vec3 goal = standing.world[ankle].origin + travel * along + glm::vec3{0.f, lift, 0.f};
            const float upper = glm::distance(standing.world[hip].origin, standing.world[knee].origin);
            const float lower = glm::distance(standing.world[knee].origin, standing.world[ankle].origin);
            const float distance = glm::distance(goal, place[hip]);
            check(distance < upper + lower && distance > std::abs(upper - lower), "passada fora do alcance da perna");
            const glm::vec3 toward = (goal - place[hip]) / distance;
            const float cosine = std::clamp(
                (upper * upper + distance * distance - lower * lower) / (2.f * upper * distance), -1.f, 1.f);
            const glm::vec3 bend = glm::normalize(forward - toward * glm::dot(forward, toward));
            const glm::vec3 kneeAt =
                place[hip] + upper * (cosine * toward + std::sqrt(1.f - cosine * cosine) * bend);
            aim(hip, between(place[knee] - place[hip], kneeAt - place[hip]) * facing[hip]);
            aim(knee, between(place[ankle] - place[knee], goal - place[knee]) * facing[knee]);
            aim(ankle, standing.world[ankle].rotation);
        }
    }
    std::vector<float> frame;
    frame.reserve(count * 7);
    for (size_t j = 0; j < count; ++j)
        frame.insert(frame.end(), {origin[j].x, origin[j].y, origin[j].z, turn[j].x, turn[j].y, turn[j].z, turn[j].w});
    return frame;
}

void writeGaits(const std::filesystem::path& folder, const ragdoll::Rig& rig, const ragdoll::Figure& standing,
                const std::string& model) {
    std::filesystem::create_directory(folder);
    std::ofstream data(folder / "animacao.bin", std::ios::binary);
    json clips, timing;
    uint64_t offset = 0;
    const float crouch = crouchFor(rig, standing);
    std::cout << "passadas sintéticas: quadril " << crouch * 100.f << " cm abaixo da pose de pé\n";
    const auto add = [&](const char* id, const Gait* gait, float duration) {
        clips[id] = {{"frames", ClipFrames}, {"offset", offset}};
        timing[id] = {{"duration", duration}, {"loop", true}};
        for (uint32_t i = 0; i < ClipFrames; ++i) {
            const auto frame = pose(rig, standing, gait, float(i) / float(ClipFrames - 1), crouch);
            data.write(reinterpret_cast<const char*>(frame.data()), std::streamsize(frame.size() * sizeof(float)));
            offset += frame.size() * sizeof(float);
        }
    };
    add("repouso", nullptr, 2.f);
    for (const Gait& gait : Gaits) add(gait.id, &gait, gait.duration);
    json graph = json::parse(R"({"entry":"auto",
      "parameters":{"v":{"type":"float"},"d":{"type":"float"},"entrar":{"type":"trigger"},
                    "reta":{"type":"trigger"},"voltar":{"type":"trigger"}},
      "states":{"auto":{"type":"auto"},"plana":{"type":"blend2d","speed":"v","direction":"d"},
                "reta":{"type":"blend1d","speed":"v"}},
      "transitions":[{"from":"auto","to":"plana","when":[{"param":"entrar"}],"duration":0.3},
        {"from":"plana","to":"reta","when":[{"param":"reta"}],"duration":0.4,"sync":true},
        {"from":"reta","to":"plana","when":[{"param":"voltar"}],"duration":0.4,"sync":true}]})");
    json plane = json::array(), line = json::array();
    plane.push_back({{"speed", 0}, {"clip", "repouso"}});
    line.push_back({{"speed", 0}, {"clip", "repouso"}});
    for (const Gait& gait : Gaits) {
        plane.push_back({{"speed", gait.speed}, {"direction", gait.degrees}, {"clip", gait.id}});
        if (gait.degrees == 0.f) line.push_back({{"speed", gait.speed}, {"clip", gait.id}});
    }
    graph["states"]["plana"]["samples"] = plane;
    graph["states"]["reta"]["samples"] = line;
    std::ofstream(folder / "animacao.json")
        << json{{"format", 1},
                {"clips", timing},
                {"controllers", {{"andar", graph}}},
                {"models", {{model, "andar"}}},
                {"poses", {{model, {{"parents", rig.parents}, {"clips", clips}}}}}};
}

struct Window {
    float legs{}, body{}, slip{}, travel{}; // Maior giro por quadro (graus) e, no apoio, deslize e avanço (m).
    [[nodiscard]] float slide() const { return travel > 1e-3f ? 100.f * slip / travel : 0.f; } // cm/m
};

void locomotion(const char* package, const std::filesystem::path& folder) {
    Actors actors(package);
    const std::string model = actors.characters()[0].id;
    const ragdoll::Rig& rig = *actors.rig(model);
    const auto standing = *actors.figure(model, glm::vec3{0.f}, glm::quat{1, 0, 0, 0});
    writeGaits(folder, rig, standing, model);
    const auto [right, forward] = axes(rig, standing);
    Room room;
    PlacedActor walker;
    walker.id = "caminhante";
    walker.modelId = model;
    room.npcs.push_back(walker);
    Exploration player(room, View{{0, 1.6f, -3}, {0, 0, 1}});
    BanePose nobody{};
    nobody.visible = false;
    constexpr float dt = 1.f / 60.f, Acceleration = 2.f;
    player.animate(folder, dt);
    check(player.controller("caminhante") && player.controller("caminhante")->fire("entrar"), "caminhante vinculado");

    const uint32_t leftAnkle = rig.roles[motion::LeftAnkle], rightAnkle = rig.roles[motion::RightAnkle];
    std::vector<bool> leg(rig.parents.size());
    for (const motion::Joint role : {motion::LeftHip, motion::LeftKnee, motion::LeftAnkle, motion::RightHip,
                                     motion::RightKnee, motion::RightAnkle})
        leg[rig.roles[role]] = true;
    glm::vec2 velocity{0.f}; // (direita, frente), m/s: a trajetória é a mesma a cada execução.
    glm::vec3 feet{0.f};
    decltype(standing.world) last;
    Window window;
    const auto step = [&](glm::vec2 wanted) {
        const glm::vec2 change = wanted - velocity;
        const float length = glm::length(change);
        velocity = length > Acceleration * dt ? velocity + change / length * (Acceleration * dt) : wanted;
        auto* control = player.controller("caminhante");
        control->set("v", glm::length(velocity));
        if (glm::length(velocity) > 1e-4f) control->set("d", glm::degrees(std::atan2(velocity.x, velocity.y)));
        const glm::vec3 moved = (right * velocity.x + forward * velocity.y) * dt;
        feet += moved;
        player.animate(folder, dt);
        const auto live = player.npcs();
        std::vector<PlacedActor> placed(live.begin(), live.end());
        check(placed.size() == 1, "um caminhante");
        placed[0].feet = feet;
        actors.animate(feet + glm::vec3{0.f, 1.6f, -3.f}, dt, nobody, placed);
        const auto figure = actors.figure("caminhante");
        check(figure.has_value(), "caminhante sem corpo");
        const auto& now = figure->world;
        if (!last.empty()) {
            for (size_t j = 0; j < now.size(); ++j) {
                const float dot = std::min(1.f, std::abs(glm::dot(now[j].rotation, last[j].rotation)));
                const float degrees = glm::degrees(2.f * std::acos(dot));
                window.body = std::max(window.body, degrees);
                if (leg[j]) window.legs = std::max(window.legs, degrees);
            }
            // Apoio: o tornozelo mais baixo do corpo desenhado, o mesmo nos dois quadros.
            const auto support = [&](const auto& p) {
                return p[leftAnkle].origin.y <= p[rightAnkle].origin.y ? leftAnkle : rightAnkle;
            };
            if (const uint32_t foot = support(now); foot == support(last)) {
                const glm::vec3 slid = now[foot].origin - last[foot].origin;
                window.slip += glm::length(glm::vec2{slid.x, slid.z});
                window.travel += glm::length(moved);
            }
        }
        last = now;
    };
    const auto toward = [](float speed, float degrees) {
        const float radians = glm::radians(degrees);
        return speed * glm::vec2{std::sin(radians), std::cos(radians)};
    };
    const auto run = [&](float seconds, glm::vec2 wanted) {
        window = {};
        for (int i = 0; i < int(std::lround(seconds / dt)); ++i) step(wanted);
        return window;
    };
    const auto report = [](const char* name, const Window& w) {
        std::cout << "  " << name << ": pernas " << w.legs << " graus/quadro, corpo " << w.body
                  << " graus/quadro, apoio " << w.slide() << " cm/m\n";
    };

    run(1.f, {});
    const auto still = last;
    float feetDrift = 0.f, bodyDrift = 0.f;
    for (int i = 0; i < 120; ++i) {
        step({});
        for (size_t j = 0; j < last.size(); ++j)
            bodyDrift = std::max(bodyDrift, glm::distance(last[j].origin, still[j].origin));
        for (const uint32_t j : {leftAnkle, rightAnkle})
            feetDrift = std::max(feetDrift, glm::distance(last[j].origin, still[j].origin));
    }
    const Window start = run(.8f, toward(1.f, 0.f));
    const Window walk = run(2.f, toward(1.f, 0.f));
    const Window faster = run(.8f, toward(1.7f, 0.f));
    const Window sprint = run(2.f, toward(1.7f, 0.f));
    const Window middle = run(2.f, toward(1.35f, 0.f));
    const Window stop = run(1.5f, {});
    run(1.5f, toward(1.f, 0.f));
    const Window about = run(2.5f, toward(.8f, 180.f));
    window = {};
    for (int i = 0; i < 180; ++i) step(toward(.6f, 180.f + 180.f * float(i) * dt)); // Cruza a emenda.
    const Window spin = window;
    run(1.5f, toward(1.35f, 0.f));
    check(player.controller("caminhante")->fire("reta"), "gatilho reta");
    const Window into = run(1.f, toward(1.35f, 0.f));
    check(player.controller("caminhante")->state() == "reta", "troca sincronizada");
    check(player.controller("caminhante")->fire("voltar"), "gatilho voltar");
    const Window back = run(1.f, toward(1.35f, 0.f));

    std::cout << "locomoção desenhada (" << model << ", 60 Hz): repouso desloca os pés " << feetDrift * 100.f
              << " cm e o corpo " << bodyDrift * 100.f << " cm\n";
    const std::pair<const char*, const Window*> windows[]{
        {"partida", &start}, {"marcha pura 1,0", &walk}, {"aceleração", &faster}, {"corrida pura 1,7", &sprint},
        {"intermediária 1,35", &middle}, {"parada", &stop}, {"meia-volta", &about}, {"giro de direção", &spin},
        {"sync 2D para 1D", &into}, {"sync 1D para 2D", &back}};
    for (const auto& [name, w] : windows) report(name, *w);
    check(feetDrift < .005f, "pés andando em repouso");
    check(walk.travel > 1.f && walk.slide() < 3.f, "marcha pura desliza");
    check(sprint.travel > 2.f && sprint.slide() < 3.f, "corrida pura desliza");
    for (const auto& [name, w] : windows)
        check(w->legs <= 1.5f * sprint.legs, std::string{"salto de pose em "} + name);
}

// Camadas no caminho do jogo: a mesma caminhada sem controlador e com ele. O caminhante anda pela locomoção, leva o
// gravador do elenco na mão (PlacedActor::held), com os braços na pose de um clipe e o tronco curvado por uma camada
// aditiva, olhando para outro lugar; depois solta. Os clipes também dobram as pernas e descem o quadril: a máscara tem
// de os deixar de fora. Não prova inventário nem nó de gameplay: o campo é posto pela sonda.
constexpr int Unladen = 90, Laden = 180, Released = 120;
constexpr const char* Cargo = "gravador";
struct Shot {
    std::vector<ragdoll::Pose> world;
    std::array<glm::vec3, 2> palms{};
    std::optional<glm::vec3> grip; // A pega do aparelho como foi desenhado; vazio: nenhum corpo a mais.
    float head{};                  // Guinada da cabeça, em graus; positiva para a direita.
};

float degreesBetween(glm::quat a, glm::quat b) {
    return glm::degrees(2.f * std::acos(std::min(1.f, std::abs(glm::dot(a, b)))));
}

// A pose de pé com juntas giradas em volta do eixo direito do corpo (graus; positivo leva para a frente o que pende)
// e o quadril `crouch` metros abaixo.
std::vector<float> bent(const ragdoll::Rig& rig, const ragdoll::Figure& standing,
                        std::initializer_list<std::pair<motion::Joint, float>> turns, float crouch) {
    std::vector<float> frame = pose(rig, standing, nullptr, 0.f, 0.f);
    const glm::vec3 right = axes(rig, standing).first;
    for (const auto& [role, degrees] : turns) {
        const uint32_t j = rig.roles[role];
        check(j != motion::None && rig.parents[j] >= 0, "rig sem a junta da pose");
        const glm::quat above = standing.world[size_t(rig.parents[j])].rotation;
        float* v = frame.data() + size_t(j) * 7;
        const glm::quat turned = glm::normalize(glm::conjugate(above) * glm::angleAxis(glm::radians(degrees), right) *
                                                above * glm::quat{v[6], v[3], v[4], v[5]});
        v[3] = turned.x, v[4] = turned.y, v[5] = turned.z, v[6] = turned.w;
    }
    frame[size_t(rig.roles[motion::Hips]) * 7 + 1] -= crouch;
    return frame;
}

void writeLayers(const std::filesystem::path& folder, const ragdoll::Rig& rig, const ragdoll::Figure& standing,
                 const std::string& model) {
    const std::pair<const char*, std::vector<float>> poses[]{
        {"carga", bent(rig, standing,
                       {{motion::LeftShoulder, 35.f}, {motion::LeftElbow, 75.f}, {motion::RightShoulder, 35.f},
                        {motion::RightElbow, 75.f}, {motion::LeftKnee, -40.f}, {motion::RightHip, 30.f}}, .15f)},
        {"curvado", bent(rig, standing, {{motion::Chest, -10.f}, {motion::LeftHip, 25.f}}, .1f)},
        {"parado", pose(rig, standing, nullptr, 0.f, 0.f)}};
    std::ofstream data(folder / "animacao.bin", std::ios::binary);
    json timings, clips;
    uint64_t offset = 0;
    for (const auto& [id, frame] : poses) {
        timings[id] = {{"duration", 1}, {"loop", true}};
        clips[id] = {{"frames", 2}, {"offset", offset}};
        for (int i = 0; i < 2; ++i)
            data.write(reinterpret_cast<const char*>(frame.data()), std::streamsize(frame.size() * sizeof(float)));
        offset += 2 * frame.size() * sizeof(float);
    }
    const json graph = json::parse(R"({"entry":"auto","states":{"auto":{"type":"auto"}},
      "parameters":{"leva":{"type":"bool"}},
      "layers":[{"id":"carga","clip":"carga","mode":"override","param":"leva","mask":{"bracos":1}},
                {"id":"curvado","clip":"curvado","mode":"additive","param":"leva","mask":{"tronco":1},
                 "reference":{"clip":"parado"}}]})");
    std::ofstream(folder / "animacao.json")
        << json{{"format", 1}, {"clips", timings}, {"controllers", {{"carregador", graph}}},
                {"models", {{model, "carregador"}}},
                {"poses", {{model, {{"parents", rig.parents}, {"clips", clips}}}}}};
}

std::vector<Shot> carried(const char* package, const std::filesystem::path& folder, bool controlled) {
    Actors actors(package);
    const std::string model = actors.characters()[0].id;
    const ragdoll::Rig& rig = *actors.rig(model);
    const auto standing = *actors.figure(model, glm::vec3{0.f}, glm::quat{1, 0, 0, 0});
    const auto [right, forward] = axes(rig, standing);
    const uint32_t head = rig.roles[motion::Head];
    const glm::vec3 face = glm::conjugate(standing.world[head].rotation) * forward;
    const HeldInfo* cargo = actors.held(Cargo);
    check(cargo, "o elenco preparado não tem o aparelho");
    Room room;
    PlacedActor walker;
    walker.id = "caminhante";
    walker.modelId = model;
    room.npcs.push_back(walker);
    Exploration player(room, View{{0, 1.6f, -3}, {0, 0, 1}});
    BanePose nobody{};
    nobody.visible = false;
    constexpr float dt = 1.f / 60.f;
    std::vector<Shot> shots;
    glm::vec3 feet{0.f};
    float speed = 0.f;
    for (int i = 0; i < Unladen + Laden + Released; ++i) {
        const bool holding = i >= Unladen && i < Unladen + Laden;
        speed = std::min(1.f, speed + 2.f * dt);
        feet += forward * speed * dt;
        if (auto* control = player.controller("caminhante"))
            check(control->set("leva", float(holding)), "peso das camadas");
        player.animate(folder, dt);
        check(bool(player.controller("caminhante")) == controlled, "vínculo do caminhante");
        const auto live = player.npcs();
        std::vector<PlacedActor> placed(live.begin(), live.end());
        check(placed.size() == 1, "um caminhante");
        placed[0].feet = feet;
        placed[0].face.gaze = Gaze::Player;
        if (holding && controlled) placed[0].held = Cargo;
        // Olha para a esquerda enquanto carrega; depois de soltar, o alvo passa para o outro lado.
        const float side = i < Unladen + Laden ? -2.f : 2.f;
        actors.animate(feet + forward * 1.2f + right * side + glm::vec3{0.f, 1.6f, 0.f}, dt, nobody, placed);
        const auto figure = actors.figure("caminhante");
        const auto palms = actors.palms("caminhante");
        check(figure && palms, "caminhante sem corpo ou mãos");
        const glm::vec3 look = figure->world[head].rotation * face;
        std::optional<glm::vec3> grip;
        const auto bodies = actors.bodies();
        check(bodies.size() == (holding && controlled ? 2u : 1u), "corpos desenhados: " + std::to_string(bodies.size()));
        if (bodies.size() == 2) {
            const auto& item = bodies[1];
            check(item.deformation.count && item.deformation.count < bodies[0].deformation.count &&
                      (item.bands[0] || item.bands[1] || item.bands[2]),
                  "o aparelho não foi desenhado");
            // Linhas da transformação da única junta dele.
            const glm::mat3x4& joint = actors.palette()[item.deformation.palette];
            grip = item.deformation.origin + glm::vec3{joint[0].w, joint[1].w, joint[2].w} +
                   glm::transpose(glm::mat3(joint)) * cargo->main.grip;
        }
        shots.push_back({figure->world, *palms, grip,
                         glm::degrees(std::atan2(glm::dot(look, right), glm::dot(look, forward)))});
    }
    return shots;
}

struct ExpressionShot {
    Expression expression{};
    glm::vec3 gaze{};
    std::array<ragdoll::Pose, 6> joints{};
    bool footIk{};
    std::array<float, 2> footContact{}, weights{};
};

void expressionLayers(const char* package, const std::filesystem::path& folder, const std::string& model) {
    const auto bank = animation::loadBank(folder);
    check(bool(bank), "banco das camadas ausente");
    const auto& poses = bank->models.at(model);
    json graph = json::parse(R"({"entry":"auto","states":{"auto":{"type":"auto"}},
      "parameters":{"mais":{"type":"bool"},"menos":{"type":"bool"}},
      "layers":[
        {"id":"mais","clip":"parado","reference":{"clip":"parado"},"mode":"additive",
         "param":"mais","mask":{"tronco":1},"fade":0.20,
         "adjustments":{"dor":1,"alegria":0.8,"medo":1,"raiva":-1,"sobrancelha":0.4,"respiracao":1.5}},
        {"id":"menos","clip":"parado","reference":{"clip":"parado"},"mode":"additive",
         "param":"menos","mask":{"tronco":1},"fade":0.20,
         "adjustments":{"dor":-0.8,"alegria":0.8,"medo":0.5,"raiva":-0.75,"sobrancelha":-0.25,"respiracao":-1.25}}]})");
    const json clips{{"parado", {{"duration", 1}, {"loop", true}}}};
    const auto definition = animation::compile(json{{"expressao", graph}}, clips, "expressao");
    for (auto& layer : graph["layers"]) layer["adjustments"].erase("respiracao");
    const auto faceDefinition = animation::compile(json{{"expressao", graph}}, clips, "expressao");

    const auto capture = [&](float life, bool controlled, bool faceOnly, bool distant, bool detachOnFall = false) {
        Actors actors(package);
        actors.setResidentPosePolicy(distant, false);
        const auto& rig = *actors.rig(model);
        const auto standing = *actors.figure(model, glm::vec3{0.f}, glm::quat{1, 0, 0, 0});
        const auto [right, forward] = axes(rig, standing);
        uint32_t root = rig.roles[motion::Hips];
        check(root != motion::None, "rig sem quadril para expressão");
        while (rig.parents[root] >= 0) root = uint32_t(rig.parents[root]);
        const std::array joints{rig.roles[motion::Hips], rig.roles[motion::LeftAnkle],
                                rig.roles[motion::RightAnkle], rig.roles[motion::Chest], rig.roles[motion::Head], root};
        for (const auto j : joints) check(j != motion::None, "rig sem junta para expressão");
        animation::Instance instance(faceOnly ? faceDefinition : definition);
        PlacedActor walker;
        walker.id = "caminhante";
        walker.modelId = model;
        walker.face.life = life;
        walker.face.mood = Mood::Pain;
        walker.face.amount = .4f;
        walker.face.gaze = Gaze::Player;
        walker.talk = .7f;
        walker.mouth = Utterance{.6f, .3f, .4f, .5f, true};
        BanePose nobody{};
        nobody.visible = false;
        std::vector<ExpressionShot> shots;
        Expression evaluated{};
        bool hasEvaluated = false, reusedActive = false;
        const auto step = [&](int tick, float dt, ResidentMotion motion, bool enabled) {
            check(instance.set("mais", float(enabled && (tick >= 8 && tick < 28 || tick >= 56))) &&
                  instance.set("menos", float(enabled && (tick >= 18 && tick < 38 || tick >= 56))),
                  "parâmetros de expressão");
            instance.step(dt);
            if (controlled && !(detachOnFall && tick >= 60))
                walker.controller = {instance.sources(), &poses, instance.boneLayers()};
            else walker.controller = {};
            walker.motion = motion;
            walker.feet = forward * (.05f * float(std::min(tick + 1, 56)));
            const float side = tick <= 25 ? -2.f : 2.f;
            const glm::vec3 viewer = walker.feet + forward * (distant ? -40.f : 1.2f) + right * side +
                                     glm::vec3{0.f, 1.6f, 0.f};
            actors.animate(viewer, dt, nobody, std::span{&walker, size_t(1)});
            const auto figure = actors.figure(walker.id);
            const auto debug = actors.motionDebug(walker.id);
            check(figure && debug && actors.bodies().size() == 1, "corpo de expressão ausente");
            ExpressionShot shot;
            shot.expression = actors.bodies()[0].deformation.expression;
            shot.gaze = actors.bodies()[0].deformation.gaze;
            shot.footIk = debug->footIk;
            shot.footContact = debug->footContact;
            for (size_t i = 0; i < joints.size(); ++i) shot.joints[i] = figure->world[joints[i]];
            for (size_t i = 0; i < shot.weights.size(); ++i) shot.weights[i] = instance.boneLayers()[i].weight;
            if (distant) {
                if (debug->poseEvaluated) {
                    evaluated = shot.expression;
                    hasEvaluated = true;
                } else {
                    check(hasEvaluated && shot.expression == evaluated, "reuso mudou a expressão publicada");
                    reusedActive |= shot.weights[0] > 0.f || shot.weights[1] > 0.f;
                }
            }
            shots.push_back(shot);
        };
        for (int i = 0; i < 56; ++i) step(i, distant ? .025f : .05f, ResidentMotion::Auto, controlled);
        if (distant) check(reusedActive, "nenhum reuso com camada ativa");
        if (!distant && !faceOnly && life == .75f) {
            for (int i = 0; i < 4; ++i) step(56 + i, .05f, ResidentMotion::Auto, controlled);
            for (const auto motion : {ResidentMotion::Fall, ResidentMotion::Die, ResidentMotion::Carried})
                for (int i = 0; i < 8; ++i) step(60 + i, .05f, motion, controlled);
        }
        return shots;
    };

    const auto base = capture(.75f, false, false, false);
    const auto breathless = capture(0.f, false, false, false);
    const auto full = capture(.75f, true, false, false);
    const auto faceOnly = capture(.75f, true, true, false);
    capture(.75f, true, false, true);
    constexpr std::array face{Shape::Pain, Shape::Joy, Shape::Fear, Shape::Anger, Shape::Brow};
    constexpr std::array<float, 5> more{1.f, .8f, 1.f, -1.f, .4f};
    constexpr std::array<float, 5> less{-.8f, .8f, .5f, -.75f, -.25f};
    const auto angle = [](glm::quat chest, glm::quat without) {
        const glm::quat rel = chest * glm::conjugate(without);
        return 2.f * std::atan2(glm::length(glm::vec3{rel.x, rel.y, rel.z}), std::abs(rel.w));
    };
    float peak = 0.f, talk = 0.f, headTurn = 0.f;
    for (size_t i = 0; i < 56; ++i) {
        const auto& a = base[i];
        const auto& b = full[i];
        const auto& c = faceOnly[i];
        const float wm = b.weights[0], wn = b.weights[1];
        const auto expectedWeight = [i](int start, int end) {
            return std::clamp(std::min(float(int(i) - start + 1), float(end + 3 - int(i))) * .25f, 0.f, 1.f);
        };
        check(std::abs(wm - expectedWeight(8, 28)) < 1e-5f &&
              std::abs(wn - expectedWeight(18, 38)) < 1e-5f, "rampa de expressão");
        for (size_t j = 0; j < face.size(); ++j) {
            const auto channel = size_t(face[j]);
            const float expected = std::clamp(a.expression[channel] + wm * more[j] + wn * less[j], 0.f, 1.f);
            check(std::abs(b.expression[channel] - expected) < 1e-5f &&
                  std::abs(c.expression[channel] - expected) < 1e-5f, "composição facial");
        }
        for (const Shape shape : {Shape::Talk, Shape::Round, Shape::Wide, Shape::Shut, Shape::Blink,
                                  Shape::LookUp, Shape::LookDown})
            check(std::abs(a.expression[size_t(shape)] - c.expression[size_t(shape)]) < 1e-5f &&
                  (shape == Shape::LookUp || shape == Shape::LookDown ||
                   std::abs(a.expression[size_t(shape)] - b.expression[size_t(shape)]) < 1e-5f),
                  "fala, piscada ou olhar mudaram");
        talk = std::max(talk, a.expression[size_t(Shape::Talk)]);
        check(glm::distance(a.gaze, c.gaze) < 1e-5f &&
              degreesBetween(a.joints[4].rotation, c.joints[4].rotation) < .1f, "olhar mudou");
        headTurn = std::max(headTurn, degreesBetween(a.joints[4].rotation, base[0].joints[4].rotation));
        for (const size_t j : {size_t(0), size_t(1), size_t(2), size_t(5)})
            check(glm::distance(a.joints[j].origin, b.joints[j].origin) < 1e-4f &&
                  degreesBetween(a.joints[j].rotation, b.joints[j].rotation) < .1f, "apoio mudou");
        check(a.footIk == b.footIk && a.footContact == b.footContact, "IK mudou");
        const float baseAngle = angle(a.joints[3].rotation, breathless[i].joints[3].rotation);
        const float fullAngle = angle(b.joints[3].rotation, breathless[i].joints[3].rotation);
        peak = std::max(peak, baseAngle);
        const float amplitude = std::clamp(.75f + 1.5f * wm - 1.25f * wn, 0.f, 1.5f);
        check(std::abs(fullAngle - baseAngle * amplitude / .75f) < 1e-4f, "amplitude de respiração");
    }
    check(peak > .002f && talk > 0.f && headTurn > 1.f &&
          degreesBetween(base[25].joints[4].rotation, base[55].joints[4].rotation) > 1.f,
          "respiração, fala ou troca de olhar ausente");
    check(full[8].weights[0] == .25f && full[11].weights[0] == 1.f &&
          full[28].weights[0] == .75f && full[31].weights[0] == 0.f, "subida e retorno da camada");
    check(std::abs(base[21].expression[size_t(Shape::Pain)] - .4f) < .1f &&
          std::abs(full[21].expression[size_t(Shape::Pain)] - .6f) < .1f &&
          full[21].expression[size_t(Shape::Joy)] == 1.f &&
          full[21].expression[size_t(Shape::Fear)] == 1.f &&
          full[21].expression[size_t(Shape::Anger)] == 0.f, "oposição e saturação faciais");
    // O olhar suavizado guarda a inclinação anterior do peito. Até a queda, os dois percursos precisam ser iguais.
    const auto detached = capture(.75f, true, false, false, true);
    for (size_t i = 60; i < full.size(); ++i)
        check(detached[i].expression == full[i].expression &&
              degreesBetween(detached[i].joints[3].rotation, full[i].joints[3].rotation) < .1f,
              "camada afetou queda, morte ou transporte");
    std::cout << "ok: ajustes aditivos de rosto e respiração no corpo desenhado\n";
}

void layered(const Actors& actors, const char* package, const std::filesystem::path& folder) {
    const std::string model = actors.characters()[0].id;
    const ragdoll::Rig& rig = *actors.rig(model);
    std::filesystem::create_directories(folder / "com");
    writeLayers(folder / "com", rig, *actors.figure(model, glm::vec3{0.f}, glm::quat{1, 0, 0, 0}), model);
    const auto plain = carried(package, folder / "sem", false); // Sem animacao.json: o caminho sem controlador.
    const auto with = carried(package, folder / "com", true);

    // Apoio: quadril, o que fica acima dele na hierarquia e as duas pernas.
    std::vector<uint32_t> support;
    for (int32_t j = int32_t(rig.roles[motion::Hips]); j >= 0; j = rig.parents[size_t(j)]) support.push_back(uint32_t(j));
    for (const motion::Joint role : {motion::LeftHip, motion::LeftKnee, motion::LeftAnkle, motion::LeftToe,
                                     motion::RightHip, motion::RightKnee, motion::RightAnkle, motion::RightToe})
        if (rig.roles[role] != motion::None) support.push_back(rig.roles[role]);
    float legMoved = 0.f, legTurned = 0.f;
    for (size_t i = 0; i < with.size(); ++i)
        for (const uint32_t j : support) {
            legMoved = std::max(legMoved, glm::distance(with[i].world[j].origin, plain[i].world[j].origin));
            legTurned = std::max(legTurned, degreesBetween(with[i].world[j].rotation, plain[i].world[j].rotation));
        }
    check(legMoved < 1e-4f && legTurned < .1f, "as camadas mexeram no apoio: " + std::to_string(legMoved) + " m, " +
                                                   std::to_string(legTurned) + " graus");

    const size_t hand = actors.held(Cargo) && actors.held(Cargo)->left ? 0 : 1;
    const uint32_t elbow = rig.roles[hand ? motion::RightElbow : motion::LeftElbow], chest = rig.roles[motion::Chest];
    const auto differs = [&](size_t i, uint32_t j) {
        return degreesBetween(with[i].world[j].rotation, plain[i].world[j].rotation);
    };
    float grip = 0.f, raised = 10.f, arm = 180.f, leanLeast = 180.f, leanMost = 0.f, headLeft = -180.f;
    for (size_t i = Unladen; i < Unladen + Laden; ++i)
        grip = std::max(grip, glm::distance(with[i].palms[hand], *with[i].grip));
    for (size_t i = Unladen + 30; i < Unladen + Laden; ++i) {
        raised = std::min(raised, glm::distance(with[i].palms[hand], plain[i].palms[hand]));
        arm = std::min(arm, differs(i, elbow));
        leanLeast = std::min(leanLeast, differs(i, chest));
        leanMost = std::max(leanMost, differs(i, chest));
        headLeft = std::max(headLeft, with[i].head);
    }
    check(grip < .002f, "o aparelho desenhado está fora da palma: " + std::to_string(grip) + " m");
    check(arm > 20.f && raised > .1f, "o braço não tomou a pose da camada: " + std::to_string(arm) + " graus, " +
                                         std::to_string(raised) + " m");
    check(leanLeast > 8.f && leanMost < 12.f, "a aditiva soma 10 graus ao tronco: " + std::to_string(leanLeast) +
                                                  " a " + std::to_string(leanMost));
    check(headLeft < -25.f, "a cabeça não olha para o alvo à esquerda: " + std::to_string(headLeft));

    const size_t release = Unladen + Laden;
    check(differs(release, elbow) > .5f * arm, "a camada saiu de um salto");
    float jump = 0.f;
    for (size_t i = release; i < release + 30; ++i)
        for (size_t j = 0; j < with[i].world.size(); ++j)
            jump = std::max(jump, degreesBetween(with[i].world[j].rotation, with[i - 1].world[j].rotation));
    check(jump < 20.f, "salto ao soltar: " + std::to_string(jump) + " graus num quadro");
    float leftTurned = 0.f, leftMoved = 0.f, palmLeft = 0.f;
    for (size_t i = release + 60; i < with.size(); ++i) {
        for (size_t j = 0; j < with[i].world.size(); ++j) {
            leftTurned = std::max(leftTurned, differs(i, uint32_t(j)));
            leftMoved = std::max(leftMoved, glm::distance(with[i].world[j].origin, plain[i].world[j].origin));
        }
        for (size_t side = 0; side < 2; ++side)
            palmLeft = std::max(palmLeft, glm::distance(with[i].palms[side], plain[i].palms[side]));
    }
    check(leftTurned < .5f && leftMoved < .005f, "depois de solto, a pose não volta à de quem não carregou: " +
                                                     std::to_string(leftTurned) + " graus, " +
                                                     std::to_string(leftMoved) + " m");
    check(palmLeft < .005f, "a mão ficou onde carregava: " + std::to_string(palmLeft) + " m");
    check(with.back().head > 25.f, "a cabeça ficou no alvo antigo: " + std::to_string(with.back().head));

    std::cout << "ok: camadas no corpo desenhado: apoio difere " << legMoved * 100.f << " cm e " << legTurned
              << " graus; aparelho desenhado a " << grip * 100.f << " cm da palma; braço " << arm << " graus e palma "
              << raised * 100.f << " cm fora da referência; aditiva "
              << leanLeast << " a " << leanMost << " graus; cabeça " << headLeft << " graus; soltura até " << jump
              << " graus/quadro, resto " << leftTurned << " graus e " << leftMoved * 100.f << " cm, palmas a "
              << palmLeft * 100.f << " cm da referência, cabeça " << with.back().head << " graus\n";
    expressionLayers(package, folder / "com", model);
}
} // namespace

int main(int argc, char** argv) try {
    check(argc == 3, "uso: elenco.vig pasta");
    const std::filesystem::path folder = argv[2];
    Actors actors(argv[1]);
    check(!actors.characters().empty(), "elenco sem personagens");
    const std::string model = actors.characters()[0].id;
    check(actors.rig(model) != nullptr, "personagem sem rig");
    size_t root = 0;
    while (actors.rig(model)->parents[root] >= 0) ++root;
    writePackage(folder, actors, model);

    Room room; // Vazio: sem portas, móveis nem piso além do plano do chão.
    for (const auto& [id, x] : {std::pair{"ana", -.8f}, std::pair{"bia", .8f}}) {
        PlacedActor npc;
        npc.id = id;
        npc.modelId = model;
        npc.feet = {x, 0.f, 0.f};
        room.npcs.push_back(npc);
    }
    const View view{{0, 1.6f, -3}, {0, 0, 1}};
    Exploration player(room, view);
    BanePose nobody{};
    nobody.visible = false;
    constexpr float dt = 1.f / 60.f;
    const auto run = [&](float seconds) {
        for (int i = 0; i < int(std::lround(seconds / dt)); ++i) {
            player.animate(folder, dt);
            actors.animate(view.eye, dt, nobody, player.npcs());
        }
    };
    const auto hip = [&](const char* id) {
        const auto figure = actors.figure(id);
        check(figure.has_value(), std::string{"sem corpo desenhado: "} + id);
        return figure->world[root].origin.y;
    };

    for (const auto& npc : player.npcs()) check(!npc.controller.poses, "sem ligar, o NPC segue como antes");
    run(1.f);
    check(player.controller("ana") && player.controller("bia") && !player.controller("ninguem"), "vínculo por modelo");
    check(player.controller("ana")->definition() == player.controller("bia")->definition(), "definição partilhada");
    const float anaAuto = hip("ana"), biaAuto = hip("bia");

    check(player.controller("ana")->fire("alto"), "gatilho");
    run(.2f);
    const float middle = hip("ana") - anaAuto;
    check(middle > .15f && middle < .65f, "no meio da mistura o quadril está entre as duas poses: " + std::to_string(middle));
    run(1.f);
    const float anaHigh = hip("ana");
    check(player.controller("ana")->state() == "alto" && anaHigh - anaAuto > .5f, "A toca o clipe");
    check(player.controller("bia")->state() == "auto" && std::abs(hip("bia") - biaAuto) < .08f, "B não mudou");

    // Fora de cena o estado continua: escondida, Bia recebe o gatilho e volta já no fim da mistura.
    player.show("bia", false);
    player.controller("bia")->fire("baixo");
    run(1.f);
    check(!actors.figure("bia"), "Bia não é desenhada");
    check(player.controller("bia")->state() == "baixo" && player.controller("bia")->sources().size() == 1,
          "o estado avançou sem corpo");
    player.show("bia", true);
    run(dt);
    const float apart = hip("ana") - hip("bia");
    check(std::abs(apart - .5f) < .01f, "clipes diferentes no mesmo quadro: " + std::to_string(apart));

    player.controller("ana")->fire("voltar");
    player.controller("bia")->fire("voltar");
    run(1.5f);
    check(player.controller("ana")->state() == "auto" && player.controller("bia")->state() == "auto", "retorno");
    check(std::abs(hip("ana") - anaAuto) < .08f && std::abs(hip("bia") - biaAuto) < .08f, "volta à locomoção");

    // Controlador só de Automático: o preparo não grava amostras, e o estado vale do mesmo jeito.
    std::filesystem::create_directory(folder / "so-automatico");
    std::ofstream(folder / "so-automatico" / "animacao.json")
        << json{{"format", 1}, {"clips", json::object()},
                {"controllers", {{"vigia", json::parse(R"({"entry":"calmo","parameters":{"alarme":{"type":"trigger"}},
                    "states":{"calmo":{"type":"auto"},"alerta":{"type":"auto"}},
                    "transitions":[{"from":"calmo","to":"alerta","when":[{"param":"alarme"}]}]})")}}},
                {"models", {{model, "vigia"}}}};
    Exploration quiet(room, view);
    quiet.animate(folder / "so-automatico", dt);
    check(quiet.controller("ana") && quiet.controller("ana")->fire("alarme"), "vinculado sem amostras");
    quiet.animate(folder / "so-automatico", dt);
    check(quiet.controller("ana")->state() == "alerta", "o estado muda sem clipe externo");
    for (const auto& npc : quiet.npcs()) check(!npc.controller.poses, "nada para desenhar por cima");

    Exploration plain(room, view);
    plain.animate(folder / "sem-pacote", dt);
    check(!plain.controller("ana"), "sem animacao.json nada é vinculado");
    Exploration saved = player;
    player.controller("ana")->fire("alto");
    player.animate(folder, dt);
    check(saved.controller("ana")->state() == "auto" && player.controller("ana")->state() == "alto",
          "a cópia da partida tem o próprio estado");

    std::cout << "ok: integração no corpo desenhado (" << model << ", " << actors.rig(model)->parents.size()
              << " juntas): meio da mistura +" << middle << " m, clipe +" << anaHigh - anaAuto
              << " m, diferença entre clipes " << apart << " m\n";
    locomotion(argv[1], folder / "mistura");
    layered(actors, argv[1], folder / "camadas");
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
