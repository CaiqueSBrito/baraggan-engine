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
    return slot == Parasite && spec_.parasite ? std::string_view(spec_.parasite->id) : residentIds[size_t(slot)];
}

void Case::blow(std::string_view id, vec3 point, vec3 direction, float force) {
    const float length = glm::length(direction);
    if (!(length > 1e-4f)) return;
    std::erase_if(blows_,[&](const Blow& b) { return b.id == id; });
    blows_.push_back({std::string(id),{point,direction/length,force}});
}

void Case::downed(std::vector<Downed>& out) {
    const auto first = out.size();
    if (vennCast()) for (int i = 0; i < ActorCount; ++i) {
        const auto& actor = state.actors[i];
        if (!actor.visible) continue;
        if (i < Parasite && (state.carried == i || state.support[i] >= 0)) continue;
        if (actor.alive && (i == Parasite || state.physical[i] != Physical::Critical)) continue;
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
    if (vennCast()) for (int i = 0; i < ActorCount; ++i) if (bodyId(i) == id) {
        state.actors[i].feet = feet;
        return true;
    }
    return false;
}

void Case::dress() {
    for (int i = 0; i < Parasite; ++i) {
        auto& marks = castMarks_[i] = consequences_.marks(i);
        // O morador do elenco leva também as marcas postas no NPC que ele encarna.
        for (const auto& npc : room_.npcs)
            if (spec_.embodies(npc.id) && npc.id.ends_with(residentIds[i]))
                for (const auto& mark : npc.marks) marks.add(mark);
        state.actors[i].marks = marks;
    }
    auto& bug = castMarks_[Parasite];
    bug.clear();
    if (parasiteHits_ > 0) {
        bug.add({.kind = MarkKind::Wound, .species = "manto", .amount = parasiteHits_ > 1 ? .55f : .25f});
        // Só o tiro no nódulo mata no primeiro acerto; a outra morte assim é a do hospedeiro.
        if (parasiteHits_ == 1 && !state.actors[Parasite].alive && consequences_.link() != P06Link::HostLost)
            bug.add({.kind = MarkKind::Wound, .species = "nodulo"});
    }
    state.actors[Parasite].marks = bug;
}
} // namespace venn
