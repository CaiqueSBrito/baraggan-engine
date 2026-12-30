// Banco de prova da câmera sobre o ombro: o Avatar de verdade numa sala sintética, sem elenco.
// Compilado e conferido por test_avatar.py.
#include "../../src/world/vg10.hpp"
#include "../../src/animation/avatar.hpp"
#include "../../src/audio/audio.hpp"
#include "../../src/gameplay/playable.hpp"
#include <nlohmann/json.hpp>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <iostream>

// compile_probe() liga com --wrap=_Znwm.
extern "C" void* __real__Znwm(size_t size);
extern "C" void* __wrap__Znwm(size_t size) { return __real__Znwm(size); }

// Modo `primeira`: o elenco devolve um corpo e uma lanterna fixos, como o pacote do jogo.
static bool lendsBody = false, lendsView = false;

namespace venn {
Audio::Audio() = default;
Audio::~Audio() = default;
void Audio::step(glm::vec3, bool, float) {}
void Audio::tread(glm::vec3, glm::vec3, float, float) {}
float Audio::seconds(int, std::string_view) const { return 0; }
float Actors::duration(BaneMotion) const { return .3f; } // Só o que o Avatar pergunta ao elenco.
bool Actors::hasView(std::string_view) const { return lendsView; }
const CharacterInfo* Actors::findCharacter(std::string_view id) const {
    static const CharacterInfo body{"bane", "Bane"};
    return lendsBody && id == "bane" ? &body : nullptr;
}
// A lanterna na mão direita, um pouco abaixo e à frente do olho; a frente dela fica 25 cm à frente da junta.
const HeldInfo* Actors::held(std::string_view id) const {
    static const HeldInfo lamp{{-.20f,-.30f,.30f}, false, {{0,0,0},{0,0,1},{0,1,0},.5f}, {}, .25f};
    return lendsBody && id == "lanterna" ? &lamp : nullptr;
}
} // namespace venn

