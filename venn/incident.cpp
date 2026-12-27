#include "incident.hpp"
#include "acoustics.hpp"
#include "audio.hpp"
#include "renderer.hpp"
#include "trace.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <ranges>
#include <utility>

namespace venn {

Incident::Incident(const std::filesystem::path& packagePath, Renderer& target, Acoustics& paths, Audio& audio, const OccurrenceSpec& spec)
    : game(target.room(), spec, Case::playerIn(target.room(), spec.player)),
      renderer(target), acoustics(paths),
      ruins_(target, Demolition::load(std::filesystem::path(packagePath).replace_extension(".estrutura"), packagePath),
            Case::shotLimit),
      parasite(spec.parasite) {
    game.attachMedia(target, audio);
    if (parasite) behavior.emplace(target.room(), *parasite, acoustics, game.state);
}

void Incident::reroute() {
    if (behavior) behavior->rebuild(renderer.room());
    game.creatures.invalidate();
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
    if (restore || kind == Kind::Whole) game.creatures.invalidate(); // `behavior` recomeça com a sessão carregada.
    else reroute();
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
    const auto past = size_t(std::ranges::count(game.impacts,!own,&Case::Impact::creature));
    if (past >= (own ? Case::shotLimit : Case::breachLimit)) return false;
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
    for (const auto& impact : game.impacts) if (impact.creature) for (size_t i = 0; i < game.creatures.size(); ++i) {
        const auto& creature = game.creatures.creature(i);
        const glm::vec3 from = creature.center(), feet = creature.feet(), hole = impact.point;
        const float radius = creature.species().model.radius;
        if (!creature.alive() || !creature.manifested() || creature.species().bodiless ||
            glm::distance(from,hole) > .01f*float(impact.centimeters)+radius+arm) continue;
        // O raio para na primeira peça, parede ou piso.
        const auto strike = [&](glm::vec3 a, glm::vec3 b) { return rubble->clear(a,b-a,glm::distance(a,b)+.05f); };
        const auto under = [&](glm::vec3 p) {
            return std::ranges::any_of(std::array{glm::vec2(0),glm::vec2(radius,0),glm::vec2(-radius,0),glm::vec2(0,radius),
                                                  glm::vec2(0,-radius)},[&](glm::vec2 d) {
                return strike(p+glm::vec3(d.x,0,d.y),{p.x+d.x,feet.y,p.z+d.y});
            });
        };
        const glm::vec3 beyond{2.f*hole.x-from.x,from.y,2.f*hole.z-from.z};
        if (strike(from,hole) || strike(from,{hole.x,feet.y,hole.z}) || under(from) || under(hole) || under(beyond)) {
            rubble->sync(renderer.world());
            reroute();
            return; // Uma peça por quadro.
        }
    }
}

void Incident::advance(Exploration& player, View& view, Audio& audio, float dt, const std::function<void()>& scene) {
    if (rubble) rubble->follow(renderer.world());
    auto& state = game.state;
    const auto revision = game.loadRevision;
    const int previousSpeaker = state.speaking;
    const float before = state.elapsed;
    {
        Span span(Slice::Game);
        game.advance(player,view,audio,*this,dt,scene);
    }
    const bool restored = revision != game.loadRevision;
    const bool unapplied = ruins_.applied() != game.impacts.size(), ruptured = std::exchange(broken_,false) || unapplied;
    if (unapplied) rebuild(game.impacts,false);
    if (restored) {
        if (parasite) behavior.emplace(renderer.room(),*parasite,acoustics,state);
        audio.reset();
    }
    const float step = game.paused() || restored ? 0.f : dt;
    if (step > 0 && ruins_.advance(step)) reroute();
    // O quadro da ruptura já paga o recorte; o som passa pelo rombo no seguinte.
    if (!ruptured) {
        Span span(Slice::Audio);
        acoustics.update(view);
    }
    if (behavior) behavior->bar(player.bolts());
    if (step > 0 && behavior) {
        Span span(Slice::Behavior);
        behavior->advance(state,view,step);
    }
    // Pose sem clipe próprio (parada ou andando) fica vazia: o corpo anda ou fica parada pela velocidade.
    if (behavior) {
        const auto clip = behavior->pose(state);
        state.actors[Parasite].action = clip == Species::Clip::Idle || clip == Species::Clip::Walk
            ? std::string_view{} : std::string_view{idOf(clip)};
    }
    for (int id = Mara; id < Parasite; ++id) {
        auto& actor = state.actors[id];
        if (actor.door < 0) {
            actor.reach.reset();
            continue;
        }
        player.open(actor.door);
        actor.reach = player.knob(actor.door,actor.feet+glm::vec3{0,1,0});
    }
    if (step > 0) {
        Span span(Slice::Behavior);
        game.advanceCreatures(player,view,acoustics,state.elapsed-before);
    }
    // Ainda neste quadro: um F5 no seguinte grava os rombos junto dos escombros deles.
    if (const size_t first = ruins_.applied(); first != game.impacts.size()) {
        rebuild(game.impacts,false);
        for (size_t i = first; i < game.impacts.size(); ++i) game.breached(game.impacts[i],view);
    } else if (step > 0 && rubble) clearBreaches();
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
