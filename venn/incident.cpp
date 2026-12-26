#include "incident.hpp"
#include "acoustics.hpp"
#include "audio.hpp"
#include "renderer.hpp"
#include "trace.hpp"
#include <nlohmann/json.hpp>
#include <SDL3/SDL_timer.h>
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <stdexcept>
#include <sys/socket.h>

namespace venn {
namespace {
using Json = nlohmann::json;

void transfer(int fd, void* data, size_t bytes, bool send) {
    auto* p = static_cast<char*>(data);
    while (bytes) {
        auto n = send ? ::send(fd,p,bytes,MSG_NOSIGNAL) : ::recv(fd,p,bytes,0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) throw std::runtime_error("Conexão com a simulação estrutural interrompida");
        bytes -= n;
        p += n;
    }
}

template<class T>
void receive(int fd, std::vector<T>& items, size_t limit) {
    uint32_t bytes;
    transfer(fd,&bytes,sizeof bytes,false);
    if (bytes % sizeof(T) || bytes / sizeof(T) > limit) throw std::runtime_error("Bloco estrutural inválido");
    items.resize(bytes/sizeof(T));
    transfer(fd,items.data(),bytes,false);
}
// Um impacto como scene/incident.py o lê.
struct Blow {
    glm::vec3 point;
    uint32_t destruction, centimeters, creature;
};
static_assert(sizeof(Blow) == 24);
} // namespace

Incident::Incident(int fd, Renderer& target, Acoustics& paths, Audio& audio, const OccurrenceSpec& spec)
    : game(target.room(), spec, Case::playerIn(target.room(), spec.player)), renderer(target), acoustics(paths), channel(fd), parasite(spec.parasite) {
    game.attachMedia(target, audio);
    if (parasite) behavior.emplace(target.room(), *parasite, acoustics, game.state);
}

void Incident::reroute() {
    if (behavior) behavior->rebuild(renderer.room());
    game.creatures.invalidate();
}

void Incident::rebuild(std::vector<Case::Impact>& impacts, bool restore, const Rubble::Snapshot* saved) {
    const auto start = SDL_GetTicksNS();
    Span span(Slice::Colliders);
    Room& room = renderer.world();
    if (impacts.empty()) {
        renderer.dynamics(nullptr);
        rubble.reset();
        applied = 0;
        // O mundo pode ter sofrido dano depois de um F5 com a casa intacta.
        if (original) {
            room = *original;
            renderer.fracture({});
            game.rebuild();
            game.creatures.invalidate();
        }
        return;
    }
    // Envie o histórico completo também no F9: o servidor não é dono da partida.
    uint32_t count = uint32_t(impacts.size());
    std::optional<Span> exchange(std::in_place,Slice::Structure);
    transfer(channel,&count,sizeof count,true);
    uint32_t previous = restore ? 0 : uint32_t(applied);
    transfer(channel,&previous,sizeof previous,true);
    std::vector<Blow> blows;
    blows.reserve(count);
    for (const auto& i : impacts) blows.push_back({i.point,i.destruction,i.centimeters,i.creature});
    transfer(channel,blows.data(),count*sizeof(Blow),true);
    std::vector<char> data;
    receive(channel,data,16*1024*1024);
    const auto result = Json::parse(data);
    if (result.contains("error")) throw std::runtime_error(result.at("error").get<std::string>());
    if (auto* trace = FrameTrace::active) trace->cutMs += result.at("ms").get<double>();
    exchange.reset();
    const auto inert = result.find("inert");
    if (inert != result.end() && !restore) {
        for (auto i = inert->rbegin(); i != inert->rend(); ++i) impacts.erase(impacts.begin()+i->get<std::ptrdiff_t>());
        count = uint32_t(impacts.size());
    }
    if (!result.contains("hidden")) { // Nenhum golpe mudou a casa.
        if (restore) throw std::runtime_error("Rombos incompatíveis com a planta");
        return;
    }
    if (!original) original.emplace(room);
    // No F9, só publicar após conferir as poses contra as formas refeitas pela planta.
    Room staged;
    auto& target = restore ? staged : room;
    target = *original;
    Breach breach;
    result.at("hidden").get_to(breach.hidden);
    for (const auto& id : result.at("removed")) target.removed.at(id.get<size_t>()) = 1;
    exchange.emplace(Slice::Structure);
    receive(channel,target.slabs,65536);
    receive(channel,target.flights,1024);
    receive(channel,breach.vertices,4000000);
    receive(channel,breach.indices,12000000);
    exchange.reset();
    if (restore && inert != result.end()) throw std::runtime_error("Rombos incompatíveis com a planta");
    for (const auto& row : result.at("bodies")) {
        auto [x,y,z,w,h,d] = row.get<std::array<float,6>>();
        target.bodies.push_back({{x,z},{w*.5f,d*.5f},{1,0},y-h*.5f,y+h*.5f});
        target.removed.push_back(0);
    }
    for (const auto& layer : result.at("layers")) target.soundMaterials.push_back(target.layerSounds.at(layer.get<size_t>()));
    for (const auto& id : result.at("broken_panes")) target.panes.at(id.get<size_t>()) = {};
    target.reindex();
    std::unique_ptr<Rubble> replacement;
    auto& simulation = restore ? replacement : rubble;
    if (!simulation) simulation = std::make_unique<Rubble>(target);
    else simulation->replaceRoom(target);
    simulation->collapse(result,saved);
    renderer.fracture(breach);
    if (restore) {
        room = std::move(staged);
        rubble = std::move(replacement);
        rubble->sync(room);
    }
    renderer.dynamics(rubble.get());
    game.rebuild();
    if (restore) game.creatures.invalidate(); // `behavior` recomeça com a sessão carregada.
    else reroute();
    applied = count;
    std::printf("Ruptura: %u impactos, %zu novos corpos, %zu triângulos remanescentes, %.2f ms de atualização\n",
                count,result.at("fragments").size(),breach.indices.size()/3,(SDL_GetTicksNS()-start)*1e-6);
}

bool Incident::clear(const View& view) {
    if (!rubble || !rubble->clear(view.eye,view.forward)) return false;
    rubble->sync(renderer.world());
    reroute();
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

void Incident::advance(Exploration& player, View& view, Audio& audio, float dt) {
    auto& state = game.state;
    const auto revision = game.loadRevision;
    const int previousSpeaker = state.speaking;
    const float before = state.elapsed;
    {
        Span span(Slice::Game);
        game.advance(player,view,audio,*this,dt);
    }
    const bool restored = revision != game.loadRevision;
    const bool ruptured = applied != game.impacts.size();
    if (ruptured) rebuild(game.impacts,false);
    if (restored) {
        if (parasite) behavior.emplace(renderer.room(),*parasite,acoustics,state);
        audio.reset();
    }
    const float step = game.paused() || restored ? 0.f : dt;
    if (step > 0) {
        if (rubble) {
            auto& room = renderer.world();
            const auto n = room.bodies.size();
            {
                Span span(Slice::Physics);
                rubble->advance(step);
            }
            Span span(Slice::Colliders);
            rubble->sync(room);
            if (room.bodies.size() != n) reroute();
        }
    }
    // O quadro da ruptura já paga o recorte; o som passa pelo rombo no seguinte.
    if (!ruptured) {
        Span span(Slice::Audio);
        acoustics.update(view);
    }
    player.bar(game.locked());
    if (behavior) behavior->bar(game.locked());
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
    if (const size_t first = applied; first != game.impacts.size()) {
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
