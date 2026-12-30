#include "ruins.hpp"
#include "../render/renderer.hpp"
#include "../diagnostics/trace.hpp"

#include <cstdio>
#include <stdexcept>
#include <utility>

namespace venn {

Ruins::Ruins(Renderer& target, Demolition cutter, std::uint32_t shotCount)
    : renderer(target), demolition(std::move(cutter)), shots(shotCount) {}

bool Ruins::embed(glm::vec3& point, float reach) const {
    const OriginFrame& frame = renderer.world().frame;
    glm::vec3 global = glm::vec3(frame.toGlobal(LocalPoint{point}).value);
    if (!demolition.embed(global,reach)) return false;
    point = frame.toLocal(GlobalPoint{glm::dvec3(global)}).value;
    return true;
}

void Ruins::rebase(const OriginFrame& next) {
    if (original) {
        original->translate(glm::vec3(original->frame.global() - next.global()));
        original->frame = next;
    }
    if (rubble) rubble->follow(renderer.world());
}

Demolition::Result Ruins::cut(std::span<const Blow> blows, size_t applied) {
    const glm::dvec3 base = renderer.world().frame.global();
    if (base.x == 0.0 && base.z == 0.0) return demolition.rebuild(blows,applied,shots);
    const glm::vec3 offset(base);
    std::vector<Blow> global(blows.begin(), blows.end());
    for (Blow& blow : global) blow.point += offset;
    Demolition::Result result = demolition.rebuild(global,applied,shots);
    for (auto& box : result.bodies) box.center -= offset;
    for (auto& fragment : result.fragments)
        for (auto& box : fragment.boxes) box.center -= offset;
    for (auto& slab : result.slabs) {
        slab.x0 -= offset.x; slab.x1 -= offset.x;
        slab.z0 -= offset.z; slab.z1 -= offset.z;
    }
    for (auto& flight : result.flights) {
        flight.x0 -= offset.x; flight.x1 -= offset.x;
        flight.z0 -= offset.z; flight.z1 -= offset.z;
    }
    return result;
}

void Ruins::carve(Room& target, const Demolition::Result& result) {
    for (std::uint32_t id : result.removed) target.removed.at(id) = 1;
    target.slabs.clear();
    target.slabs.reserve(result.slabs.size());
    for (const auto& slab : result.slabs)
        target.slabs.push_back({{slab.x0,slab.z0},{slab.x1,slab.z1},slab.bottom,slab.top});
    target.flights.clear();
    target.flights.reserve(result.flights.size());
    for (const auto& flight : result.flights)
        target.flights.push_back({{flight.x0,flight.x1,flight.z0,flight.z1},flight.floor});
    for (const auto& box : result.bodies) {
        const glm::vec3 c = box.center;
        const glm::vec3 s = box.size;
        target.bodies.push_back({{c.x,c.z},{s.x*.5f,s.z*.5f},{1,0},c.y-s.y*.5f,c.y+s.y*.5f});
        target.removed.push_back(0);
    }
    for (std::uint32_t layer : result.layers) target.soundMaterials.push_back(target.layerSounds.at(layer));
    for (std::uint32_t id : result.brokenPanes) target.panes.at(id) = {};
    target.reindex();
}

Ruins::Outcome Ruins::rebuild(std::span<const Blow> blows, bool restore, const Rubble::Snapshot* saved) {
    const auto start = SDL_GetTicksNS();
    Span span(Slice::Colliders);
    Room& room = renderer.world();
    // A casa se refaz de `original`: o que uma regra mudou desde então vai junto.
    if (original && original->shifted != room.shifted) original->follow(room);
    if (blows.empty()) {
        // A cópia e o descarte da malha podem falhar; não solte os corpos antes disso.
        if (original) {
            Room staged = *original;
            renderer.fracture({});
            room = std::move(staged);
        }
        renderer.dynamics(nullptr);
        rubble.reset();
        applied_ = 0;
        if (!original) return {};
        return {Outcome::Kind::Whole,{}};
    }
    // Envie o histórico completo também no F9: a demolição não é dona da partida.
    Demolition::Result result;
    {
        Span exchange(Slice::Structure);
        result = cut(blows,restore ? 0 : applied_);
    }
    if (auto* trace = FrameTrace::active) trace->cutMs += result.ms;
    if (restore && (!result.changed || !result.inert.empty()))
        throw std::runtime_error("Rombos incompatíveis com a planta");
    if (!result.changed) return {Outcome::Kind::Same,std::move(result.inert)};
    if (!original) original.emplace(room);
    // No F9, só publicar após conferir as poses contra as formas refeitas pela planta.
    Room staged;
    Room& target = restore ? staged : room;
    target = *original;
    carve(target,result);
    std::unique_ptr<Rubble> replacement;
    auto& simulation = restore ? replacement : rubble;
    if (!simulation) simulation = std::make_unique<Rubble>(target);
    else simulation->replaceRoom(target);
    simulation->collapse(result.fragments,saved);
    const Breach breach{std::move(result.hidden),std::move(result.vertices),std::move(result.indices)};
    if (restore) replacement->sync(staged);
    renderer.fracture(breach);
    if (restore) {
        replacement->publish(room,std::move(staged));
        rubble = std::move(replacement);
    }
    renderer.dynamics(rubble.get());
    applied_ = blows.size()-result.inert.size();
    std::printf("Ruptura: %zu impactos, %zu novos corpos, %zu triângulos remanescentes, %.2f ms de atualização\n",
                applied_,result.fragments.size(),breach.indices.size()/3,(SDL_GetTicksNS()-start)*1e-6);
    return {Outcome::Kind::Broken,std::move(result.inert)};
}

void Ruins::check(std::span<const Blow> blows, const Rubble::Snapshot* saved) {
    const auto result = cut(blows,0);
    if (!result.changed || !result.inert.empty()) throw std::runtime_error("Rombos incompatíveis com a planta");
    Room staged = original ? *original : renderer.world();
    carve(staged,result);
    Rubble(staged).collapse(result.fragments,saved);
}

void Ruins::abandon() {
    renderer.dynamics(nullptr);
    rubble.reset();
    applied_ = 0;
    if (!original) return;
    Room& room = renderer.world();
    room.slabs = std::move(original->slabs);
    room.flights = std::move(original->flights);
    room.reindex();
    original.reset();
    renderer.fracture({});
}

bool Ruins::clear(glm::vec3 origin, glm::vec3 direction, float reach) {
    if (!rubble || !rubble->clear(origin,direction,reach)) return false;
    rubble->sync(renderer.world());
    return true;
}

bool Ruins::advance(float dt) {
    if (!rubble) return false;
    Room& room = renderer.world();
    const auto count = room.bodies.size();
    {
        Span span(Slice::Physics);
        rubble->advance(dt);
    }
    Span span(Slice::Colliders);
    rubble->sync(room);
    return room.bodies.size() != count;
}
} // namespace venn
