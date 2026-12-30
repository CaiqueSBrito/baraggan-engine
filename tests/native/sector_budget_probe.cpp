#include "../../src/world/sectors.hpp"
#include <cassert>
#include <glm/gtc/matrix_transform.hpp>

using namespace venn;

// Exercita a reserva virtual real sem GPU. Cada unidade representa um vértice.
int main() {
    Sectors s;
    s.capacity = 1000;
    const VmaVirtualBlockCreateInfo info{.size = s.capacity};
    check(vmaCreateVirtualBlock(&info,&s.block));
    const auto add = [&](float x, uint32_t size, uint32_t kind, int family = -1) {
        s.chunks.push_back({.center = {x,0,0}, .half = {}, .far = kind == Sectors::Near ? 45.f : 0.f,
                            .kind = kind, .vertices = size-1, .indices = 3});
        s.states.push_back({.family = family});
    };
    add(0,200,Sectors::Base);
    add(-400,200,Sectors::Base);
    add(0,200,Sectors::Far,0);
    add(0,550,Sectors::Near,0);
    add(270,350,Sectors::Base);
    s.families.resize(1);
    auto& f = s.families.front();
    f.levels[Sectors::Far] = 2;
    f.levels[Sectors::Near] = 3;
    f.box = {{0,0,0},{0,0,0}};
    const auto load = [&](int i) {
        if (!s.allocate(i)) throw std::runtime_error("bloco não coube");
        s.states[i].place = Sectors::Place::Resident;
    };
    // Aproximar-se antecipa o bloco seguinte sem expulsar a cobertura ou trocar o nível atual.
    s.capacity = 1300;
    s.rank({-10,0,0},1,nullptr,{32,0,0});
    assert(s.states[4].wanted && !s.states[4].essential && f.desired == 3);
    s.rank({-10,0,0},1);
    assert(!s.states[4].wanted);
    s.capacity = info.size;
    s.rank({-10,0,0},1,nullptr,{32,0,0});
    assert(!s.states[4].wanted && f.desired == 3);
    // À mesma distância, a frente vence a retaguarda mesmo com índice maior.
    auto projection = glm::perspective(glm::radians(60.f),1.f,.1f,400.f);
    Frustum lens(projection * glm::lookAt(glm::vec3(135,0,0),glm::vec3(136,0,0),glm::vec3(0,1,0)));
    s.rank({135,0,0},1,&lens);
    assert(s.order.front() == 4);
    // Dois buracos de 200 e 400, nenhum comporta uma promoção de 550.
    for (int i : {0,1,2}) load(i);
    s.release(1);
    const auto visit = [&](float x) {
        s.rank({x,0,0},1);
        for (int pass = 0; pass < 3; ++pass)
            for (auto i : s.order) if (!s.resident(i)) load(i);
        s.fade(0,true);
        s.rank({x,0,0},1);
        assert(s.missing == 0 && s.occupied <= s.capacity);
        assert(s.resident(0) && s.resident(2));
    };
    visit(0);
    assert(s.instance(3) == 8 && s.instance(2) == 0);
    visit(20);
    assert(s.instance(2) == 8 && s.instance(3) == 0 && s.instance(4) == 8);
    visit(0);
    assert(s.instance(3) == 8 && s.instance(2) == 0);
}
