#include "pilot.hpp"
#include "case.hpp"
#include "../actors/creature.hpp"
#include "../gameplay/driving.hpp"
#include "../render/renderer.hpp"

#include <cstdio>
#include <stdexcept>

namespace venn {
using glm::vec2;
using glm::vec3;

namespace {
float squared(vec2 v) { return glm::dot(v,v); }
} // namespace

void Pilot::look(View& view, vec3 target) {
    auto delta = target-view.eye;
    // Exploration normaliza a projeção XZ mesmo quando não há movimento.
    if (squared(xz(delta)) < 1e-6f) delta.z = .002f;
    view.forward = glm::normalize(delta);
}

bool Pilot::walk(vec2 current, vec2 target, View& view, Movement& move, bool sprint) {
    const vec2 delta = target-current;
    if (squared(delta) <= .071f*.071f) return true;
    view.forward = point(glm::normalize(delta),0.f);
    move = {.direction = {0,1}, .sprint = sprint};
    return false;
}

void Pilot::fail(const char* reason, const Case& game, const Exploration& player, const View& view) const {
    const auto* zone = game.room_.zone(view.eye);
    char message[1024];
    std::snprintf(message,sizeof message,
        "resgate [%s, quadro %u, etapa %u, ponto %u]: %s. "
        "Olho=(%.2f,%.2f,%.2f), piso=%.2f, %s, alvo=%d, visita=%d; %s"
        "cartuchos=%d/%d, desfecho=%d, recebido=%d; jogo: %s",
        label_,frame_,ticks_,waypoint_,reason,view.eye.x,view.eye.y,view.eye.z,
        player.feet().y,zone ? zone->name : "Exterior",player.aimedBody(),int(game.visit()),situation(game).c_str(),
        game.loaded(),game.reserve(),int(game.outcome()),game.received(),game.feedback_.c_str());
    throw std::runtime_error(message);
}

Movement Pilot::input(Case& game, Exploration& player, const Room& room, View& view) {
    capture_ = nullptr;
    flashlight_ = false;
    if (done_) return {};
    ++frame_;
    ++ticks_;
    return play(game,player,room,view);
}

Movement Pilot::play(Case& game, Exploration& player, const Room& room, View& view) {
    const auto require = [&](bool ok, const char* message) { if (!ok) fail(message,game,player,view); };
    const auto& traces = game.spec_.traces;
    constexpr const char* steps[]{"chegada", "vestígios", "F5", "recebimento", "recebimento", "F9", "F9",
        "caderno", "relatório", "relatório", "fechamento"};
    label_ = steps[probe_];
    require(ticks_ <= frames(1800),"tempo esgotado aguardando a inspeção");
    Movement move{};
    switch (probe_) {
    case 0:
        if (ticks_ == 1) {
            require(!traces.empty() && !game.finished() && !game.tracesCollected() && !game.seated(),
                    "esperava uma ocorrência nova, a pé e com vestígios pendentes");
            view.forward = glm::normalize(vec3(0,1,-1)); // De costas para a casa: nada sob a mira.
            game.key(SDL_SCANCODE_O);
            press(SDL_SCANCODE_E);
        } else {
            require(!game.tracesCollected() && !game.received(),"registrou vestígio fora da mira ou pagou antes da hora");
            capture_ = "01-chegada";
            probe_ = 1;
            attempts_ = 0;
        }
        break;
    case 1: {
        // O tique seguinte ao O confere o registro; só então segue ao próximo vestígio.
        const auto& trace = traces[waypoint_];
        if (attempts_) {
            require(game.collected(waypoint_),"O não registrou o vestígio sob a mira");
            std::printf("Vestígio %s: registrado.\n",trace.id.c_str());
            attempts_ = 0;
            route_.reset();
            ++waypoint_;
            while (waypoint_ < traces.size() && !game.traceAvailable(waypoint_)) ++waypoint_;
            if (waypoint_ == traces.size()) {
                require(game.finished() && game.outcome() == Case::Outcome::Success && !game.received(),
                        "o último vestígio não encerrou o contrato");
                capture_ = "02-vestigios";
                probe_ = 2;
            }
            break;
        }
        if (glm::distance(xz(player.feet()),xz(trace.position)) > trace.reach*.75f) {
            const vec3 feet = player.feet();
            if (!route_) {
                const vec3 points[]{feet,trace.position};
                const auto terrain = surroundings(room,points);
                Navigator navigator(terrain,terrain.low,terrain.high);
                navigator.rebuild(room);
                navigator.updateGeometry(view,game.car_ ? std::optional{game.car_->footprint()} : std::nullopt);
                route_.emplace();
                const vec2 goal = xz(trace.position);
                navigator.seek(*route_,feet,{goal.x,support(room,goal,trace.position.y+.5f,terrain),goal.y},onFoot);
            }
            // Uma rota parcial termina perto; o resto é em linha reta.
            while (route_->next < route_->points.size() && walk(xz(feet),xz(route_->points[route_->next].p),view,move)) ++route_->next;
            if (route_->next == route_->points.size()) walk(xz(feet),xz(trace.position),view,move);
            break;
        }
        look(view,trace.position);
        if (game.prompt_ != "[O] Registrar vestígio") { // A dica vem no quadro seguinte ao da mira.
            require(++waiting_ < 4,"o vestígio não está à vista de perto");
            break;
        }
        waiting_ = 0;
        game.key(SDL_SCANCODE_O);
        attempts_ = 1;
        break;
    }
    case 2:
        revision_ = game.loadRevision;
        savedPosition_ = xz(player.feet());
        press(SDL_SCANCODE_F5);
        // Com a porta na mira o E é dela; o recebimento só vale, e só é anunciado, fora dela.
        require(game.focusedOnHouse(player) && game.prompt_.empty(),"o aviso prometeu o E que é da porta");
        view.forward = glm::normalize(vec3(0,.2f,-1));
        probe_ = 3;
        break;
    case 3:
        require(game.feedback_ == "Sessão salva.","F5 não confirmou o salvamento");
        require(!game.focusedOnHouse(player) && !game.prompt_.empty(),"o recebimento não foi anunciado");
        press(SDL_SCANCODE_E);
        probe_ = 4;
        break;
    case 4:
        require(game.received() == game.agreedPayment,"E não registrou a recompensa integral");
        press(SDL_SCANCODE_E);
        probe_ = 5;
        break;
    case 5:
        require(game.received() == game.agreedPayment,"o segundo E alterou o recebimento");
        press(SDL_SCANCODE_F9);
        probe_ = 6;
        break;
    case 6:
        // O recibo é gravado no arquivo na hora: recarregar não pode devolver o direito de receber.
        require(game.loadRevision == revision_+1 && game.finished() && xz(player.feet()) == savedPosition_ &&
                game.tracesCollected() == game.traceTotal_ && game.received() == game.agreedPayment,
                "F9 não restaurou os vestígios, o desfecho e o recibo");
        press(SDL_SCANCODE_N);
        probe_ = 7;
        break;
    case 7:
        require(game.page() == "caderno","N não abriu o caderno");
        capture_ = "03-caderno";
        probe_ = 8;
        break;
    case 8:
        press(SDL_SCANCODE_N);
        press(SDL_SCANCODE_F6);
        probe_ = 9;
        break;
    case 9:
        require(game.page() == "relatorio","F6 não abriu o relatório");
        capture_ = "04-relatorio";
        probe_ = 10;
        break;
    default:
        std::printf("Ocorrência encerrada: %zu vestígios, recebido %d.\n",traces.size(),game.received());
        done_ = true;
    }
    return move;
}
} // namespace venn
