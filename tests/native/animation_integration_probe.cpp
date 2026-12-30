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
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
