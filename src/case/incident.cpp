#include "incident.hpp"
#include "../audio/acoustics.hpp"
#include "../audio/audio.hpp"
#include "../render/renderer.hpp"
#include "../diagnostics/trace.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <ranges>
#include <utility>

namespace venn {

Incident::Incident(const std::filesystem::path& packagePath, Renderer& target, Acoustics& paths, Audio& audio, const OccurrenceSpec& spec)
    : opened(Case::open(target.room(), spec, Case::playerIn(target.room(), spec.player))), game(*opened),
      renderer(target), acoustics(paths),
      ruins_(target, Demolition::load(std::filesystem::path(packagePath).replace_extension(".estrutura"), packagePath),
            Case::shotLimit) {
    game.attachMedia(target, audio);
    game.inhabit(acoustics);
}

void Incident::reroute() {
    game.reroute();
    if (auto* wild = game.habitat()) wild->invalidate();
}

void Incident::rebuild(std::vector<Case::Impact>& impacts, bool restore, const Rubble::Snapshot* saved) {
    std::vector<Ruins::Blow> blows;
    blows.reserve(impacts.size());
    for (const auto& i : impacts) blows.push_back({i.point,i.destruction,i.centimeters,i.creature});
    using Kind = Ruins::Outcome::Kind;
    const auto [kind,inert] = ruins_.rebuild(blows,restore,saved);
    for (const uint32_t i : std::views::reverse(inert)) impacts.erase(impacts.begin()+std::ptrdiff_t(i));
    if (kind == Kind::Same) return;
    game.rebuild();
    if (restore || kind == Kind::Whole) {
        if (auto* wild = game.habitat()) wild->invalidate(); // O elenco recomeça com a sessão carregada.
    } else reroute();
}

std::optional<bool> Incident::strike(glm::vec3& point, glm::vec3 normal, int force, float radius, const Target& by) {
    constexpr float skin = .02f; // Metros da superfície atingida até o miolo da parede.
    const bool surface = normal != glm::vec3(0);
    if (game.props(by)) {
        point = game.giveWay(force,radius);
        return true;
    }
    if (!(surface && game.structural(point)) && !ruins_.embed(point,surface ? skin : reach)) return std::nullopt;
    const bool own = by.kind == Target::Kind::Player;
    const auto past = size_t(std::ranges::count(std::span(game.impacts).subspan(game.inherited),!own,&Case::Impact::creature));
    if (past >= (own ? Case::shotLimit : Case::breachLimit) || game.impacts.size() >= Case::impactLimit) return false;
    const Case::Impact blow{point,uint32_t(force),uint32_t(std::lround(100*radius)),!own,normal};
    const size_t before = game.impacts.size();
    game.impacts.push_back(blow);
    rebuild(game.impacts,false);
    if (game.impacts.size() == before) return false;
    broken_ = true;
    game.ruptured(blow);
    return true;
}

void Incident::clearBreaches() {
    constexpr float arm = .5f; // Alcance além do corpo e da borda do rombo.
    const auto* wild = game.habitat();
    if (!wild || wild->empty()) return;
    for (const auto& impact : game.impacts) if (impact.creature) for (size_t i = 0; i < wild->size(); ++i) {
        const auto& creature = wild->creature(i);
        const glm::vec3 from = creature.center(), feet = creature.feet(), hole = impact.point;
        const float radius = creature.species().model.radius;
        if (!creature.alive() || !creature.manifested() || creature.species().bodiless ||
            glm::distance(from,hole) > .01f*float(impact.centimeters)+radius+arm) continue;
        // O raio para na primeira peça, parede ou piso.
        const auto strike = [&](glm::vec3 a, glm::vec3 b) { return ruins_.rubble->clear(a,b-a,glm::distance(a,b)+.05f); };
        const auto under = [&](glm::vec3 p) {
            return std::ranges::any_of(std::array{glm::vec2(0),glm::vec2(radius,0),glm::vec2(-radius,0),glm::vec2(0,radius),
                                                  glm::vec2(0,-radius)},[&](glm::vec2 d) {
                return strike(p+glm::vec3(d.x,0,d.y),{p.x+d.x,feet.y,p.z+d.y});
            });
        };
        const glm::vec3 beyond{2.f*hole.x-from.x,from.y,2.f*hole.z-from.z};
        if (strike(from,hole) || strike(from,{hole.x,feet.y,hole.z}) || under(from) || under(hole) || under(beyond)) {
            ruins_.rubble->sync(renderer.world());
            reroute();
            return; // Uma peça por quadro.
        }
    }
}

void Incident::advance(Exploration& player, View& view, Audio& audio, float dt, const std::function<void()>& scene) {
    if (ruins_.rubble) ruins_.rubble->follow(renderer.world());
    const int previousSpeaker = game.state.speaking;
    {
        Span span(Slice::Game);
        game.advance(player,view,audio,*this,dt,scene);
    }
    finish(player,view,audio,dt,previousSpeaker);
}

void Incident::restored(Exploration& player, View& view, Audio& audio) {
    game.inhabit(acoustics);
    audio.reset();
    finish(player,view,audio,0.f,-1);
}

void Incident::finish(Exploration& player, View& view, Audio& audio, float dt, int previousSpeaker) {
    auto& state = game.state;
    const bool unapplied = ruins_.applied() != game.impacts.size(), ruptured = std::exchange(broken_,false) || unapplied;
    if (unapplied) rebuild(game.impacts,false);
    const float step = game.paused() ? 0.f : dt;
    if (step > 0 && ruins_.advance(step)) reroute();
    // O quadro da ruptura já paga o recorte; o som passa pelo rombo no seguinte.
    if (!ruptured) {
        Span span(Slice::Audio);
        acoustics.update(view);
    }
    {
        Span span(Slice::Behavior);
        game.behave(player,view,step);
    }
    for (size_t id = 0; id < state.members.size(); ++id) {
        if (state.members[id].creature) continue;
        auto& actor = state.actors[id];
        if (actor.door < 0) {
            actor.reach.reset();
            continue;
        }
        player.open(actor.door);
        actor.reach = player.knob(actor.door,actor.feet+glm::vec3{0,1,0});
    }
    if (step > 0 && ruins_.rubble) clearBreaches();
    if (state.speaking >= 0 && !game.paused()) {
        Span span(Slice::Audio);
        auto& actor = state.actors[state.speaking];
        actor.mouth = audio.voice(state.speaking,actor.feet+glm::vec3{0,game.lying(state.speaking) ? .25f : 1.45f,0},
                                  game.speech(),game.speechRemaining());
        actor.talk = actor.mouth.open;
    } else if (previousSpeaker >= 0) {
        audio.voice(-1,{},nullptr,0.f);
        state.actors[previousSpeaker].mouth = {};
    }
}
} // namespace venn
