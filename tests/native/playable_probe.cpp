// Banco de prova do personagem jogável: src/gameplay/playable.cpp e a Exploration de verdade numa sala sintética, com som falso.
// Compilado e conferido por test_playable.py. Entrada (JSON): `players` (opcional), `quem` (id pedido, vazio: o escolhido),
// `sempre` (opcional: o personagem de sempre, `{id, name, model, armed}`)
// e `passos` (opcional: anda com o personagem resolvido). Sai uma linha `recusado` se o id não existe.
#include "../../src/world/vg10.hpp"
#include "../../src/gameplay/exploration.hpp"
#include "../../src/audio/audio.hpp"
#include "../../src/gameplay/playable.hpp"
#include "../../src/render/renderer.hpp"
#include <nlohmann/json.hpp>
#include <cstddef>
#include <cstdio>
#include <iostream>

// compile_probe() liga com --wrap=_Znwm.
extern "C" void* __real__Znwm(size_t size);
extern "C" void* __wrap__Znwm(size_t size) { return __real__Znwm(size); }

namespace venn {
Audio::Audio() = default;
Audio::~Audio() = default;
void Audio::step(glm::vec3, bool, float) {}
void Audio::tread(glm::vec3, glm::vec3, float, float) {}
} // namespace venn

namespace {
using namespace venn;
using Json = nlohmann::json;

// Ids do equipamento que o personagem carrega; `-` quando não carrega nada.
std::string carried(const Playable& who) {
    std::string out;
#define VENN_GEAR(key, label, gear) if (who.can(Gear::gear)) { if (!out.empty()) out += ','; out += key; }
#include "../../src/catalog/gear.inc"
#undef VENN_GEAR
    return out.empty() ? "-" : out;
}

void show(const char* tag, const Playable& who) {
    std::printf("%s %s %a %a %a %a %a %a %d %d %s %s\n", tag, who.id.c_str(), who.eye, who.stoop, who.walk, who.run,
                who.sneak, who.sway, who.firstPerson ? 1 : 0, who.plays ? 1 : 0, carried(who).c_str(),
                who.model.empty() ? "-" : who.model.c_str());
}

// O personagem de sempre (`sempre` do pedido): sem `armed`, o corpo não tem a espingarda.
Playable usualOf(const Json& item) {
    Playable who;
    who.id = item.at("id").get<std::string>();
    who.name = item.value("name",who.id);
    who.model = item.value("model",std::string{});
    if (!item.value("armed",false)) who.carries.reset(size_t(Gear::Shotgun));
    return who;
}

// Sala de 40 x 60 m. Os quatro primeiros corpos são mesa, cadeira, tapete e rádio; ficam sob o piso, longe.
Room room() {
    Room house;
    vg10::layout(house);
    house.bodies.assign(4,Body{{-15,50},{.01f,.01f},{1,0},-.1f,-.05f});
    house.removed.assign(house.bodies.size(),0);
    house.zones.push_back({{-20,-20},{20,60},0,"sala"});
    house.reindex();
    return house;
}
} // namespace

int main(int argc, char** argv) try {
    const Json request = argc > 1 ? Json::parse(argv[1]) : Json::parse(std::cin);
    if (request.contains("sempre")) setUsualPlayable(usualOf(request.at("sempre")));
    const auto players = playablesOf(request.value("players",Json::object()));
    const auto who = playableFrom(players,request.value("quem",std::string{}));
    if (!who) {
        std::printf("recusado\n");
        return 0;
    }
    show("quem",*who);
    if (!request.contains("passos")) return 0;

    const Room house = room();
    const Json start = request.value("inicio",Json::array({0,0}));
    View view{{start[0].get<float>(),1.6f,start[1].get<float>()},{0,0,1}};
    Exploration player(house, view, *who);
    show("exp",player.who());
    Audio audio;
    constexpr float dt = 1/60.f;
    for (const auto& step : request.at("passos")) {
        const Json look = step.value("olhar",Json::array({0,1})), move = step.at("andar");
        for (int i = 0; i < step.value("vezes",1); ++i) {
            view.forward = {look[0].get<float>(),0,look[1].get<float>()};
            const Movement input{{move[0].get<float>(),move[1].get<float>()},step.value("correr",false),
                                 step.value("agachar",false)};
            view.time += dt;
            player.advance(view,input,dt,audio);
            const glm::vec3 feet = player.feet();
            std::printf("f %a %a %a %a %a %a\n",feet.x,feet.y,feet.z,view.eye.x,view.eye.y,view.eye.z);
        }
    }
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
