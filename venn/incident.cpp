#include "incident.hpp"
#include "acoustics.hpp"
#include "audio.hpp"
#include "renderer.hpp"
#include "trace.hpp"
#include <nlohmann/json.hpp>
#include <SDL3/SDL_timer.h>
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
} // namespace

Incident::Incident(int fd, Renderer& target, Acoustics& paths, Audio& audio, const OccurrenceSpec& spec)
    : game(target.room(), spec), renderer(target), acoustics(paths), channel(fd) {
    game.attachMedia(target, audio);
    if (spec.venn()) behavior.emplace(target.room(), acoustics, game.state);
}

void Incident::rebuild(const std::vector<glm::vec3>& impacts, bool restore, const Rubble::Snapshot* saved) {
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
        }
        return;
    }
    // Envie o histórico completo também no F9: o servidor não é dono da partida.
    uint32_t count = uint32_t(impacts.size());
    std::optional<Span> exchange(std::in_place,Slice::Structure);
    transfer(channel,&count,sizeof count,true);
    uint32_t previous = restore ? 0 : uint32_t(applied);
    transfer(channel,&previous,sizeof previous,true);
    transfer(channel,const_cast<glm::vec3*>(impacts.data()),count*sizeof(glm::vec3),true);
    std::vector<char> data;
    receive(channel,data,16*1024*1024);
    const auto result = Json::parse(data);
    if (result.contains("error")) throw std::runtime_error(result.at("error").get<std::string>());
    if (auto* trace = FrameTrace::active) trace->cutMs += result.at("ms").get<double>();
    exchange.reset();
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
    for (const auto& row : result.at("bodies")) {
        auto [x,y,z,w,h,d] = row.get<std::array<float,6>>();
        target.bodies.push_back({{x,z},{w*.5f,d*.5f},{1,0},y-h*.5f,y+h*.5f});
        target.removed.push_back(0);
    }
    for (const auto& layer : result.at("layers")) target.soundMaterials.push_back(target.layerSounds.at(layer.get<size_t>()));
    for (const auto& id : result.at("broken_panes")) target.panes.at(id.get<size_t>()) = {};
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
    if (!restore && behavior) behavior->rebuild(room);
    applied = count;
    std::printf("Ruptura: %u impactos, %zu novos corpos, %zu triângulos remanescentes, %.2f ms de atualização\n",
                count,result.at("fragments").size(),breach.indices.size()/3,(SDL_GetTicksNS()-start)*1e-6);
}

bool Incident::clear(const View& view) {
    if (!rubble || !rubble->clear(view.eye,view.forward)) return false;
    rubble->sync(renderer.world());
    if (behavior) behavior->rebuild(renderer.room());
    return true;
}

void Incident::advance(Exploration& player, View& view, Audio& audio, float dt) {
    auto& state = game.state;
    const auto revision = game.loadRevision;
    const int previousSpeaker = state.speaking;
    {
        Span span(Slice::Game);
        game.advance(player,view,audio,*this,dt);
    }
    const bool restored = revision != game.loadRevision;
    const bool ruptured = applied != game.impacts.size();
    if (ruptured) rebuild(game.impacts,false);
    if (restored) {
        if (game.vennCast()) behavior.emplace(renderer.room(),acoustics,state);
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
            if (room.bodies.size() != n && behavior) behavior->rebuild(room);
        }
    }
    // O quadro da ruptura já paga o recorte; o som passa pelo rombo no seguinte.
    if (!ruptured) {
        Span span(Slice::Audio);
        acoustics.update(view);
    }
    if (step > 0 && behavior) {
        Span span(Slice::Behavior);
        behavior->advance(state,view,step);
    }
    if (state.speaking >= 0 && !game.paused()) {
        Span span(Slice::Audio);
        auto& actor = state.actors[state.speaking];
        actor.talk = audio.voice(state.speaking,actor.feet+glm::vec3{0,1.45f,0},
                                 game.speech(),game.speechRemaining());
    } else if (previousSpeaker >= 0) {
        audio.voice(-1,{},nullptr,0.f);
    }
}
} // namespace venn
