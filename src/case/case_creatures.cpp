#include "case.hpp"
#include <glm/geometric.hpp>
#include <glm/gtc/quaternion.hpp>
#include <algorithm>

// Corpos, impulsos e marcas do elenco da ocorrência.
namespace venn {
namespace {
using glm::vec3;
constexpr int blowFrames = 2; // O golpe de um quadro só fere o morador no seguinte.
} // namespace

bool Case::claims(std::string_view id) const { return spec_.embodies(id); }

std::string_view Case::bodyId(int slot) const {
    return slot == beast() && spec_.castSpecies ? std::string_view(spec_.castSpecies->id) : state.members[size_t(slot)].id;
}

bool Case::stages(std::string_view body) const {
    for (int slot = 0; slot < int(state.members.size()); ++slot) if (bodyId(slot) == body) return true;
    return std::ranges::any_of(spec_.creatures,[&](const Habitat::Member& member) { return member.who.id == body; });
}

void Case::blow(std::string_view id, vec3 point, vec3 direction, float force) {
    const float length = glm::length(direction);
    if (!(length > 1e-4f)) return;
    std::erase_if(blows_,[&](const Blow& b) { return b.id == id; });
    blows_.push_back({std::string(id),{point,direction/length,force}});
}

void Case::downed(std::vector<Downed>& out) {
    const auto first = out.size();
    for (int i = 0; i < int(state.members.size()); ++i) {
        const auto& actor = state.actors[i];
        if (!actor.visible) continue;
        if (person(i) && (state.carried == i || state.support[i] >= 0)) continue;
        if (actor.alive && (!person(i) || state.physical[i] != Physical::Critical)) continue;
        out.push_back({.id = bodyId(i),.model = bodyId(i),.feet = actor.feet,
                       .orientation = glm::angleAxis(actor.yaw,vec3(0,1,0))});
    }
    for (auto& body : std::span(out).subspan(first)) {
        body.resting |= rested_;
        if (const auto hit = std::ranges::find(blows_,body.id,&Blow::id); hit != blows_.end()) body.hit = hit->impulse;
    }
    rested_ = false;
    std::erase_if(blows_,[](Blow& b) { return ++b.frames >= blowFrames; });
}

bool Case::lay(std::string_view id, vec3 feet) {
    for (int i = 0; i < int(state.members.size()); ++i) if (bodyId(i) == id) {
        state.actors[i].feet = feet;
        return true;
    }
    return false;
}

} // namespace venn
