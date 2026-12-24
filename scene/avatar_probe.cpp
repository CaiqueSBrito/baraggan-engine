// Banco de prova da câmera sobre o ombro: o Avatar de verdade numa sala sintética, sem elenco.
// Compilado e conferido por test_avatar.py.
#include "avatar.hpp"
#include "audio.hpp"
#include <nlohmann/json.hpp>
#include <cmath>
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
float Actors::duration(BaneMotion) const { return .3f; } // Só o que o Avatar pergunta ao elenco.
} // namespace venn

int main() try {
    using namespace venn;
    const auto plan = nlohmann::json::parse(std::cin);
    Room room;
    room.bodies.assign(4,Body{{0,0},{.01f,.01f},{1,0},-.1f,-.05f});
    for (const auto& b : plan.at("paredes")) {
        const glm::vec2 low{b[0].get<float>(),b[1].get<float>()}, high{b[2].get<float>(),b[3].get<float>()};
        room.bodies.push_back({(low+high)*.5f,(high-low)*.5f,{1,0},0,2.84f});
    }
    room.soundMaterials.assign(room.bodies.size(),0);
    room.removed.assign(room.bodies.size(),0);
    room.zones.push_back({{-20,-20},{20,20},0,"sala"});
    room.slabs.push_back({{-20,-20},{20,20},2.84f,3.f});
    room.reindex();
    // O Avatar só chama duration(), que não lê o objeto.
    alignas(Actors) static std::byte cast[sizeof(Actors)]{};
    const auto& actors = reinterpret_cast<const Actors&>(cast);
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