namespace {
using namespace venn;

// O Avatar só chama duration(), findCharacter(), held() e hasView(), que não leem o objeto.
const Actors& elenco() {
    alignas(Actors) static std::byte cast[sizeof(Actors)]{};
    return reinterpret_cast<const Actors&>(cast);
}
// Corredor de `paredes`: quatro peças paradas e uma parede por trecho, sobre o piso da sala.
Room corridor(const nlohmann::json& walls) {
    Room room;
    vg10::layout(room);
    room.bodies.assign(4,Body{{0,0},{.01f,.01f},{1,0},-.1f,-.05f});
    for (const auto& b : walls) {
        const glm::vec2 low{b[0].get<float>(),b[1].get<float>()}, high{b[2].get<float>(),b[3].get<float>()};
        room.bodies.push_back({(low+high)*.5f,(high-low)*.5f,{1,0},0,2.84f});
    }
    room.soundMaterials.assign(room.bodies.size(),0);
    room.removed.assign(room.bodies.size(),0);
    room.zones.push_back({{-20,-20},{20,20},0,"sala"});
    room.slabs.push_back({{-20,-20},{20,20},2.84f,3.f});
    room.reindex();
    return room;
}
void put(float v) { std::printf("%a ",v); }
void put(glm::vec3 v) { put(v.x); put(v.y); put(v.z); }

// Sala dos casos de gesto: porta, mesa e paredes do caso; o resto do mobiliário fica abaixo do chão.
Room gestureRoom(const nlohmann::json& c) {
    Room room;
    vg10::layout(room);
    const Body parked{{0,0},{.01f,.01f},{1,0},-.1f,-.05f};
    const bool door = c.value("porta", false);
    room.doors = door ? 1 : 0;
    room.latchLeft.assign(room.doors, 0);
    if (door) room.bodies.push_back({{0,1},{.45f,.023f},{1,0},0,2.84f});
    room.bodies.push_back(c.value("mesa", false) ? Body{{0,1},{.5f,.3f},{1,0},0,.9f} : parked);
    for (int i = 0; i < 3; ++i) room.bodies.push_back(parked); // cadeira, tapete e radiograma
    for (const auto& b : c.value("paredes", nlohmann::json::array())) {
        const glm::vec2 low{b[0].get<float>(),b[1].get<float>()}, high{b[2].get<float>(),b[3].get<float>()};
        room.bodies.push_back({(low+high)*.5f,(high-low)*.5f,{1,0},0,2.84f});
    }
    room.soundMaterials.assign(room.bodies.size(),0);
    room.removed.assign(room.bodies.size(),0);
    room.zones.push_back({{-20,-20},{20,20},0,"sala"});
    room.slabs.push_back({{-20,-20},{20,20},2.84f,3.f});
    room.reindex();
    return room;
}

// Cada caso: uma linha por quadro com as duas mãos (peso e ponto), o puxador, a câmera e se a arma está armada.
int gestures(const nlohmann::json& plan) {
    const auto& actors = elenco();
    constexpr float dt = 1/60.f;
    for (const auto& c : plan.at("gestos")) {
        const Room room = gestureRoom(c);
        const auto start = c.value("inicio", nlohmann::json::array({0, 0}));
        const float pitch = glm::radians(c.value("olhar", 0.f));
        const std::string acao = c.value("acao", std::string{"nada"});
        const int frames = c.value("quadros", 120);
        // `alvo` e `normal` são o ponto do ato e a mão de trabalho; `usar` começa Press ou Take no quadro 5; `andar` põe o corpo a andar para trás a partir desse quadro.
        const auto alvo = c.value("alvo", nlohmann::json::array({0, 1.2f, 0}));
        const Grip grip{{alvo[0].get<float>(),alvo[1].get<float>(),alvo[2].get<float>()},{0,0,-1}};
        const std::string usar = c.value("usar", std::string{});
        const int walk = c.value("andar", -1);
        // `olho`: altura dos olhos, 1,6 m por padrão.
        View view{{start[0].get<float>(),c.value("olho", 1.6f),start[1].get<float>()},{0,std::sin(pitch),std::cos(pitch)}};
        // `primeira`: o próprio corpo em primeira pessoa, preso à câmera.
        const bool primeira = c.value("primeira", false);
        lendsBody = primeira;
        Playable who;
        if (primeira) {
            who.model = "bane";
            who.firstPerson = true;
        }
        Exploration player = primeira ? Exploration(room,view,who) : Exploration(room,view);
        Audio audio;
        Avatar avatar;
        for (int i = 0; i < frames; ++i) {
            Movement input{};
            input.grab = acao == "arrastar" && i < frames/2;
            if (walk >= 0 && i >= walk) input.direction = {0,-1};
            player.advance(view,input,dt,audio);
            if (acao == "interagir" && i == 5) player.interact();
            if (!usar.empty() && i == 5) player.used(usar == "take" ? Handling::Take : Handling::Press, grip);
            Stance stance;
            stance.armed = c.value("armado", true);
            stance.aiming = c.value("mira", false);
            stance.hidden = c.value("oculto", false); // o corpo some e a mão fica sem ato; a porta abre igual
            if (c.contains("trabalho")) stance.work = grip;
            avatar.advance(player,view,stance,input,actors,60,dt);
            const auto& pose = avatar.pose();
            const auto knob = player.knob(0,view.eye);
            const float none = std::nanf("");
            const glm::vec3 k = knob ? knob->point : glm::vec3{none,none,none};
            const auto camera = avatar.camera();
            std::printf("%a %a %a %a %a %a %a %a %a %a %a %a %a %a %d %a %a %a\n",
                        pose.hands[0].weight, pose.hands[1].weight,
                        pose.hands[0].point.x, pose.hands[0].point.y, pose.hands[0].point.z,
                        pose.hands[1].point.x, pose.hands[1].point.y, pose.hands[1].point.z,
                        k.x, k.y, k.z, camera.x, camera.y, camera.z, pose.armed ? 1 : 0,
                        pose.feet.x, pose.feet.y, pose.feet.z);
        }
        std::printf("fim\n");
    }
    return 0;
}
// Modo `primeira`: o corpo do próprio jogador com a lanterna na mão direita, numa sala de `paredes`. Cada percurso é
// uma lista de quadros: x, z, giro, inclinação (graus) e modo (0 anda, 1 mira, 2 escondido, 3 conversa); `balanco` é o
// balanço do jogador. Cada quadro: visível, primeira pessoa, câmera, olhos, peso e ponto de cada mão, frente da lanterna
// e folga dela até a parede.
int firstPerson(const nlohmann::json& plan) {
    const Room room = corridor(plan.at("paredes"));
    const auto& actors = elenco();
    constexpr float dt = 1/60.f;
    lendsBody = true;
    for (const auto& path : plan.at("percursos")) {
        Avatar avatar;
        for (const auto& f : path) {
            const float yaw = glm::radians(f[2].get<float>()), pitch = glm::radians(f[3].get<float>());
            const int mode = f[4].get<int>();
            View view{{f[0].get<float>(),1.6f,f[1].get<float>()},
                      {std::sin(yaw)*std::cos(pitch),std::sin(pitch),std::cos(yaw)*std::cos(pitch)}};
            view.flashlight = true;
            Playable who;
            who.model = "bane";
            who.firstPerson = true;
            who.sway = plan.value("balanco", 1.f);
            Exploration player(room,view,who);
            Stance stance;
            stance.aiming = mode == 1;
            stance.hidden = mode == 2;
            stance.firstPerson = mode == 3;
            avatar.advance(player,view,stance,{},actors,60,dt);
            const auto& pose = avatar.pose();
            const auto drawn = avatar.frame(view);
            const glm::vec3 front = drawn.torch->from, toFront = front-view.eye;
            const float length = glm::length(toFront);
            const float clear = player.sweep(view.eye,toFront/length,length).distance-length;
            std::printf("%d %d ",int(pose.visible),int(pose.first));
            put(avatar.camera());
            put(view.eye);
            put(pose.hands[0].weight);
            put(pose.hands[0].point);
            put(pose.hands[1].weight);
            put(pose.hands[1].point);
            put(front);
            put(clear);
            std::printf("\n");
        }
        std::printf("fim\n");
    }
    return 0;
}
// Anda com a vista armada, mantém o comando mesmo se houver parede, e então para.
int armedWalk(const nlohmann::json& plan) {
    lendsView = true;
    const Room room = corridor(plan.at("paredes"));
    View view{{0,1.6f,0},{0,0,1}};
    Playable who;
    who.firstPerson = true;
    Exploration player(room,view,who);
    Avatar avatar;
    Audio audio;
    const bool sprint = plan.value("correr",false);
    for (int i = 0; i < 240; ++i) {
        Movement input;
        if (i >= 30 && i < 180) input.direction = {0,1};
        input.sprint = sprint && i >= 80 && i < 135;
        const float dt = i == 70 ? 0.f : 1/60.f;
        player.advance(view,input,dt,audio);
        avatar.advance(player,view,{},input,elenco(),60,dt);
        const auto& sight = *avatar.pose().sights;
        put(player.feet().z);
        put(sight.stridePhase);
        put(sight.moveWeight);
        put(sight.runWeight);
        std::printf("\n");
    }
    return 0;
}

int armedAim() {
    lendsView = true;
    const Room room = corridor(nlohmann::json::array());
    View view{{0,1.6f,0},{0,0,1}};
    Playable who;
    who.firstPerson = true;
    const Exploration player(room,view,who);
    Avatar avatar;
    Stance stance;
    stance.aiming = true;
    for (int i = 0; i < 30; ++i) avatar.advance(player,view,stance,{},elenco(),60,1/60.f);
    for (const auto drift : {glm::vec2(.011f,.007f), glm::vec2(0), glm::vec2(-.009f,-.004f)}) {
        stance.aimDrift = drift;
        avatar.advance(player,view,stance,{},elenco(),60,1/60.f);
        const auto& sight = *avatar.pose().sights;
        const auto reticle = avatar.reticle(view,16.f/9);
        put(sight.forward);
        put(avatar.frame(view).forward);
        put(reticle.x);
        put(reticle.y);
        put(sight.fov);
        std::printf("\n");
    }
    return 0;
}
} // namespace

