#include "pilot.hpp"
#include "behavior.hpp"
#include "case.hpp"
#include "renderer.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <stdexcept>

namespace venn {
namespace {
using glm::vec2;
using glm::vec3;

constexpr vec3 up{0, 1, 0};
constexpr vec3 cabinEye{1.25f,1.48f,-5.19f};
constexpr vec2 railingCorner{-2.68f, -2.76f};
constexpr vec2 gardenCorner{3.05f, -2.76f};
constexpr vec2 bedPickup{-2.68f, -5.60f};
constexpr vec3 bedroomWall{2.49f,4.62f,10.25f};
constexpr vec2 laundryArch{3.65f, 9.55f};
constexpr vec2 kitchenArch{.85f, 7.85f};
constexpr vec2 diningAisle{3.52f, 7.85f};
constexpr vec2 liaApproach{.85f, 10.38f};
constexpr vec2 interviewRoute[]{ {3.52f,2.04f}, diningAisle, kitchenArch, {.85f,9.74f},
                                 kitchenArch, diningAisle, {3.52f,2.04f} };
constexpr vec2 soundPositions[]{ {5.06f,9.83f}, {5.05f,10.37f}, {4.72f,9.50f}, {5.42f,9.42f} };
constexpr vec2 bearings[]{ {1,0}, {.7071f,.7071f}, {0,1}, {-.7071f,.7071f},
                            {-1,0}, {-.7071f,-.7071f}, {0,-1}, {.7071f,-.7071f} };

vec2 xz(vec3 v) { return {v.x,v.z}; }
vec3 point(vec2 p, float y) { return {p.x,y,p.y}; }
float squared(vec2 v) { return glm::dot(v,v); }
float squared(vec3 v) { return glm::dot(v,v); }
vec3 midpoint(const Body& body) { return point(body.center,(body.bottom+body.top)*.5f); }

void look(View& view, vec3 target) {
    auto delta = target-view.eye;
    // Exploration normaliza a projeção XZ mesmo quando não há movimento.
    if (squared(xz(delta)) < 1e-6f) delta.z = .002f;
    view.forward = glm::normalize(delta);
}

bool walk(vec2 current, vec2 target, View& view, Movement& move, bool sprint = false) {
    const vec2 delta = target-current;
    if (squared(delta) <= .071f*.071f) return true;
    view.forward = point(glm::normalize(delta),0.f);
    move = {.direction = {0,1}, .sprint = sprint};
    return false;
}
} // namespace

bool Pilot::done() const { return stage_ == Stage::End; }
const char* Pilot::capture() const { return capture_; }

void Pilot::next(Stage stage, const char* mark) {
    stage_ = stage;
    ticks_ = waypoint_ = attempts_ = 0;
    capture_ = mark;
    if (mark) std::printf("Etapa %s: concluída.\n", mark);
}

[[noreturn]] void Pilot::fail(const char* reason, const Case& game, const Exploration& player,
                              const View& view) const {
    constexpr const char* phases[]{"cabine", "desembarque", "caçamba", "acesso frontal", "batida",
        "entrada", "entrevista", "saída de emergência", "escada", "amplificador", "F5", "ruptura", "alteração",
        "F9", "retorno", "posicionamento da caixa", "microfonia", "disparo", "pagamento", "balanço",
        "fechamento", "fim"};
    const auto* zone = game.room_.zone(view.eye);
    const auto& host = game.state.actors[Daren].feet;
    const auto& mara = game.state.actors[Mara].feet;
    const auto& bug = game.state.actors[Parasite].feet;
    char message[1024];
    const auto box = game.electronics_.center(speaker_);
    std::snprintf(message,sizeof message,
        "resgate [%s, quadro %u, etapa %u, ponto %u]: %s. "
        "Olho=(%.2f,%.2f,%.2f), piso=%.2f, %s, alvo=%d, visita=%d; "
        "Daren=(%.2f,%.2f,%.2f), Mara=(%.2f,%.2f,%.2f), VIG-001=(%.2f,%.2f,%.2f); "
        "caixa=(%.2f,%.2f,%.2f), microfonia=%.2f, janela=%.2f, cartuchos=%d/%d, "
        "desfecho=%d, recebido=%d; jogo: %s",
        phases[int(stage_)],frame_,ticks_,waypoint_,reason,view.eye.x,view.eye.y,view.eye.z,
        player.floor,zone ? zone->name : "Exterior",player.target,int(game.visit_),
        host.x,host.y,host.z,mara.x,mara.y,mara.z,bug.x,bug.y,bug.z,
        box.x,box.y,box.z,game.state.feedback,game.vulnerable_,
        game.loaded_,game.reserve_,int(game.outcome_),game.received_,game.feedback_.c_str());
    throw std::runtime_error(message);
}

bool Pilot::clearShot(const Case& game, const Exploration& player, vec3 eye, vec3 target) const {
    const vec3 delta = target-eye;
    const float distance = glm::length(delta);
    if (distance < .25f || distance > 6.f) return false;
    const vec3 dir = delta/distance;
    const float stop = game.solidHit(player,eye,dir,36.f).distance;
    if (stop <= distance+.03f) return false;

    // Margem conservadora para a carga inteira, inclusive atrás da criatura.
    const float planar = squared(xz(dir));
    for (int i = Mara; i < Parasite; ++i) {
        const auto& actor = game.state.actors[i];
        if (!actor.visible || !actor.alive) continue;
        const float reach = std::min(stop+.12f,glm::length(actor.feet-eye)+2.f);
        const float margin = .06f+.035f*reach;
        float first = 0.f, last = reach;
        if (std::abs(dir.y) > 1e-5f) {
            const float a = (actor.feet.y-margin-eye.y)/dir.y;
            const float b = (actor.feet.y+1.76f+margin-eye.y)/dir.y;
            first = std::max(first,std::min(a,b));
            last = std::min(last,std::max(a,b));
            if (first > last) continue;
        } else if (eye.y < actor.feet.y-margin || eye.y > actor.feet.y+1.76f+margin) continue;
        const vec2 offset = xz(actor.feet-eye);
        const float t = planar > 1e-6f ? std::clamp(glm::dot(xz(dir),offset)/planar,first,last) : first;
        if (squared(offset-xz(dir)*t) < (.44f+margin)*(.44f+margin)) return false;
    }
    return true;
}

bool Pilot::aimPlacement(const Case& game, const Exploration& player, View& view) const {
    const auto& host = game.state.actors[Daren];
    if (!host.visible || std::abs(host.feet.y-player.floor) > .08f) return false;
    const auto ears = host.feet+up*.70f;
    const auto start = host.feet+up*.88f;
    const auto& room = game.room_;
    const auto* laundry = room.zone(ears);
    if (!laundry || room.zone(view.eye) != laundry) return false;

    // Deixe espaço no lado oposto da caixa e vista desimpedida para o piso livre.
    // São sondagens de geometria; a caixa e o pouso reais continuam a cargo de Case.
    for (const float offset : {.65f,.50f,.80f}) {
        for (const auto away : bearings) {
            const vec3 landingDir = point(away,0.f);
            const vec3 base = host.feet-landingDir*offset;
            const auto delta = base-view.eye;
            const float range = glm::length(delta);
            if (range < .2f || range > 2.36f || squared(xz(delta)) < .01f) continue;
            const auto dir = delta/range;
            const auto hit = game.solidHit(player,view.eye,dir,2.4f);
            if (hit.normal.y < .9f || std::abs(hit.distance-range) > .07f) continue;
            const auto speaker = view.eye+dir*hit.distance+hit.normal*.12f;
            if (room.zone(speaker) != laundry || !game.at(view,speaker,2.20f)) continue;
            const float open = game.solidHit(player,start,landingDir,2.05f).distance;
            if (open < 1.22f) continue;
            const auto lane = start+landingDir*(open-.32f);
            const auto floor = game.solidHit(player,lane,-up,3.f);
            if (std::abs(lane.y-floor.distance-player.floor) > .11f) continue;
            if (!clearShot(game,player,view.eye,lane-up*(floor.distance-.30f))) continue;
            view.forward = dir;
            return true;
        }
    }
    return false;
}

// Procura, numa das oito direções, a parede mais próxima (até 2 m) que não seja a direção `avoid`; aponta a câmera para ela.
bool Pilot::aimWall(const Case& game, const Exploration& player, View& view, vec3 avoid) const {
    for (const auto away : bearings) {
        const vec3 dir = point(away,0.f);
        if (glm::dot(dir,avoid) > .99f) continue;
        const auto hit = game.solidHit(player,view.eye,dir,2.6f);
        if (hit.distance >= 2.f || hit.distance < .15f || std::abs(hit.normal.y) >= .5f) continue;
        view.forward = dir;
        return true;
    }
    return false;
}

Movement Pilot::input(Case& game, Exploration& player, const Room& room, View& view) {
    capture_ = nullptr;
    if (done()) return {};
    ++frame_;
    ++ticks_;
    const auto require = [&](bool ok, const char* message) { if (!ok) fail(message,game,player,view); };
    const auto carrying = [&] { return game.electronics_.carried(venn::DeviceKind::Amplifier) == speaker_; };
    require(ticks_ <= 1800 && frame_ <= 7200,"tempo esgotado aguardando a etapa");
    require(game.state.actors[Daren].alive && game.state.actors[Mara].alive && !game.playerFatal_,
            "o resgate íntegro ficou impossível");
    require(!game.paused() || stage_ == Stage::Balance || stage_ == Stage::Close || stage_ == Stage::Stock ||
            (stage_ == Stage::Interview && probe_ == 4),
            "o caderno interrompeu o roteiro");

    Movement move{};
    const auto go = [&](vec2 target, bool sprint = false) { return walk(player.position,target,view,move,sprint); };
    const auto path = [&](const auto& points, bool sprint = false) {
        if (waypoint_ < std::size(points) && go(points[waypoint_],sprint)) ++waypoint_;
        return waypoint_ == std::size(points);
    };
    const auto resident = [&](Resident id) { look(view,game.state.actors[id].feet+up*1.2f); };
    require(game.frontDoor_ >= 0 && game.frontDoor_ < room.doors,"porta frontal ausente do pacote");
    const int front = game.frontDoor_;
    const auto& leaf = room.bodies[front];
    const vec2 facade = leaf.center;
    const vec2 doorstep = facade-vec2(0,1.20f);
    const vec2 entrance = facade+vec2(0,1.57f);
    const auto& door = player.doors[front];
    const float stairX = (room.stairs.x+room.stairs.y)*.5f;
    const vec2 stairBase{stairX,room.stairs.z-.60f};
    const vec2 stairTop{stairX,room.stairs.w+.38f};
    const vec2 upperHall{liaApproach.x,stairTop.y};
    using enum Stage;

    switch (stage_) {
    case Cabin:
        require(&room == &game.room_ && &room == &player.room && game.seated() && !game.supplied_ &&
                squared(view.eye-cabinEye) < .08f*.08f &&
                !game.finished() && room.stairs.y-room.stairs.x > 1.f && room.stairs.w-room.stairs.z > 4.f,
                "esperava a ocorrência nova na picape e a planta Venn com escada");
        look(view,midpoint(leaf));
        next(Exit,"01-cabine");
        break;
    case Exit:
        if (ticks_ == 1) game.key(SDL_SCANCODE_E);
        else {
            require(!game.seated(),"E não desembarcou da cabine");
            look(view,game.tailgate_);
            next(Tailgate,"02-desembarque");
        }
        break;
    case Tailgate: {
        static constexpr vec2 route[]{gardenCorner,railingCorner,bedPickup};
        if (game.supplied_) {
            require(game.reserve_ == 12 && game.loaded_ == 0,"kit sem os cartuchos esperados");
        next(Stock,"03-kit");
        } else if (path(route,true)) {
            look(view,game.tailgate_);
            require(game.at(view,game.tailgate_,2.2f),"sem acesso à caçamba pelo lado esquerdo da picape");
            require(attempts_++ == 0,"J não retirou o kit");
            game.key(SDL_SCANCODE_J);
        }
        break;
    }
    case Stock: {
        // Caçamba aberta junto da picape: cada item sai, vai à mão, é equipado e guardado; depois espingarda, escape e a mão do J.
        static constexpr Tool order[]{Tool::Camera, Tool::Sensor, Tool::Recorder, Tool::ContactMic,
            Tool::Ultraviolet, Tool::Thermal, Tool::SampleKit};
        const auto& inv = game.inventory_;
        if (ticks_ == 1) {
            for (std::size_t i = 0; i < kStockableCount; ++i) handBefore_[i] = inv.inHand(Tool(i));
            equippedBefore_ = inv.equipped();
            game.key(SDL_SCANCODE_TAB);
            require(game.inventoryOpen(),"TAB não abriu o inventário");
            capture_ = "inventario";
        } else if (stockItem_ < std::size(order)) {
            const Tool tool = order[stockItem_];
            const int total = inv.inHand(tool) + inv.inDepot(tool);
            if (stockPhase_ == 0) {
                const int hand = inv.inHand(tool);
                if (inv.inDepot(tool) > 0)
                    require(game.withdrawItem(tool) == Refusal::None && inv.inHand(tool) == hand + 1,"a retirada da caçamba não passou para a mão");
                require(game.equipItem(tool) == Refusal::None && inv.equipped() == tool,"o item não ficou equipado na mão");
                require(inv.inHand(tool) + inv.inDepot(tool) == total,"o total do item mudou ao equipar");
                if (stockItem_ == 0) capture_ = "inventario-equipado";
                stockPhase_ = 1;
            } else {
                if (inv.equipped() == tool) game.stowTool();
                require(game.storeItem(tool) == Refusal::None && inv.equipped() != tool,"o item não foi guardado");
                require(inv.inHand(tool) + inv.inDepot(tool) == total,"o total do item mudou ao guardar");
                ++stockItem_;
                stockPhase_ = 0;
            }
        } else if (stockTail_ == 0) {
            require(game.equipItem(Tool::Shotgun) == Refusal::None && inv.equipped() == Tool::Shotgun,"a espingarda não equipou junto da caçamba");
            game.stowTool();
            require(!inv.equipped(),"stowTool não guardou a espingarda");
            ++stockTail_;
        } else if (stockTail_ == 1) {
            require(game.equipItem(Tool::Camera) == Refusal::None && inv.equipped() == Tool::Camera,"a câmera não equipou com o painel aberto");
            require(game.escape() && !game.inventoryOpen(),"o primeiro escape não fechou o painel");
            ++stockTail_;
        } else if (stockTail_ == 2) {
            require(game.escape() && !inv.equipped(),"o segundo escape não guardou a ferramenta");
            ++stockTail_;
        } else if (stockTail_ == 3) {
            require(!game.escape(),"o terceiro escape devolveu true sem nada aberto ou equipado");
            std::printf("Etapa 03a-esc: concluída.\n");
            ++stockTail_;
        } else if (stockTail_ == 4) {
            // Lanterna UV sem alvo: retirada e equipada; E pede escombro que não existe aqui, e a mensagem diz que a ferramenta ainda não funciona.
            const Tool uv = Tool::Ultraviolet;
            const int uvHand = inv.inHand(uv);
            require(game.withdrawItem(uv) == Refusal::None && inv.inHand(uv) == uvHand+1,"a lanterna UV não saiu da caçamba");
            require(game.equipItem(uv) == Refusal::None && inv.equipped() == uv,"a lanterna UV não ficou equipada");
            game.key(SDL_SCANCODE_E);
            ++stockTail_;
        } else if (stockTail_ == 5) {
            const std::string expected = std::string(toolSpec(Tool::Ultraviolet).name) + ": ainda não funciona nesta versão.";
            require(game.feedback_ == expected,"E sem alvo não mostrou que a lanterna UV ainda não funciona");
            game.stowTool();
            require(game.storeItem(Tool::Ultraviolet) == Refusal::None && inv.inHand(Tool::Ultraviolet) == 0,"a lanterna UV não voltou à caçamba");
            std::printf("Etapa 04-uv-sem-alvo: concluída.\n");
            ++stockTail_;
        } else {
            for (std::size_t i = 0; i < kStockableCount; ++i) {
                const Tool tool = Tool(i);
                const int hand = inv.inHand(tool);
                if (hand < handBefore_[i])
                    require(game.withdrawItem(tool) == Refusal::None && inv.inHand(tool) == hand + 1,"não devolveu o item à mão do J");
                require(inv.inHand(tool) == handBefore_[i],"a mão não voltou ao estado do J");
            }
            if (equippedBefore_) require(game.equipItem(*equippedBefore_) == Refusal::None,"a ferramenta de antes do J não voltou à mão");
            next(Front,"03a-inventario");
        }
        break;
    }
    case Front: {
        // Ida e volta pela frente dos canteiros. Entre picape e canteiro não cabe o jogador.
        const vec2 route[]{railingCorner,gardenCorner,{facade.x,gardenCorner.y},doorstep};
        if (path(route,true)) {
            look(view,midpoint(leaf));
            next(Probe);
        }
        break;
    }

    case Probe: {
        // Prova da caçamba longe e da armadilha: uma parede, uma segunda recusada e a recolha. Depois a captura das teclas do HUD.
        const auto& inv = game.inventory_;
        if (probe_ == 0) {
            require(!game.nearCargo(view),"a rota ainda estava junto à caçamba");
            const int hand = inv.inHand(Tool::Recorder), depot = inv.inDepot(Tool::Recorder);
            require(game.withdrawItem(Tool::Recorder) == Refusal::NotNearCargo,"a caçamba longe não recusou a retirada");
            require(inv.inHand(Tool::Recorder) == hand && inv.inDepot(Tool::Recorder) == depot,"a recusa longe mudou as quantidades");
            std::printf("Etapa 03b-caçamba-longe: concluída.\n");
            capture_ = "hud-teclas";
            ++probe_;
        } else if (probe_ == 1) {
            // Y é enfileirado e só age no advance: a checagem fica no quadro seguinte.
            if (attempts_ == 0) {
                require(inv.trapStock() == 1,"a armadilha não estava no estoque");
                require(aimWall(game,player,view,{0,0,0}),"sem parede válida diante da rota");
                trapWall_ = view.forward;
                game.key(SDL_SCANCODE_Y);
                ++attempts_;
            } else {
                require(inv.trapStock() == 0,"Y diante da parede não instalou a armadilha");
                std::printf("Etapa 03b-armadilha-instalada: concluída.\n");
                ++probe_;
                attempts_ = 0;
            }
        } else if (probe_ == 2) {
            // Y numa porta mexe na vedação dela: a mira só recebe Y quando o alvo lido não é porta.
            // Fase 0 aponta a próxima parede livre; fase 1 confere o alvo no quadro seguinte; fase 2 confere a recusa.
            const bool doorAimed = player.target >= 0 && player.target < game.room_.doors;
            if (attempts_ == 0) {
                bool found = false;
                for (; !found && wallTry_ < 8; ++wallTry_) {
                    const vec3 dir = point(bearings[wallTry_],0.f);
                    if (glm::dot(dir,trapWall_) > .99f) continue;
                    const auto hit = game.solidHit(player,view.eye,dir,2.6f);
                    if (hit.distance >= 2.f || hit.distance < .15f || std::abs(hit.normal.y) >= .5f) continue;
                    view.forward = dir;
                    found = true;
                }
                require(found,"sem parede livre para a segunda recusa");
                attempts_ = 1;
            } else if (attempts_ == 1) {
                if (doorAimed) { attempts_ = 0; }
                else { game.key(SDL_SCANCODE_Y); attempts_ = 2; }
            } else {
                require(inv.trapStock() == 0 && game.feedback_ == std::string(refusalText(Refusal::NoTrap)),"a segunda armadilha não foi recusada sem estoque");
                std::printf("Etapa 03b-armadilha-recusada: concluída.\n");
                ++probe_;
                attempts_ = 0;
                wallTry_ = 0;
            }
        } else {
            if (attempts_ == 0) {
                view.forward = trapWall_;
                game.key(SDL_SCANCODE_Y);
                ++attempts_;
            } else {
                require(inv.trapStock() == 1 && game.feedback_ == "Armadilha recolhida; volta ao estoque.","Y na armadilha não a recolheu");
                probe_ = 0;
                next(Knock,"03b-armadilha-recolhida");
            }
         }
        break;
    }
    case Knock:
        look(view,midpoint(leaf));
        if (probe_ == 0) {
            // Prova H em campo: equipa o martelo e mostra a mensagem honesta de ferramenta sem uso.
            if (attempts_ == 0) {
                require(game.inventory_.equipped() != Tool::Hammer,"o martelo já estava equipado antes da prova");
                game.key(SDL_SCANCODE_H);
                ++attempts_;
            } else {
                require(game.inventory_.equipped() == Tool::Hammer,"H não equipou o martelo em campo");
                require(game.feedback_ == "Martelo: ainda não funciona nesta versão.",
                        "H não respondeu que o martelo ainda não funciona");
                std::printf("Prova H em campo: equipa o martelo e responde que ainda não funciona nesta versão: concluída.\n");
                std::printf("Etapa 03c-martelo: concluída.\n");
                game.stowTool();
                require(!game.inventory_.equipped(),"o martelo não foi guardado após a prova");
                probe_ = 1;
                attempts_ = 0;
            }
        } else if (probe_ == 1) {
            // Prova L: a porta começa trancada; destranca, tranca e destranca de novo antes de bater.
            if (attempts_ == 0) {
                if (player.target != front) break;
                require(game.locked_[front] && !door.open && door.angle < .03f,"a porta da frente não estava trancada e fechada");
                game.key(SDL_SCANCODE_L);
                attempts_ = 1;
            } else if (attempts_ == 1) {
                require(!game.locked_[front] && game.feedback_ == "Trinco liberado.","L não destrancou a porta mirada");
                game.key(SDL_SCANCODE_L);
                attempts_ = 2;
            } else if (attempts_ == 2) {
                require(game.locked_[front] && game.feedback_ == "Trinco fechado.","L não trancou a porta mirada");
                game.key(SDL_SCANCODE_L);
                attempts_ = 3;
            } else {
                require(!game.locked_[front] && game.feedback_ == "Trinco liberado.","L não voltou a destrancar a porta mirada");
                std::printf("Prova L tranca e destranca a porta mirada: concluída.\n");
                probe_ = 2;
                attempts_ = 0;
            }
        } else if (game.visit_ == Case::DoorVisit::Open) {
            require(!game.locked_[front] && door.open,"a recepção não liberou a porta");
            if (door.angle >= 1.53f) next(Enter,"04-porta-aberta");
        } else if (game.visit_ == Case::DoorVisit::Waiting && player.target == front) {
            require(attempts_++ == 0,"I não registrou a batida na porta");
            game.key(SDL_SCANCODE_I);
        }
        break;
    case Enter:
        if (go(entrance)) {
            require(game.visit_ == Case::DoorVisit::Received && room.zone(view.eye) && player.grounded,
                    "o limiar da entrada não foi cruzado");
            probe_ = 0;
            next(Interview,"05-entrada");
        }
        break;
    case Interview: {
        const auto& mara = game.state.actors[Mara];
        const auto aimMara = [&]() { look(view,mara.feet+up*.75f); };
        if (ticks_ == 1 && game.trauma_[Mara].deadline <= 0.f) {
            // Injeta um ferimento real no modelo só para provar o resgate por E; é desfeito ao final.
            game.trauma_[Mara] = {game.state.elapsed+3600.f/game.clockScale,0.f,false,false};
        }
        if (probe_ < 7) {
            aimMara();
            if (probe_ == 0) {
                if (game.casualtyAimed(view) == Mara) {
                    game.key(SDL_SCANCODE_E);
                    probe_ = 1;
                } else if (game.nearbyResident(view,2.25f) == Mara) {
                    go(xz(mara.feet),false);
                } else if (path(interviewRoute)) {
                    waypoint_ = 0;
                }
            } else if (probe_ == 1) {
                if (game.aid_ == Mara && game.trauma_[Mara].treatment >= .15f) {
                    game.release(SDL_SCANCODE_E);
                    probe_ = 2;
                }
            } else if (probe_ == 2) {
                require(game.aid_ == -1 && game.trauma_[Mara].treatment == 0.f &&
                        game.feedback_ == "Socorro interrompido.",
                        "soltar E não interrompeu o socorro");
                std::printf("Prova socorro interrompido ao soltar E: concluída.\n");
                require(game.casualtyAimed(view) == Mara,"Mara saiu da mira antes da retomada do socorro");
                game.key(SDL_SCANCODE_E);
                probe_ = 3;
            } else if (probe_ == 3) {
                if (game.aid_ == Mara && game.trauma_[Mara].treatment >= .15f) {
                    game.key(SDL_SCANCODE_TAB);
                    probe_ = 4;
                }
            } else if (probe_ == 4) {
                require(game.paused() && game.inventoryOpen_ && game.aid_ == -1 &&
                        game.trauma_[Mara].treatment == 0.f && game.feedback_ == "Socorro interrompido.",
                        "abrir o painel com Tab não interrompeu o socorro");
                std::printf("Prova socorro interrompido ao abrir painel (Tab): concluída.\n");
                game.release(SDL_SCANCODE_E);
                game.key(SDL_SCANCODE_TAB);
                probe_ = 5;
            } else if (probe_ == 5) {
                require(!game.paused() && game.aid_ == -1 && !game.holdingE_,"o painel não fechou ou o socorro continuou após Tab");
                require(game.casualtyAimed(view) == Mara,"Mara saiu da mira antes do socorro final");
                game.key(SDL_SCANCODE_E);
                probe_ = 6;
            } else {
                if (game.trauma_[Mara].stabilized) {
                    require(game.aid_ == -1 && game.trauma_[Mara].treatment == 0.f,
                            "segurar E não concluiu o socorro de Mara");
                    std::printf("Prova socorro segurando E concluído: concluída.\n");
                    game.release(SDL_SCANCODE_E);
                    game.trauma_[Mara] = {}; // desfaz o ferimento sintético da prova
                    probe_ = 7;
                    attempts_ = 0;
                }
            }
            break;
        }
        resident(Mara);
        if (game.interviews_[Mara] > 0) {
            require(game.state.speaking == Mara && (game.evidence_ & (1u << int(Case::Evidence::Denial))),
                    "a primeira conversa não registrou a denúncia de Mara");
            // Fecha o painel de entrevista (Esc) antes de reabrir a porta;
            // aberto, ele trava allowsInteraction e zera o movimento.
            game.key(SDL_SCANCODE_ESCAPE);
            const unsigned visited = waypoint_;
            next(Reopen,"06-conversa-mara");
            waypoint_ = visited;
        } else if (game.nearbyResident(view,2.25f) == Mara) {
            require(attempts_++ == 0,"I não iniciou a entrevista com Mara");
            game.key(SDL_SCANCODE_I);
        } else {
            // Mara pode ter partido da entrada para a cozinha durante a aproximação.
            if (path(interviewRoute)) waypoint_ = 0;
        }
        break;
    }
    case Reopen:
        // A recepção encosta a porta; deixe a saída destrancada e aberta com E.
        if (waypoint_) {
            if (go(interviewRoute[waypoint_-1])) --waypoint_;
            break;
        }
        if (!go(entrance)) break;
        look(view,midpoint(leaf));
        if (attempts_) {
            require(door.open,"E não reabriu a porta da frente");
            if (door.angle >= 1.53f) {
                game.key(SDL_SCANCODE_0);
                game.key(SDL_SCANCODE_R);
                next(Climb);
            }
        } else if (door.angle < .03f && player.target == front) {
            require(!player.focused() && player.trigger < 0 && player.evidence < 0,
                    "o alvo de E não é a folha da porta");
            // Mesma ordem do teclado: o caso recebe a tecla antes de liberar a interação.
            game.key(SDL_SCANCODE_E);
            require(game.allowsInteraction(player),"o caso negou E na porta da frente");
            ++attempts_;
            player.interact();
            game.release(SDL_SCANCODE_E);
        }
        break;
    case Climb: {
        const vec2 route[]{stairBase,stairTop};
        if (path(route)) {
            require(player.grounded && player.floor >= 2.99f,"não alcançou o patamar sobre a escada");
            look(view,point(upperHall,view.eye.y));
            next(Collect,"07-patamar");
        }
        break;
    }
    case Collect: {
        const vec2 route[]{upperHall,liaApproach};
        if (speaker_.empty()) speaker_ = game.electronics_.find(venn::DeviceKind::Amplifier,[](vec3) { return true; });
        require(!speaker_.empty(),"a casa não tem amplificador");
        const auto box = game.electronics_.center(speaker_);
        if (carrying()) {
            require(!game.electronics_.windowOpen(),"o painel do amplificador não fechou ao passar a caixa à mão");
            std::printf("Prova T amplificador: painel aberto e caixa recolhida: concluída.\n");
            next(Save,"08-amplificador-recolhido");
        } else if (path(route)) {
            look(view,box);
            require(game.at(view,box,2.15f),"amplificador sem alcance no quarto de Lia");
            if (attempts_ == 0) {
                game.key(SDL_SCANCODE_T);
                ++attempts_;
            } else if (attempts_ == 1) {
                require(game.electronics_.windowOpen(),"T não abriu o painel do amplificador");
                capture_ = "08a-painel-amplificador";
                ++attempts_;
            } else {
                require(game.electronics_.windowOpen(),"o painel do amplificador fechou antes de pegar a caixa");
                game.electronics_.setAmpCarried(speaker_,true);
                game.electronics_.closePanel();
                ++attempts_;
            }
        }
        break;
    }
    case Save:
        if (ticks_ == 1) {
            require(game.inventory_.equipped() == Tool::Shotgun && game.loaded_ >= 2 && carrying(),
                    "checkpoint sem equipamento pronto");
            savedPosition_ = player.position;
            savedForward_ = view.forward;
            savedAmplifier_ = game.electronics_.center(speaker_);
            savedLoaded_ = game.loaded_;
            revision_ = game.loadRevision;
            game.key(SDL_SCANCODE_F5);
        } else {
            require(game.feedback_ == "Sessão salva.","F5 não confirmou o salvamento");
            next(Breach,"09-f5-salvo");
        }
        break;
    case Breach: {
        view.flashlight = true;
        look(view,bedroomWall);
        const auto behind = bedroomWall+vec3(.32f,0,0);
        if (ticks_ == 1) {
            const auto hit = game.solidHit(player,view.eye,view.forward,3.f);
            require(hit.body >= 0 && squared(view.eye+view.forward*hit.distance-bedroomWall) < .01f &&
                    !lineOfSight(room,view,view.eye,behind),"a divisória de Lia já estava aberta ou inacessível");
            wall_ = hit.body;
            originalBodies_ = room.bodies.size();
            capture_ = "09a-divisoria";
        } else if (ticks_ == 2) {
            game.key(SDL_SCANCODE_Z);
            game.key(SDL_SCANCODE_RETURN);
        } else if (ticks_ == 3) {
            require(game.loaded_ == savedLoaded_-1 && game.impacts.size() == 1 && game.state.damaged &&
                    !room.collides(wall_), "a carga não removeu a parede original");
            brokenBodies_ = room.bodies.size();
        } else if (ticks_ == 16) {
            capture_ = "09b-queda";
        } else if (ticks_ > 60 && room.bodies.size() > brokenBodies_) {
            require(lineOfSight(room,view,view.eye,behind) &&
                    game.solidHit(player,view.eye,view.forward,3.f).distance > glm::length(behind-view.eye),
                    "o rombo não abriu a visão e a linha de tiro");
            std::printf("Escombros em repouso: %zu colisores após %u passos.\n",
                        room.bodies.size()-brokenBodies_,ticks_-2);
            next(Change,"09c-rombo");
        }
        break;
    }
    case Change:
        if (ticks_ == 1) require(game.equipItem(Tool::SampleKit) == Refusal::None,"o kit não entrou na mão pelo caso");
        if (go(liaApproach-vec2(0,.60f))) {
            require(game.inventory_.equipped() == Tool::SampleKit && squared(player.position-savedPosition_) > .40f*.40f,
                    "faltou alteração real da ferramenta e da posição após F5");
            next(Restore,"10-estado-alterado");
        }
        break;
    case Restore:
        if (ticks_ == 1) game.key(SDL_SCANCODE_F9);
        else {
            require(game.impacts.empty() && !game.state.damaged && room.bodies.size() == originalBodies_ &&
                    room.collides(wall_) && !lineOfSight(room,view,view.eye,bedroomWall+vec3(.32f,0,0)),
                    "F9 não restaurou a divisória intacta ou deixou colisores dos escombros");
            require(game.loadRevision == revision_+1 && game.inventory_.equipped() == Tool::Shotgun &&
                    game.loaded_ == savedLoaded_ && carrying() && game.electronics_.center(speaker_) == savedAmplifier_ &&
                    player.position == savedPosition_ && squared(view.forward-savedForward_) < 1e-6f,
                    "F9 não restaurou o checkpoint de posição, mira, arma e amplificador");
            next(Return,"11-f9-restaurado");
        }
        break;
    case Return: {
        if (ticks_ == 1) view.flashlight = true;
        const vec2 route[]{upperHall,stairTop,stairBase,{diningAisle.x,stairBase.y},
                           diningAisle,{laundryArch.x,diningAisle.y},laundryArch,soundPositions[0]};
        if (path(route)) {
            require(player.grounded && std::abs(player.floor) < .02f && carrying(),
                    "amplificador não chegou ao piso de Daren");
            next(Place);
        }
        break;
    }
    case Place:
        if (!carrying()) {
            const auto box = game.electronics_.center(speaker_);
            require(game.at(view,box,2.25f),"a caixa apoiada ficou fora de alcance");
            look(view,box);
            next(Sound,"12-amplificador-junto-a-daren");
        } else if (attempts_) {
            require(false,"E não apoiou a caixa no ponto selecionado");
        } else if (go(soundPositions[waypoint_])) {
            if (aimPlacement(game,player,view)) {
                ++attempts_;
                game.key(SDL_SCANCODE_E);
            } else waypoint_ = (waypoint_+1)%std::size(soundPositions);
        }
        break;
    case Sound:
        if (ticks_ == 1) game.key(SDL_SCANCODE_Q);
        else if (game.state.expelled) {
            require(game.electronics_.ampOn(speaker_) && game.state.actors[Parasite].visible && game.vulnerable_ < 0,
                    "a expulsão não iniciou a queda do VIG-001");
            look(view,game.state.actors[Parasite].feet+up*.22f);
            next(Shoot,"14-expulsao");
        } else {
            require(game.electronics_.ampOn(speaker_),"Q não ativou a microfonia");
            resident(Daren);
            if (game.state.feedback > 0 && !attempts_) {
                ++attempts_;
                capture_ = "13-microfonia";
            }
        }
        break;
    case Shoot: {
        const auto& bug = game.state.actors[Parasite];
        if (shotLoaded_ > 0) {
            require(game.loaded_ == shotLoaded_-1,"o disparo não consumiu um cartucho");
            require(game.parasiteHits_ == int(attempts_),"a carga não atingiu o VIG-001");
            for (const auto& trauma : game.trauma_)
                require(trauma.deadline <= 0.f,"um morador foi ferido no disparo");
            require(!game.state.damaged,"o disparo danificou a casa");
            shotLoaded_ = 0;
        }
        if (!bug.alive) {
            require(game.state.rescued && game.outcome_ == Case::Outcome::Success &&
                    game.payout_ == Case::agreedPayment && !game.received_,
                    "o abate não encerrou o contrato com Daren resgatado e pagamento integral pendente");
            look(view,bug.feet+up*.22f);
            if (game.electronics_.ampOn(speaker_) && game.at(view,game.electronics_.center(speaker_),2.25f))
                game.key(SDL_SCANCODE_Q);
            next(Pay,"15-daren-resgatado");
            break;
        }
        require(game.vulnerable_ != 0.f,"a janela passou sem uma linha livre de tiro");
        require(game.loaded_ > 0 && game.inventory_.equipped() == Tool::Shotgun && game.reloading_ <= 0.f,
                "espingarda indisponível na janela de tiro");
        const auto target = game.trapHold_+up*.28f;
        look(view,game.vulnerable_ < 0.f ? bug.feet+up*.22f : target);
        if (!game.braced_) game.key(SDL_SCANCODE_Z);
        const bool clear = clearShot(game,player,view.eye,target);
        if (game.vulnerable_ > 0.f && game.braced_ && clear) {
            shotLoaded_ = game.loaded_;
            ++attempts_;
            game.key(SDL_SCANCODE_RETURN);
        } else if (!clear) {
            // Ajuste curto no piso, sem cruzar a linha ocupada pelo morador.
            for (const auto dir : bearings) {
                const auto step = point(dir,0.f);
                if (game.solidHit(player,view.eye,step,.82f).distance < .82f ||
                    game.solidHit(player,view.eye-up*(player.standing-.20f),step,.82f).distance < .82f ||
                    !clearShot(game,player,view.eye+step*.54f,target)) continue;
                go(player.position+dir*.54f);
                break;
            }
        }
        break;
    }
    case Pay:
        if (attempts_) {
            require(game.received_ == game.payout_ && game.received_ == Case::agreedPayment,
                    "Mara não confirmou o recebimento integral pelo jogo");
            resident(Mara);
            next(Balance,"16-mara-pagou");
        } else if (game.nearbyResident(view,1.8f) == Mara) {
            require(!game.received_,"o valor foi recebido antes da conversa com Mara");
            resident(Mara);
            game.key(SDL_SCANCODE_I);
            ++attempts_;
        } else {
            // A agenda de Mara liga o tanque/mesa da cozinha à entrada; os vãos
            // ficam no mesmo corredor transversal, não através das paredes.
            static constexpr vec2 route[]{laundryArch,{laundryArch.x,diningAisle.y},diningAisle,
                kitchenArch,{.85f,10.25f},kitchenArch,diningAisle,{diningAisle.x,2.04f},{4.1f,1.1f},
                {diningAisle.x,2.04f},diningAisle,{laundryArch.x,diningAisle.y}};
            if (path(route)) waypoint_ = 0;
        }
        break;
    case Balance:
        if (ticks_ == 1) {
            game.key(SDL_SCANCODE_N);
            game.key(SDL_SCANCODE_PAGEUP);
        } else {
            require(game.paused() && game.notebookPage_ == 4,"o caderno não mostrou o balanço final");
            next(Close,"17-balanco");
        }
        break;
    case Close:
        if (ticks_ == 1) game.key(SDL_SCANCODE_N);
        else {
            require(!game.paused() && game.state.rescued && game.received_ == Case::agreedPayment,
                    "o resgate não terminou com o pagamento confirmado");
            next(End);
        }
        break;
    case End:
        break;
    }
    return move;
}
} // namespace venn
