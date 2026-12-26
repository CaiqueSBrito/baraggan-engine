#include "solids.hpp"
#include "exploration.hpp"
#include "navigation.hpp"

#include <Jolt/Jolt.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/Memory.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/RegisterTypes.h>
#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>

namespace venn::solids {
namespace {
using glm::vec2;
using glm::vec3;

JPH::Vec3 toJolt(vec3 v) { return {v.x,v.y,v.z}; }

struct Rect { vec2 low, high; };

bool valid(Rect r) { return r.low.x < r.high.x && r.low.y < r.high.y; }

// Particiona apenas o retângulo original; as quatro faixas não se sobrepõem.
void subtract(Rect area, Rect hole, std::vector<Rect>& result) {
    const Rect overlap{glm::max(area.low,hole.low),glm::min(area.high,hole.high)};
    if (!valid(overlap)) {
        result.push_back(area);
        return;
    }
    for (Rect piece : {Rect{area.low,{overlap.low.x,area.high.y}},
                       Rect{{overlap.high.x,area.low.y},area.high},
                       Rect{{overlap.low.x,area.low.y},{overlap.high.x,overlap.low.y}},
                       Rect{{overlap.low.x,overlap.high.y},{overlap.high.x,area.high.y}}})
        if (valid(piece)) result.push_back(piece);
}

Rect footprint(const StairFlight& flight) {
    return {{flight.rect.x,flight.rect.z},{flight.rect.y,flight.rect.w}};
}

// Raio horizontal de volta do centro cobre qualquer yaw, então o teste não descarta colisor que toque a área.
bool touches(const FixedBox& box, const Area& area) {
    const vec2 p{box.center.x,box.center.z};
    const vec2 outside = glm::max(vec2{area.low.x,area.low.z} - p, 0.f) + glm::max(p - vec2{area.high.x,area.high.z}, 0.f);
    const float reach = glm::length(vec2{box.half.x,box.half.z});
    return glm::dot(outside,outside) <= reach*reach && box.center.y - box.half.y <= area.high.y &&
           box.center.y + box.half.y >= area.low.y;
}

} // namespace

JoltRuntime::JoltRuntime() {
    JPH::RegisterDefaultAllocator();
    JPH::Factory::sInstance = new JPH::Factory;
    JPH::RegisterTypes();
}

JoltRuntime::~JoltRuntime() {
    JPH::UnregisterTypes();
    delete JPH::Factory::sInstance;
    JPH::Factory::sInstance = nullptr;
}

std::shared_ptr<const JoltRuntime> joltRuntime() {
    static const auto runtime = std::make_shared<const JoltRuntime>();
    return runtime;
}

JPH::ShapeRefC boxShape(vec3 half) {
    // Recortes e detalhes finos podem ser menores que o raio padrão do Jolt.
    const float radius = std::min(.025f,.15f * std::min({half.x,half.y,half.z}));
    return new JPH::BoxShape(toJolt(half),radius);
}

FixedBox fixedBox(const Body& b) {
    return {{b.center.x,(b.bottom+b.top)*.5f,b.center.y},
            {b.half.x,(b.top-b.bottom)*.5f,b.half.y},-std::atan2(b.axis.y,b.axis.x)};
}

std::vector<FixedBox> fixedBoxes(const Room& room, const View* view, const Area* area) {
    if (!room.removed.empty() && room.removed.size() != room.bodies.size())
        throw std::invalid_argument("Máscara de colisores da casa incompatível");
    std::vector<FixedBox> result;
    result.reserve(room.bodies.size()+room.slabs.size()+room.flights.size()*36+1);
    auto add = [&](FixedBox box) {
        if (std::min({box.half.x,box.half.y,box.half.z}) <= 0.f) return;
        if (area && !touches(box,*area)) return;
        if (result.size() == maxFixed) throw std::length_error("Limite de colisores fixos do Jolt excedido");
        result.push_back(box);
    };
    auto prism = [&](Rect r, float bottom, float top) {
        const vec2 center = (r.low+r.high)*.5f, half = (r.high-r.low)*.5f;
        add({{center.x,(bottom+top)*.5f,center.y},{half.x,(top-bottom)*.5f,half.y},0.f});
    };
    // Blocks de parede/móveis e lajes vêm de listas diferentes no VG10.
    for (size_t i = 0; i < room.bodies.size(); ++i) {
        if (i == size_t(room.rug()) || (!room.removed.empty() && room.removed[i])) continue;
        FixedBox box = fixedBox(view ? posed(room,*view,int(i)) : room.bodies[i]);
        box.body = int(i);
        add(box);
    }

    // O solo exterior acompanha Exploration: nível zero fora do térreo e -12 cm sob ele.
    // Ele não usa Zone.floor para reconstruir nenhuma laje NAV1 removida.
    Rect lot{{-64.f,-64.f},{64.f,64.f}};
    for (const auto& zone : room.zones) {
        lot.low = glm::min(lot.low,zone.low-vec2(32.f));
        lot.high = glm::max(lot.high,zone.high+vec2(32.f));
    }
    prism(lot,-1.f,-.12f);
    std::vector<Rect> pieces{lot}, next;
    for (const auto& zone : room.zones) {
        if (zone.floor != 0.f) continue;
        next.clear();
        for (Rect piece : pieces) subtract(piece,{zone.low,zone.high},next);
        pieces.swap(next);
    }
    for (Rect piece : pieces) prism(piece,-.12f,0.f);

    if (room.hasNavigation) {
        for (const auto& slab : room.slabs) prism({slab.low,slab.high},slab.bottom,slab.top);
    } else {
        // Só no formato legado faltam as lajes. Não fechar o vão do patamar superior.
        for (const auto& zone : room.zones) {
            pieces.assign(1,{zone.low,zone.high});
            for (const auto& flight : room.flights) {
                if (zone.floor != flight.floor+3.f) continue;
                next.clear();
                for (Rect piece : pieces) subtract(piece,footprint(flight),next);
                pieces.swap(next);
            }
            for (Rect piece : pieces) prism(piece,zone.floor-(zone.floor == 0.f ? .12f : .06f),zone.floor);
        }
    }
    for (const auto& flight : room.flights) {
        const auto [left,right,first,last] = std::array{flight.rect.x,flight.rect.y,flight.rect.z,flight.rect.w};
        // Mesmos 18 espelhos e balanço de 18 mm da planta; não preencher o vão com uma rampa.
        constexpr int steps = StairFlight::steps;
        for (int i = 0; i < steps; ++i) {
            const float a = first+(last-first)*float(i)/steps;
            const float b = first+(last-first)*float(i+1)/steps;
            const float top = flight.floor+3.f*float(i+1)/steps;
            prism({{left,a},{right,b}},flight.floor,top-.04f);
            prism({{left,a-.018f},{right,b}},top-.04f,top);
        }
    }
    return result;
}

} // namespace venn::solids