int main(int argc, char** argv) try {
    Playable usual;
    usual.id = "bane";
    usual.name = "Bane";
    setUsualPlayable(usual); // O personagem de sempre do teste: o id, sem corpo próprio.
    using namespace venn;
    if (argc > 1 && std::string_view{argv[1]} == "mirar-armado") return armedAim();
    const auto plan = nlohmann::json::parse(std::cin);
    if (argc > 1 && std::string_view{argv[1]} == "primeira") return firstPerson(plan);
    if (argc > 1 && std::string_view{argv[1]} == "andar-armado") return armedWalk(plan);
    if (argc > 1) return gestures(plan);
    const Room room = corridor(plan.at("paredes"));
    const auto& actors = elenco();
    constexpr float dt = 1/60.f;
    // Cada percurso é uma lista de quadros: x, z, giro, inclinação (graus), modo (0 anda, 1 mira, 2 conversa).
    for (const auto& path : plan.at("percursos")) {
        Avatar avatar;
        for (const auto& f : path) {
            const float yaw = glm::radians(f[2].get<float>()), pitch = glm::radians(f[3].get<float>());
            const int mode = f[4].get<int>();
            View view{{f[0].get<float>(),1.6f,f[1].get<float>()},
                      {std::sin(yaw)*std::cos(pitch),std::sin(pitch),std::cos(yaw)*std::cos(pitch)}};
            Exploration player(room,view);
            Stance stance;
            stance.aiming = mode == 1;
            stance.firstPerson = mode == 2;
            avatar.advance(player,view,stance,{},actors,60,dt);
            const auto camera = avatar.camera();
            // Pontos da cabeça ao quadril dentro de um quadro 16:9 e fora do alcance em que a lente dissolve o corpo.
            const auto drawn = avatar.frame(view);
            const float half = std::tan(glm::radians(60.f)*.5f)/drawn.zoom;
            const auto right = glm::normalize(glm::cross(view.forward,glm::vec3(0,1,0))), above = glm::cross(right,view.forward);
            int seen = 0;
            for (const float down : {-.15f,0.f,.25f,.5f,.8f}) for (const float aside : {-.22f,0.f,.22f}) {
                const auto to = view.eye-glm::vec3(0,down,0)+right*aside-camera;
                const float depth = glm::dot(to,view.forward);
                seen += depth > 0 && glm::length(to) > .22f && std::abs(glm::dot(to,above)) < half*depth &&
                        std::abs(glm::dot(to,right)) < half*depth*16/9;
            }
            std::printf("%d %d %a %a %a %a\n",avatar.pose().visible,seen,camera.x,camera.y,camera.z,
                        player.sweep(view.eye,glm::normalize(camera-view.eye+glm::vec3(1e-6f)),
                                     glm::distance(camera,view.eye),.02f).distance-glm::distance(camera,view.eye));
        }
        std::printf("fim\n");
    }
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
