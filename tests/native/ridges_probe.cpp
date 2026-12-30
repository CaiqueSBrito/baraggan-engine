#include "../../src/world/visibility.hpp"
#include <glm/gtc/matrix_transform.hpp>
#include <cassert>
#include <iostream>

using namespace venn;
using glm::vec3;

// Perfil real: y=0 em x=4, sobe a 8 em x=12, desce a 0 em x=20.
// Um raio livre até qualquer canto já exige manter o lote inteiro.
static bool clearRay(vec3 eye, vec3 point) {
    for (float slope : {1.f,-1.f}) {
        const float dx = point.x-eye.x;
        const float denominator = point.y-eye.y-slope*dx;
        if (denominator == 0) continue;
        const float t = (8+slope*(eye.x-12)-eye.y)/denominator;
        const vec3 hit = eye+t*(point-eye);
        if (t > 0 && t < 1 && std::abs(hit.z) <= 6 &&
            (hit.x-12)*slope <= 0 && (hit.x-12)*slope >= -8) return false;
    }
    return true;
}

int main() {
    const std::vector<Bounds> boxes{
        {{24,2,0},{.5f,.5f,.5f}}, {{24,14,0},{1,2,1}}, {{24,2,13},{1,1,2}},
        {{-4,2,0},{1,1,1}}, {{8,9,0},{1,1,1}}, {{24,18,0},{1,1,1}}};
    std::vector<Batch> batches(boxes.size());
    std::vector<MeshLevels> levels(boxes.size());
    for (auto& mesh : levels) mesh = {{{0,30},{0,18},{0,9}}};
    Visibility on, off;
    on.horizon.enabled = true;
    off.horizon.enabled = false;
    size_t protectedCount = 0;
    auto frame = [&](vec3 eye, vec3 dir, bool opaque) {
        const Frustum f(glm::perspective(glm::radians(110.f),1.f,.1f,100.f)*
                        glm::lookAt(eye,eye+dir,vec3(0,1,0)));
        for (auto* v : {&on,&off}) {
            v->select(batches,boxes,f,eye,.001f,50,80);
            const float ground = 8-std::abs(eye.x-12);
            const bool over = ground > 0 && std::abs(eye.z) < 6 && eye.y-ground >= .5f;
            if (opaque && (over || f.beyondNear({{12,4,0},{8,4,6}}))) {
                v->horizon.add({0,0,4,12,-6,6,0,8},eye,over);
                v->horizon.add({0,0,20,12,-6,6,0,8},eye,over);
            }
            v->hide(boxes,levels,batches);
        }
        assert(on.level == off.level && off.horizon.tested == 0);
        for (size_t i = 0; i < boxes.size(); ++i) {
            if (off.status[i] != Visibility::Visible) {
                assert(on.status[i] == Visibility::Outside);
                continue;
            }
            for (int k = 0; k < 8; ++k) {
                const vec3 corner = boxes[i].center+boxes[i].half*vec3(k&1?1:-1,k&2?1:-1,k&4?1:-1);
                if (!opaque || clearRay(eye,corner)) {
                    assert(on.status[i] == Visibility::Visible);
                    ++protectedCount;
                    break;
                }
            }
        }
    };
    frame({0,2,0},{1,0,0},true);
    assert(on.status[0] == Visibility::Occluded && on.horizon.hidden == 1 && on.triangles+3 == off.triangles);
    assert(on.status[1] == Visibility::Visible && on.status[2] == Visibility::Visible);
    frame({0,2,0},{-1,0,0},true); // giro
    assert(on.status[3] == Visibility::Visible && on.horizon.hidden == 0);
    frame({28,2,0},{-1,0,0},true); // teleporte para o outro lado
    assert(on.status[0] == Visibility::Visible && on.status[3] == Visibility::Occluded);
    frame({12,10,0},{1,-.5f,0},true); // sobre a crista
    assert(on.status[0] == Visibility::Visible && on.horizon.cones.empty());
    frame({7,4.6f,0},{1,0,0},true); // na encosta, ainda abaixo da crista
    assert(on.status[0] == Visibility::Occluded && on.status[1] == Visibility::Visible);
    frame({7,4.6f,5.9f},{1,0,0},true); // junto à borda lateral da faixa
    assert(on.status[2] == Visibility::Visible);
    frame({17,4.6f,0},{-1,0,0},true); // encosta oposta
    assert(on.status[3] == Visibility::Occluded);
    frame({17,4.6f,0},{1,0,0},true); // descendo: a crista ficou para trás
    assert(on.status[0] == Visibility::Visible && on.horizon.hidden == 0);
    frame({7,3.2f,0},{1,0,0},true); // rente ao chão: sem folga não há cone
    assert(on.horizon.cones.empty());
    frame({0,2,0},{1,0,0},false); // ausente ou em dither
    assert(on.status == off.status && on.horizon.tested == 0);
    frame({0,22,0},{1,-.6f,0},true);
    assert(on.status[0] == Visibility::Visible);
    on.horizon.reset();
    on.horizon.add({0,2,4,12,-6,6,0,8},{0,2,0});
    assert(on.horizon.covers({{0,2,24},{1,1,1}},{0,2,0}));
    assert(!on.horizon.covers({{0,2,12},{1,1,1}},{0,2,0}));
    assert(!on.horizon.covers({{0,2,24},{13,1,1}},{0,2,0}));
    batches[0].flags = Batch::Detail;
    on.select(batches,boxes,Frustum(glm::perspective(glm::radians(110.f),1.f,.1f,100.f)*
              glm::lookAt(vec3(0,2,0),vec3(1,2,0),vec3(0,1,0))),{0,2,0},0,20,80);
    assert(on.status[0] == Visibility::Outside && on.level[0] == 0);
    assert(settle(0,.0023f) == 0 && settle(1,.0023f) == 1 && settle(2,.007f) == 1);
    std::cout << "11 vistas, 0 falsos descartes, " << protectedCount << " lotes protegidos\n";
}
