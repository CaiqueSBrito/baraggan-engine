#pragma once

#include "../animation/gesture.hpp"
#include "../gameplay/interactions.hpp"
#include "height_grid.hpp"
#include "origin_frame.hpp"
#include "nearby.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <numbers>
#include <optional>
#include <vector>

namespace venn {
// VG10: eixo local X e sua perpendicular no plano do piso, em metros.
struct Body {
    glm::vec2 center, half, axis;
    float bottom, top;
    bool operator==(const Body&) const = default;
};
static_assert(sizeof(Body) == 32);
// Objetos até esta altura do piso não seguram pessoas nem portas.
constexpr float underfoot = .04f;
struct Zone {
    glm::vec2 low, high;
    float floor;
    char name[48];
};
static_assert(sizeof(Zone) == 68);
// NAV1: caixas de laje remanescentes e lances no formato legado X,X,Z,Z.
struct NavSlab {
    glm::vec2 low, high;
    float bottom, top;
    bool operator==(const NavSlab&) const = default;
};
struct StairFlight {
    static constexpr int steps = 18; // Espelhos da malha, em 3 m de altura.
    glm::vec4 rect;
    float floor;
    bool operator==(const StairFlight&) const = default;
};
static_assert(sizeof(NavSlab) == 24 && sizeof(StairFlight) == 20);
// Mancha no piso que tira o apoio do pé.
struct Slick { glm::vec3 center; float radius, slip; };
// Trecho pavimentado de fora de casa (calçada ou pista), retângulo girado; `earth` é terra batida.
struct Paved { glm::vec2 center, half, axis; bool earth; };

// Onde está o lote de uma caixa estrutural quando a casa vive num setor próprio.
struct HousePiece { int32_t x, z; uint32_t batch; };

// Período do dia numa hora, 0 dia, 1 entardecer e 2 noite: o mesmo corte de studio.period_at.
inline int periodAt(double hour) { return hour < 6 || hour >= 19 ? 2 : hour < 17 ? 0 : 1; }
// Direção para o sol nessa hora, como studio.sun_toward: nasce em +X, passa alto em -Z e se põe em -X, sempre ao
// menos 3° acima do horizonte.
inline glm::vec3 sunToward(float hour) {
    const float turn = std::clamp((hour-6)/12,0.f,1.f)*std::numbers::pi_v<float>;
    const float elevation = glm::radians(std::max(3.f,60*std::sin(turn)));
    return {std::cos(elevation)*std::cos(turn),std::sin(elevation),-std::cos(elevation)*std::sin(turn)};
}
// Direção da luz direta de um período. A hora autorada move o sol do período dela; sem ela, ou no outro, o sol do
// dia e o do entardecer ficam como em lighting.directional_toward_source de scene.json. `moon` é a lua da noite,
// que o pacote traz e a hora não muda. Não depende da hora em que a luz foi pré-calculada.
inline glm::vec3 sunDirection(std::optional<float> hour, int period, glm::vec3 moon) {
    if (period == 2) return moon;
    if (hour && periodAt(*hour) == period) return sunToward(*hour);
    return glm::normalize(period == 0 ? glm::vec3(-1,.49f,.36f) : glm::vec3(-1,.198f,.24f));
}

struct RoomGeometry : Interactions {
    static constexpr int maxDoors = 120;
    static constexpr size_t maxMotion = 128; // Folhas e objetos móveis; o byte do vértice vai até 255.
    std::vector<uint8_t> latchLeft; // Por porta: o trinco fica à esquerda.
    // Slot de vértice (1 a 122) por porta, na ordem lógica, e pelos dois objetos interativos; vazio: o byte do
    // vértice já é a ordem lógica.
    std::vector<uint8_t> motionSlots;
    std::vector<HousePiece> housePieces; // Vazio: a fratura esconde caixas da malha residente.
    int houseBodies = -1; // Colisores das casas antes dos do bairro; -1 até um delta dizer.
    std::vector<Zone> zones;
    const Zone* zone(glm::vec3 eye) const;
    // X inicial/final e Z do primeiro/último espelho da escada.
    glm::vec4 stairs{};
    bool hasNavigation{};
    std::vector<NavSlab> slabs;
    std::vector<StairFlight> flights;
    std::vector<Body> bodies;
    std::vector<uint8_t> removed;
    std::vector<Body> panes;             // Vidros das janelas; o som não os atravessa inteiro. Vazio: quebrado.
    std::vector<Slick> slicks;
    std::vector<float> floorSlips; // Escorregamento do piso, um por cômodo; vazio: nenhum.
    float damp = 1;                // Multiplica a umidade do piso externo.
    // Autorados na atmosfera da cena: hora do dia e clima (0 seco, 1 chuva, 2 tempestade) com que ela abre.
    std::optional<float> hour;
    std::optional<int> precipitation;
    std::vector<Paved> paving;     // Pista e calçada de fora; a primeira que contém o ponto decide.
    // Grade do terreno do pacote .studio; nulo nas casas antigas. `terrainSpawn` é o ponto de entrada em XZ.
    std::shared_ptr<const HeightGrid> heightGrid;
    OriginFrame frame; // Mesma base da vista; a grade compartilhada continua global.
    glm::dvec2 terrainXZ(glm::vec2 local) const { return frame.toGlobal(LocalXZ{local}).value; }
    glm::vec2 terrainSpawn{};
    // 0: firme; 1: sabão. Maior entre manchas, piso do cômodo e chuva no que está fora.
    float slip(glm::vec3 feet, float wetness) const;
    // Pé sobre piso pavimentado fora de casa; terra e fora de qualquer trecho dão falso.
    bool paved(glm::vec2 p) const;
    bool collides(int i) const { return i != floorLayer() && !removed[i]; }
    // Pose da folha da porta aberta em `angle` radianos: cosseno, seno e deslocamento em XZ.
    glm::vec4 swung(int door, float angle) const;
    uint32_t shifted{};  // Cresce quando uma peça sólida muda de lugar, some ou volta; os navegadores se refazem.
    // Puxador da folha `leaf` da porta `door`, do lado de `from`; `leaf` é o corpo que se move com ela.
    Grip knob(int door, const Body& leaf, glm::vec3 from) const;

