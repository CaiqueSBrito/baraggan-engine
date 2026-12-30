// Sonda da base espacial: uma pedra restaurada em outro processo repousa sobre o mesmo apoio depois de trocar a base.
// Entrada: {player:[x,y,z], stone:null ou [x,y,z], offset:numero} pela entrada padrão; sai um objeto JSON.
// Compilada e conferida por test_origin_frame.py.
#include "../../src/world/origin_frame.hpp"
#include "../../src/world/room.hpp"
#include "../../src/world/vg10.hpp"
#include "../../src/physics/rubble.hpp"
#include <nlohmann/json.hpp>
#include <array>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {
using namespace venn;
using Json = nlohmann::json;
constexpr double threshold = 256;

// Quatro corpos afastados da área de prova e o apoio, meia extensão 1 m, base 0 e topo 1 m, no centro local dado.
Room build(LocalXZ support) {
    Room room;
    vg10::layout(room);
    room.hasNavigation = true;
    for (int i = 0; i < 4; ++i) room.bodies.push_back({{20.f + 3.f * float(i), 20.f}, {.2f, .2f}, {1.f, 0.f}, 0.f, .5f});
    room.bodies.push_back({support.value, {1.f, 1.f}, {1.f, 0.f}, 0.f, 1.f});
    room.removed.assign(room.bodies.size(), 0);
    room.reindex();
    return room;
}
} // namespace

int main() try {
    const Json plan = Json::parse(std::cin);
    const auto p = plan.at("player").get<std::array<double, 3>>();
    const glm::dvec3 player{p[0], p[1], p[2]};
    const double offset = plan.at("offset").get<double>();
    const Json& stoneJson = plan.at("stone");

    // Primeiro a base no jogador, depois a base no jogador deslocado: a sonda mede a troca de base por offset.
    const OriginFrame first = OriginFrame{}.candidate(GlobalPoint{player}, threshold);
    const OriginFrame base = first.candidate(GlobalPoint{player + glm::dvec3{offset, 0.0, 0.0}}, threshold);
    // Ponto exatamente no limiar da base atual: não pode rebasear.
    const OriginFrame exact = base.candidate(GlobalPoint{base.global() + glm::dvec3{threshold, 0.0, 0.0}}, threshold);
    // Volta à origem do mundo: tem que rebasear de novo.
    const OriginFrame back = exact.candidate(GlobalPoint{glm::dvec3{0.0, 0.0, 0.0}}, threshold);

    // O apoio fica na posição do jogador no mundo; a pedra vem em coordenadas globais de outro processo.
    const LocalXZ supportLocal = base.toLocal(GlobalXZ{{player.x, player.z}});
    const Room room = build(supportLocal);
    Rubble rubble{room};

    Fragment fragment;
    const LocalPoint center = base.toLocal(GlobalPoint{glm::dvec3{player.x, 1.5, player.z}});
    fragment.boxes.push_back({center.value, {.2f, .2f, .2f}, 0});
    const std::vector<Fragment> fragments{fragment};

    if (stoneJson.is_null()) {
        rubble.collapse(fragments);
    } else {
        const auto s = stoneJson.get<std::array<double, 3>>();
        Rubble::Pose pose;
        pose.index = 0;
        pose.position = base.toLocal(GlobalPoint{glm::dvec3{s[0], s[1], s[2]}}).value;
        pose.rotation = {0.f, 0.f, 0.f, 1.f};
        pose.active = true;
        Rubble::Snapshot saved;
        saved.generated = 1;
        saved.poses.push_back(pose);
        rubble.collapse(fragments, &saved);
    }

    for (int i = 0; i < 180; ++i) rubble.advance(1.f / 60.f);

    const Rubble::Snapshot end = rubble.snapshot();
    const Rubble::Pose& stone = end.poses.at(0);
    const glm::dvec3 stoneGlobal = base.toGlobal(LocalPoint{stone.position}).value;
    const glm::dvec2 supportGlobal = base.toGlobal(supportLocal).value;

    Json out = Json::object();
    out["stone"] = Json::array({stoneGlobal.x, stoneGlobal.y, stoneGlobal.z});
    out["active"] = stone.active;
    out["local_x"] = stone.position.x;
    out["support"] = Json::array({supportGlobal.x, supportGlobal.y});
    out["revision"] = base.revision();
    out["exact"] = exact.revision();
    out["back"] = back.revision();
    std::cout << out << '\n';
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
