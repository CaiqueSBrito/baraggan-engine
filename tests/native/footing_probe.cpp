// Banco de prova do apoio de quem anda: a Exploration de verdade numa sala sintética, com som falso.
// Compilado e conferido por test_footing.py. Com -DLEGACY compila contra o exploration.hpp de antes do apoio.
#ifndef LEGACY
#include "../../src/world/vg10.hpp"
#include "../../src/gameplay/exploration.hpp"
#include "../../src/audio/audio.hpp"
#include "../../src/render/renderer.hpp"
#else
#include "exploration.hpp"
#include "audio.hpp"
#include "renderer.hpp"
#endif
#include <nlohmann/json.hpp>
#include <cstddef>
#include <cstdio>
#include <iostream>

// compile_probe() liga com --wrap=_Znwm.
extern "C" void* __real__Znwm(size_t size);
extern "C" void* __wrap__Znwm(size_t size) { return __real__Znwm(size); }

namespace {
// Contagem do som falso: nada toca; só se conta quantas vezes soaria o passo e a reação do piso.
int stepCalls = 0, treadCalls = 0;
} // namespace

namespace venn {
Audio::Audio() = default;
Audio::~Audio() = default;
void Audio::step(glm::vec3, bool, float) { ++stepCalls; }
void Audio::tread(glm::vec3, glm::vec3, float, float) { ++treadCalls; }
} // namespace venn

namespace {
using namespace venn;
using Json = nlohmann::json;

// Caixa do roteiro: x0, z0, x1, z1, base, topo.
Body box(const Json& b) {
    const glm::vec2 low{b[0].get<float>(),b[1].get<float>()}, high{b[2].get<float>(),b[3].get<float>()};
    return {(low+high)*.5f,(high-low)*.5f,{1,0},b[4].get<float>(),b[5].get<float>()};
}

// Laje do roteiro: x0, z0, x1, z1, base, topo.
NavSlab slab(const Json& s) {
    return {{s[0].get<float>(),s[1].get<float>()},{s[2].get<float>(),s[3].get<float>()},s[4].get<float>(),s[5].get<float>()};
}

glm::vec3 spot(const Json& p) { return {p[0].get<float>(),p[1].get<float>(),p[2].get<float>()}; }

// Sala de 40 x 60 m. Mesa, cadeira, tapete e rádio são os quatro primeiros corpos; sem eles, ficam sob o piso.
Room build(const Json& plan) {
    Room room;
#ifndef LEGACY
    vg10::layout(room);
#endif
    room.bodies.assign(4,Body{{0,0},{.01f,.01f},{1,0},-.1f,-.05f});
    const auto place = [&](const char* key, size_t index) {
        if (plan.contains(key)) room.bodies[index] = box(plan.at(key));
    };
    place("mesa",0);
    place("cadeira",1);
    place("tapete",2);
    place("radio",3);
    for (const auto& b : plan.value("fixos",Json::array())) room.bodies.push_back(box(b));
    // Os fixos têm som de alvenaria; o que vier depois é solto (detrito) e não passa pelo teste de comprimento.
    room.soundMaterials.assign(room.bodies.size(),0);
    for (const auto& b : plan.value("caixas",Json::array())) room.bodies.push_back(box(b));
    room.removed.assign(room.bodies.size(),0);
    room.zones.push_back({{-20,-20},{20,60},0,"sala"});
    for (const auto& s : plan.value("lajes",Json::array())) room.slabs.push_back(slab(s));
#ifndef LEGACY
    for (const auto& m : plan.value("manchas",Json::array())) {
        room.slicks.push_back({spot(m.at("centro")),m.at("raio").get<float>(),m.at("escorregar").get<float>()});
    }
    if (plan.contains("piso")) room.floorSlips = {plan.at("piso").get<float>()};
#endif
    room.reindex();
    return room;
}
} // namespace

int main(int argc, char** argv) try {
    // Roteiro por argumento ou pela entrada padrão.
    const Json plan = argc > 1 ? Json::parse(argv[1]) : Json::parse(std::cin);
    Room room = build(plan);
    const Json start = plan.value("inicio",Json::array({0,0}));
    View view{{start[0].get<float>(),1.6f,start[1].get<float>()},{0,0,1}};
    Exploration player(room, view);
    Audio audio;
    constexpr float dt = 1/60.f;
    for (const auto& step : plan.at("passos")) {
        const Json look = step.value("olhar",Json::array({0,1})), move = step.at("andar");
        for (int i = 0; i < step.value("vezes",1); ++i) {
            // A câmera olha para onde o roteiro manda; o movimento é em relação a ela (direita, frente).
            view.forward = {look[0].get<float>(),0,look[1].get<float>()};
            const Movement input{{move[0].get<float>(),move[1].get<float>()},step.value("correr",false),
                                 step.value("agachar",false)};
            player.advance(view,input,dt,audio);
            const glm::vec3 feet = player.feet();
            std::printf("%a %a %a %a %a %a",feet.x,feet.y,feet.z,view.eye.x,view.eye.y,view.eye.z);
#ifndef LEGACY
            std::printf(" %a %a",player.balance().stumble,player.balance().jolt);
#endif
            std::printf("\n");
        }
    }
#ifndef LEGACY
    for (const auto& c : plan.value("consultas",Json::array())) {
        std::printf("slip %a\n",room.slip(spot(c.at("pe")),c.at("umidade").get<float>()));
    }
#endif
    std::printf("audio %d %d\n",stepCalls,treadCalls);
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
