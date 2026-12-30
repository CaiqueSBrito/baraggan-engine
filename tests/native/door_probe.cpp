// Banco de prova de quem abre portas: a Navigator de verdade numa sala sintética, com uma porta na parede.
// Roteiro JSON por argumento ou pela entrada padrão; uma linha por passo. Compilado e conferido por test_door.py.
#include "../../src/world/vg10.hpp"
#include "../../src/gameplay/exploration.hpp"
#include "../../src/audio/audio.hpp"
#include "../../src/world/navigation.hpp"
#include "../../src/render/renderer.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>
#include <iostream>

// compile_probe() liga com --wrap=_Znwm.
extern "C" void* __real__Znwm(size_t size);
extern "C" void* __wrap__Znwm(size_t size) { return __real__Znwm(size); }

// Som falso: nada toca; a navegação não precisa dele.
namespace venn {
Audio::Audio() = default;
Audio::~Audio() = default;
void Audio::step(glm::vec3, bool, float) {}
void Audio::tread(glm::vec3, glm::vec3, float, float) {}
} // namespace venn

namespace {
using namespace venn;
using Json = nlohmann::json;

constexpr float halfPi = 1.5707963f;
constexpr float dt = 1/60.f;

// Sala de 10 x 6 m com uma parede em x = 0. A porta (corpo 0) fecha a abertura entre z = 1 e z = 1.9.
Room build() {
    Room room;
    vg10::layout(room);
    room.doors = 1;
    room.hasNavigation = true;
    room.bodies.push_back({{0,1.45f},{.45f,.05f},{0,1},.015f,2.1f});
    const auto wall = [&](float x0, float z0, float x1, float z1) {
        room.bodies.push_back({{(x0+x1)/2,(z0+z1)/2},{(x1-x0)/2,(z1-z0)/2},{1,0},0,2.84f});
    };
    wall(-.1f,-3,.1f,1);
    wall(-.1f,1.9f,.1f,3);
    wall(-5.2f,-3.2f,-5,3.2f);
    wall(5,-3.2f,5.2f,3.2f);
    wall(-5.2f,-3.2f,5.2f,-3);
    wall(-5.2f,3,5.2f,3.2f);
    room.removed.assign(room.bodies.size(),0);
    room.slabs = {{{-5,-3},{5,3},-.12f,0}};
    return room;
}
} // namespace

int main(int argc, char** argv) try {
    const Json plan = argc > 1 ? Json::parse(argv[1]) : Json::parse(std::cin);
    const auto spot = [](const Json& p) { return glm::vec3{p[0].get<float>(),p[1].get<float>(),p[2].get<float>()}; };
    Room room = build();
    View view{{0,1.6f,0},{0,0,1}};
    const Terrain terrain = surroundings(room,{});
    Navigator navigation(terrain,terrain.low,terrain.high);
    navigation.rebuild(room);
    float angle = plan.value("aberta",false) ? halfPi : 0.f;
    view.motion[0] = room.swung(0,angle);
    navigation.updateGeometry(view);
    const std::array<uint8_t,1> bolts{uint8_t(plan.value("trancada",false))};
    navigation.bar(bolts);
    Traveler traveler{.25f,1.7f};
    traveler.opens = plan.value("abre",false);
    glm::vec3 feet = spot(plan.at("inicio")), goal = spot(plan.at("destino"));
    float yaw = plan.value("olhar",0.f);
    Route route;
    const int steps = int(plan.value("segundos",8.) / dt);
    for (int k = 0; k < steps; ++k) {
        const auto progress = navigation.follow(route,feet,yaw,goal,dt,1.4f,traveler,.5f);
        // Quem empurra a folha a abre a 2,3 rad/s, como Exploration::swing; a folha para de girar no limite.
        if (progress.door == 0 && angle < halfPi) {
            angle = std::min(halfPi,angle+2.3f*dt);
            view.motion[0] = room.swung(0,angle);
            navigation.updateGeometry(view);
        }
        // Distância dos pés ao retângulo da folha, no plano: o Row precisa dela para o teste de varredura.
        const Body leaf = posed(room,view,0);
        const glm::vec2 local = xz(feet)-leaf.center;
        const glm::vec2 along{glm::dot(local,leaf.axis),glm::dot(local,across(leaf.axis))};
        const glm::vec2 out{along.x-std::clamp(along.x,-leaf.half.x,leaf.half.x),along.y-std::clamp(along.y,-leaf.half.y,leaf.half.y)};
        std::printf("%a %a %a %a %a %d %d %zu %a %a\n",feet.x,feet.y,feet.z,yaw,progress.traveled,progress.door,
                    progress.arrived ? 1 : 0,route.points.size(),angle,glm::length(out));
        if (progress.arrived) break;
    }
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
