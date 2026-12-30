// Banco de prova do ponto de criação fora de casa (src/world/outdoors.hpp). Compilado e conferido por test_outdoors.py.
// Entrada (JSON): `comodos` [x0,z0,x1,z1,piso], `caixas` [x0,y0,z0,x1,y1,z1], `olho` e `frente`.
#include "../../src/world/outdoors.hpp"
#include "../../src/ui/overlay.hpp"
#include <nlohmann/json.hpp>
#include <cstddef>
#include <cstdio>
#include <iostream>
#include <vector>

// compile_probe() liga com --wrap=_Znwm.
extern "C" void* __real__Znwm(size_t size);
extern "C" void* __wrap__Znwm(size_t size) { return __real__Znwm(size); }

int main() try {
    using namespace venn;
    using Json = nlohmann::json;
    const Json plan = Json::parse(std::cin);
    const auto at = [](const Json& row, int i) { return row.at(size_t(i)).get<float>(); };
    const auto spot = [&](const Json& row, int i) { return glm::vec3(at(row,i),at(row,i+1),at(row,i+2)); };
    Room room;
    for (const auto& z : plan.value("comodos",Json::array()))
        room.zones.push_back({{at(z,0),at(z,1)},{at(z,2),at(z,3)},at(z,4),"sala"});
    std::vector<Bounds> boxes;
    for (const auto& b : plan.value("caixas",Json::array())) {
        const auto low = spot(b,0), high = spot(b,3);
        boxes.push_back({(low+high)*.5f,(high-low)*.5f});
    }
    const auto eye = spot(plan.at("olho"),0), forward = glm::normalize(spot(plan.at("frente"),0));
    const auto reach = [&](glm::vec3 ray) {
        float depth = outlook;
        for (const auto& box : boxes) intersects(box,eye,ray,depth);
        return depth;
    };
    // Tela de 90 graus, para os casos em que o chão fica fora do quadro.
    const auto seen = [&](glm::vec3 p) { return glm::dot(glm::normalize(p-eye),forward) >= .7f; };
    if (const auto p = outdoors(room,eye,forward,reach,seen)) std::printf("[%.9g,%.9g,%.9g]\n",p->x,p->y,p->z);
    else std::puts("null");
    return 0;
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