    // Índices do plano do piso. Quem muda corpos, lajes ou zonas chama reindex(); com outra contagem, valem todos.
    void reindex() const;
    // Desloca toda a geometria da sala em `d` sem trocar a malha global: XZ nas áreas planas, y só em manchas e
    // marcas. Os índices são reconstruídos no fim; a base e `shifted` não mudam aqui.
    void translateGeometry(glm::vec3 d) {
        const glm::vec2 h{d.x,d.z};
        for (auto& zone : zones) zone.low += h, zone.high += h;
        for (auto& slab : slabs) slab.low += h, slab.high += h;
        for (auto& body : bodies) body.center += h;
        for (auto& pane : panes) if (pane.half != glm::vec2(0)) pane.center += h;
        for (auto& paved : paving) paved.center += h;
        terrainSpawn += h;
        if (stairs != glm::vec4(0)) stairs += glm::vec4(d.x,d.x,d.z,d.z);
        for (auto& flight : flights) flight.rect += glm::vec4(d.x,d.x,d.z,d.z);
        for (auto& slick : slicks) slick.center += d;
        for (auto& clue : clues) clue.at += d;
        reindex();
    }
    // Visitam, sem ordem e às vezes de novo, quem está perto; param quando `f` devolve verdadeiro.
    template<class F> bool bodiesAlong(glm::vec2 a, glm::vec2 b, float pad, F&& f) const {
        return bodyIndex.count() == bodies.size() ? bodyIndex.along(a,b,pad,f) : all(bodies.size(),f);
    }
    template<class F> bool slabsAlong(glm::vec2 a, glm::vec2 b, float pad, F&& f) const {
        return slabIndex.count() == slabs.size() ? slabIndex.along(a,b,pad,f) : all(slabs.size(),f);
    }
    template<class F> bool zonesAt(glm::vec2 p, F&& f) const {
        return zoneIndex.count() == zones.size() ? zoneIndex.in(p,p,f) : all(zones.size(),f);
    }
    // Cada corpo uma vez, em ordem. Os que se movem entram sempre.
    void bodiesIn(glm::vec2 low, glm::vec2 high, std::vector<int>& out) const;
    void bodiesNear(glm::vec2 a, glm::vec2 b, float pad, std::vector<int>& out) const;

private:
    template<class F> static bool all(size_t count, F&& f) {
        for (int i = 0; i < int(count); ++i) if (f(i)) return true;
        return false;
    }
    template<class F> void pick(std::vector<int>& out, F&& found) const;
    mutable Nearby bodyIndex, slabIndex, zoneIndex; // O índice de corpos deixa de fora os que se movem.
};

// Primeiro contato de um raio: distância, normal da face e corpo de Room (-2 laje, -3 terreno, -1 nenhum).
struct RayHit { float distance; glm::vec3 normal{}; int body = -1; };
RayHit rayBox(glm::vec3 from, glm::vec3 direction, glm::vec3 low, glm::vec3 high, float limit);
// O mesmo contra uma caixa girada, com `radius` de folga em volta; sem número de corpo.
RayHit rayBody(const Body& box, glm::vec3 from, glm::vec3 direction, float limit, float radius = 0);
} // namespace venn
