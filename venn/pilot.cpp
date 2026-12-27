#include "pilot.hpp"
#include "case.hpp"
#include "creature.hpp"
#include <SDL3/SDL_keyboard.h>
#include "renderer.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <ranges>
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
// O muro encosta na lateral do passageiro; o canto do capô é o ponto de alcance da porta.
constexpr vec2 truckNose{4.35f, -4.20f}, truckCorner{4.35f, -6.35f};
constexpr vec3 bedroomWall{2.49f,4.62f,10.25f};
constexpr vec2 laundryArch{3.65f, 9.55f};
constexpr vec2 livingDoor{2.49f, 3.25f}, livingSide{4.05f, 3.25f}, livingRoom{1.70f, 3.25f};
constexpr vec2 kitchenArch{.85f, 7.85f};
constexpr vec2 diningAisle{3.52f, 7.85f};
constexpr vec2 liaApproach{.85f, 10.38f};
constexpr vec2 interviewRoute[]{ {3.52f,2.04f}, diningAisle, kitchenArch, {.85f,9.74f},
                                 kitchenArch, diningAisle, {3.52f,2.04f} };
constexpr vec2 soundPositions[]{ {5.06f,9.83f}, {5.05f,10.37f}, {4.72f,9.50f}, {5.42f,9.42f} };
constexpr const char* phases[]{"cabine", "desembarque", "caçamba", "estoque", "acesso frontal",
    "sondagem", "batida", "entrada", "entrevista", "evacuação", "saída de emergência", "escada",
    "amplificador", "F5", "ruptura", "alteração", "F9", "retorno", "posicionamento da caixa",
    "microfonia", "disparo", "pagamento", "relatório", "fechamento", "fim"};
constexpr vec2 bearings[]{ {1,0}, {.7071f,.7071f}, {0,1}, {-.7071f,.7071f},
                            {-1,0}, {-.7071f,-.7071f}, {0,-1}, {.7071f,-.7071f} };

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
const char* Pilot::stage() const { return label_; }
bool Pilot::flashlight() const { return flashlight_; }

void Pilot::next(Stage stage, const char* mark) {
    stage_ = stage;
    ticks_ = waypoint_ = attempts_ = probe_ = 0;
    capture_ = mark;
    if (mark) std::printf("Etapa %s: concluída.\n", mark);
}

[[noreturn]] void Pilot::fail(const char* reason, const Case& game, const Exploration& player,
                              const View& view) const {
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
        label_,frame_,ticks_,waypoint_,reason,view.eye.x,view.eye.y,view.eye.z,
        player.floor,zone ? zone->name : "Exterior",player.target,int(game.visit_),
        host.x,host.y,host.z,mara.x,mara.y,mara.z,bug.x,bug.y,bug.z,
        box.x,box.y,box.z,game.state.feedback,game.vulnerable_,
        game.loaded_,game.reserve_,int(game.outcome()),game.received(),game.feedback_.c_str());
    throw std::runtime_error(message);
}

bool Pilot::clearShot(const Case& game, const Exploration& player, vec3 eye, vec3 target) const {
    const vec3 delta = target-eye;
    const float distance = glm::length(delta);
    if (distance < .25f || distance > 6.f) return false;
    const vec3 dir = delta/distance;
    const float stop = player.sweep(eye,dir,36.f).distance;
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
            const auto hit = player.sweep(view.eye,dir,2.4f);
            if (hit.normal.y < .9f || std::abs(hit.distance-range) > .07f) continue;
            const auto speaker = view.eye+dir*hit.distance+hit.normal*.12f;
            if (room.zone(speaker) != laundry || !game.at(view,speaker,2.20f)) continue;
            const float open = player.sweep(start,landingDir,2.05f).distance;
            if (open < 1.22f) continue;
            const auto lane = start+landingDir*(open-.32f);
            const auto floor = player.sweep(lane,-up,3.f);
            if (std::abs(lane.y-floor.distance-player.floor) > .11f) continue;
            if (!clearShot(game,player,view.eye,lane-up*(floor.distance-.30f))) continue;
            view.forward = dir;
            return true;
        }
    }
    return false;
}

// Procura, numa das oito direções, a parede mais próxima (até 2 m) que não seja a direção `avoid`; aponta a câmera para ela.
bool Pilot::aimWall(const Exploration& player, View& view, vec3 avoid) const {
    for (const auto away : bearings) {
        const vec3 dir = point(away,0.f);
        if (glm::dot(dir,avoid) > .99f) continue;
        const auto hit = player.sweep(view.eye,dir,2.6f);
        if (hit.distance >= 2.f || hit.distance < .15f || std::abs(hit.normal.y) >= .5f) continue;
        view.forward = dir;
        return true;
    }
    return false;
}

// Roteiro das ocorrências sem elenco: registrar os vestígios do manifesto, salvar, receber uma única vez e recarregar.
Movement Pilot::inspect(Case& game, Exploration& player, View& view) {
    const auto require = [&](bool ok, const char* message) { if (!ok) fail(message,game,player,view); };
    const auto& traces = game.spec_.traces;
    constexpr const char* steps[]{"chegada", "vestígios", "F5", "recebimento", "recebimento", "F9", "F9",
        "caderno", "relatório", "relatório", "fechamento"};
    label_ = steps[probe_];
    require(ticks_ <= 1800,"tempo esgotado aguardando a inspeção");
    Movement move{};
    switch (probe_) {
    case 0:
        if (ticks_ == 1) {
            require(!traces.empty() && !game.finished() && !game.tracesCollected() && !game.seated(),
                    "esperava uma ocorrência nova, a pé e com vestígios pendentes");
            view.forward = glm::normalize(vec3(0,1,-1)); // De costas para a casa: nada sob a mira.
            game.key(SDL_SCANCODE_O);
            game.key(SDL_SCANCODE_E);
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
        // As casas do bairro repetem a planta: o desvio da VIG-001 até a porta vale a partir do ponto de chegada.
        if (attempts_ == 0 && detour_ < 2) {
            const vec2 plot = xz(game.spec_.eye-Case::cabStep);
            const vec2 route[]{gardenCorner+plot, {traces.front().position.x,gardenCorner.y+plot.y}};
            if (walk(player.position,route[detour_],view,move)) ++detour_;
            break;
        }
        if (attempts_) {
            require(game.tracesCollected() == waypoint_+1,"O não registrou o vestígio sob a mira");
            std::printf("Vestígio %s: registrado.\n",trace.id.c_str());
            attempts_ = 0;
            if (++waypoint_ == traces.size()) {
                require(game.finished() && game.outcome() == Case::Outcome::Success && !game.received(),
                        "o último vestígio não encerrou o contrato");
                capture_ = "02-vestigios";
                probe_ = 2;
            }
            break;
        }
        if (glm::distance(player.position,xz(trace.position)) > trace.reach*.75f) {
            walk(player.position,xz(trace.position),view,move);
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
        savedPosition_ = player.position;
        press(SDL_SCANCODE_F5);
        // Com a porta na mira o E é dela; o recebimento só vale, e só é anunciado, fora dela.
        require(game.focusedOnHouse(player) && game.prompt_.empty(),"o aviso prometeu o E que é da porta");
        view.forward = glm::normalize(vec3(0,.2f,-1));
        probe_ = 3;
        break;
    case 3:
        require(game.feedback_ == "Sessão salva.","F5 não confirmou o salvamento");
        require(!game.focusedOnHouse(player) && !game.prompt_.empty(),"o recebimento não foi anunciado");
        game.key(SDL_SCANCODE_E);
        probe_ = 4;
        break;
    case 4:
        require(game.received() == game.agreedPayment,"E não registrou a recompensa integral");
        game.key(SDL_SCANCODE_E);
        probe_ = 5;
        break;
    case 5:
        require(game.received() == game.agreedPayment,"o segundo E alterou o recebimento");
        press(SDL_SCANCODE_F9);
        probe_ = 6;
        break;
    case 6:
        // O recibo é gravado no arquivo na hora: recarregar não pode devolver o direito de receber.
        require(game.loadRevision == revision_+1 && game.finished() && player.position == savedPosition_ &&
                game.tracesCollected() == traces.size() && game.received() == game.agreedPayment,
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
        std::printf("Ocorrência encerrada: %zu vestígios, recebido R$ %d.\n",traces.size(),game.received());
        next(Stage::End);
    }
    return move;
}

Movement Pilot::input(Case& game, Exploration& player, const Room& room, View& view) {
    capture_ = nullptr;
    flashlight_ = false;
    if (done()) return {};
    ++frame_;
    ++ticks_;
    if (!game.vennCast()) return inspect(game,player,view);
    label_ = phases[int(stage_)];
    const auto require = [&](bool ok, const char* message) { if (!ok) fail(message,game,player,view); };
    const auto carrying = [&] { return game.electronics_.carried(venn::DeviceKind::Amplifier) == speaker_; };
    require(ticks_ <= (stage_ == Stage::Interview || stage_ == Stage::Evacuate || stage_ == Stage::Climb ? 3200 : 1800) &&
            frame_ <= 12000,"tempo esgotado aguardando a etapa");
    require(game.state.actors[Daren].alive && game.state.actors[Mara].alive,
            "o resgate íntegro ficou impossível");
    require(!game.paused() || stage_ == Stage::Stock ||
            (stage_ == Stage::Interview && probe_ == 4),
            "o painel de inventário interrompeu o roteiro");
    // O caso consome a tecla só no advance seguinte: o Shift fica retido até a ação confirmar.
    const auto shiftKey = [&](SDL_Scancode code) {
        SDL_SetModState(SDL_GetModState() | SDL_KMOD_SHIFT);
        game.key(code);
    };
    const auto shiftClear = [&] { SDL_SetModState(SDL_GetModState() & ~SDL_KMOD_SHIFT); };

    Movement move{};
    const auto go = [&](vec2 target, bool sprint = false) { return walk(player.position,target,view,move,sprint); };
    const auto path = [&](const auto& points, bool sprint = false) {
        if (waypoint_ < std::size(points) && go(points[waypoint_],sprint)) ++waypoint_;
        return waypoint_ == std::size(points);
    };
    const auto resident = [&](Resident id) { look(view,game.state.actors[id].feet+up*1.2f); };
    // Conversa pelo teclado, a partir do alcance de E: a primeira fala corre, a seção seguinte responde e ESC encerra.
    const auto interview = [&](Resident id, const char* mark) {
        resident(id);
        switch (talk_++) {
        case 0:
            require(game.nearbyResident(view,2.25f) == id,"o morador saiu do alcance antes da conversa");
            game.key(SDL_SCANCODE_E);
            game.release(SDL_SCANCODE_E);
            break;
        case 1:
            require(game.interview_ && game.interviewResident_ == id && game.state.speaking == id,
                    "E não abriu a entrevista com a primeira fala");
            break;
        case 45:
            require(game.state.speaking == id,"a fala da entrevista parou antes do fim");
            capture_ = mark;
            std::printf("Etapa %s: concluída.\n",mark);
            break;
        case 90:
            game.key(SDL_SCANCODE_RIGHT);
            game.key(SDL_SCANCODE_RETURN);
            break;
        case 91:
            require(game.interviewSection_ == int(Case::Section::Matters) && game.state.speaking == id,
                    "a segunda seção da entrevista não respondeu");
            break;
        case 150:
            game.key(SDL_SCANCODE_ESCAPE);
            break;
        case 151:
            require(!game.interview_ && game.state.speaking < 0,"ESC não encerrou a entrevista");
            talk_ = 0;
            return true;
        default: break;
        }
        return false;
    };
    // Aproxima-se do morador, que anda pela rotina, e conversa uma única vez.
    const auto meet = [&](Resident id, const char* mark) {
        if (talk_ || game.nearbyResident(view,2.25f) == id) return interview(id,mark);
        go(xz(game.state.actors[id].feet));
        return false;
    };
    require(game.frontDoor_ >= 0 && game.frontDoor_ < room.doors,"porta frontal ausente do pacote");
    const int front = game.frontDoor_;
    // Folha da porta da sala: a mais perto do ponto de porta, sem depender do alvo da mira.
    const int living = *std::ranges::min_element(std::views::iota(0, room.doors), {}, [&](int i) {
        const vec2 gap = room.bodies[i].center - livingDoor;
        return gap.x*gap.x + gap.y*gap.y;
    });
    const auto& leaf = room.bodies[front];
    const vec2 facade = leaf.center;
    const vec2 doorstep = facade-vec2(0,1.20f);
    const vec2 entrance = facade+vec2(0,1.57f);
    const auto& door = player.doors[front];
    const float stairX = (room.stairs.x+room.stairs.y)*.5f;
    const vec2 stairBase{stairX,room.stairs.z-.60f};
    const vec2 stairTop{stairX,room.stairs.w+.38f};
    const vec2 upperHall{liaApproach.x,stairTop.y};
    // Mesma ordem do teclado: o caso recebe a tecla antes de liberar a interação.
    const auto open = [&] {
        if (player.target < 0 || player.target >= room.doors || player.doors[player.target].open) return false;
        require(!player.focused() && player.trigger < 0 && player.evidence < 0,"o alvo de E não é a folha da porta");
        game.key(SDL_SCANCODE_E);
        require(game.allowsInteraction(player),"o caso negou E na porta");
        player.interact();
        game.release(SDL_SCANCODE_E);
        return true;
    };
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
                require(aimWall(player,view,{0,0,0}),"sem parede válida diante da rota");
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
                    const auto hit = player.sweep(view.eye,dir,2.6f);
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
                require(player.locked(front) && !door.open && door.angle < .03f,"a porta da frente não estava trancada e fechada");
                game.key(SDL_SCANCODE_L);
                attempts_ = 1;
            } else if (attempts_ == 1) {
                require(!player.locked(front) && game.feedback_ == "Trinco liberado.","L não destrancou a porta mirada");
                game.key(SDL_SCANCODE_L);
                attempts_ = 2;
            } else if (attempts_ == 2) {
                require(player.locked(front) && game.feedback_ == "Trinco fechado.","L não trancou a porta mirada");
                game.key(SDL_SCANCODE_L);
                attempts_ = 3;
            } else {
                require(!player.locked(front) && game.feedback_ == "Trinco liberado.","L não voltou a destrancar a porta mirada");
                std::printf("Prova L tranca e destranca a porta mirada: concluída.\n");
                probe_ = 2;
                attempts_ = 0;
            }
        } else if (game.visit_ == Case::DoorVisit::Open) {
            require(!player.locked(front) && door.open,"a recepção não liberou a porta");
            if (door.angle >= 1.53f) next(Enter,"04-porta-aberta");
        } else if (game.visit_ == Case::DoorVisit::Waiting && player.target == front) {
            require(attempts_++ == 0,"E não registrou a batida na porta");
            game.key(SDL_SCANCODE_E);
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
        const auto& care = game.consequences_.resident(Mara);
        if (probe_ == 0) {
            if (ticks_ == 1) {
                // Prova do socorro com a API pública: o colapso sota Mara e a deixa crítica.
                require(care.physical == Physical::Healthy && !care.buried,
                        "Mara não começou íntegra para a prova de socorro");
                game.consequences_.collapseArea({}, {Mara}, Cause::PlayerCollapse);
                capture_ = "06a-mara-soterrada";
            }
            require(care.buried && care.physical == Physical::Critical,
                    "o colapso não deixou Mara soterrada e crítica");
            aimMara();
            if (game.casualtyAimed(view) == Mara) {
                game.key(SDL_SCANCODE_E);
                probe_ = 1;
            } else if (game.nearbyResident(view,2.25f) == Mara) {
                go(xz(mara.feet),false);
            } else if (path(interviewRoute)) {
                waypoint_ = 0;
            }
            break;
        }
        if (probe_ == 1) {
            aimMara();
            require(game.consequences_.fieldVictim() == Mara &&
                    game.consequences_.fieldAction() == P06FieldAction::Rescue,
                    "segurar E não iniciou o resgate da moradora soterrada");
            if (game.consequences_.fieldProgress() >= .5f) {
                game.release(SDL_SCANCODE_E);
                frozen_ = game.consequences_.fieldProgress();
                probe_ = 2;
                attempts_ = 0;
            }
            break;
        }
        if (probe_ == 2) {
            aimMara();
            require(game.consequences_.fieldProgress() == frozen_ && game.consequences_.caseBusy(),
                    "soltar E não suspendeu o socorro no mesmo ponto");
            if (++attempts_ >= 12) {
                std::printf("Prova socorro suspenso ao soltar E: concluída.\n");
                game.key(SDL_SCANCODE_E);
                probe_ = 3;
            }
            break;
        }
        if (probe_ == 3) {
            aimMara();
            require(game.consequences_.fieldProgress() >= frozen_,
                    "o socorro não retomou do mesmo ponto após soltar E");
            if (game.consequences_.fieldProgress() >= frozen_+.5f) {
                frozen_ = game.consequences_.fieldProgress();
                game.key(SDL_SCANCODE_TAB);
                probe_ = 4;
                attempts_ = 0;
            }
            break;
        }
        if (probe_ == 4) {
            require(game.paused() && game.inventoryOpen_ && game.consequences_.fieldProgress() == frozen_,
                    "abrir o painel com Tab não suspendeu o socorro no mesmo ponto");
            if (++attempts_ >= 12) {
                std::printf("Prova socorro suspenso pelo painel de inventário: concluída.\n");
                game.key(SDL_SCANCODE_TAB);
                probe_ = 5;
            }
            break;
        }
        if (probe_ == 5) {
            require(!game.paused() && game.holdingE_ && game.consequences_.fieldProgress() > frozen_,
                    "fechar o painel não retomou o socorro do mesmo ponto");
            probe_ = 6;
            break;
        }
        if (probe_ == 6) {
            aimMara();
            if (!care.buried) {
                require(care.physical == Physical::Critical,
                        "o resgate não deixou a moradora crítica para o tratamento");
                std::printf("Prova resgate de soterrado segurando E: concluída.\n");
                supply_ = game.clinic_.bandages();
                probe_ = 7;
            }
            break;
        }
        if (probe_ == 7) {
            aimMara();
            require(game.consequences_.fieldAction() == P06FieldAction::Treat,
                    "o tratamento em campo não começou após o resgate");
            if (care.treatmentStage == 1) {
                require(care.physical == Physical::Critical && game.clinic_.bandages() == supply_-1,
                        "a compressão não consumiu uma bandagem do estoque");
                supply_ = game.clinic_.antiseptic();
                probe_ = 8;
            }
            break;
        }
        if (probe_ == 8) {
            aimMara();
            if (care.physical == Physical::Stabilized) {
                require(care.treatmentStage == 2 && game.clinic_.antiseptic() == supply_-1 &&
                        game.consequences_.fieldAction() == P06FieldAction::None,
                        "a limpeza não estabilizou a moradora nem devolveu o comando de E");
                std::printf("Prova socorro em duas etapas (bandagem e antisséptico): concluída.\n");
                game.release(SDL_SCANCODE_E);
                probe_ = 9;
                attempts_ = 0;
            }
            break;
        }
        resident(Mara);
        if (talk_ || game.nearbyResident(view,2.25f) == Mara) {
            if (!interview(Mara,"06-conversa-mara")) break;
            require(game.evidence_ & (1u << int(Case::Evidence::Denial)),
                    "a primeira conversa não registrou a denúncia de Mara");
            const unsigned visited = waypoint_;
            next(Evacuate);
            waypoint_ = visited;
        } else if (path(interviewRoute)) {
            waypoint_ = 0;
        }
        break;
    }
    case Evacuate: {
        const auto& mara = game.state.actors[Mara];
        if (probe_ == 0) {
            require(game.consequences_.physical(Mara) == Physical::Stabilized &&
                    !game.consequences_.residentSheltered(Mara),
                    "Mara não estava estabilizada e solta para o transporte");
            look(view,mara.feet+up*.9f);
            if (attempts_ == 0) {
                if (game.nearbyResident(view,2.25f,false) != Mara) {
                    go(xz(mara.feet),false);
                    break;
                }
                shiftKey(SDL_SCANCODE_E);
                attempts_ = 1;
            } else {
                require(game.consequences_.carried() == Mara && game.state.carried == Mara,
                        "Shift+E não ergueu a moradora estabilizada");
                shiftClear();
                std::printf("Prova carga com Shift+E: concluída.\n");
                probe_ = 1;
                attempts_ = 0;
                waypoint_ = unsigned(std::size(interviewRoute));
            }
            break;
        }
        if (probe_ == 1) {
            // Volta ao vestíbulo e sai pela porta da frente com a moradora nos braços.
            // A rota termina no limiar; mirar o entrance de novo criaria um
            // vai-e-vem com o raio de chegada do walk, então siga direto ao umbral.
            if (waypoint_) {
                if (go(interviewRoute[waypoint_-1])) --waypoint_;
                break;
            }
            look(view,midpoint(leaf));
            if (door.angle < .03f && player.target == front && !attempts_) {
                game.key(SDL_SCANCODE_E);
                require(game.allowsInteraction(player),"o caso negou E na porta da frente");
                ++attempts_;
                player.interact();
                game.release(SDL_SCANCODE_E);
                break;
            }
            // Aproximação até a porta; attempts_ é o latch: depois do E que abre
            // a folha, esta perna nunca mais disputa o quadro com o umbral.
            if (!attempts_ && !go(entrance)) break;
            // A folha abre girando; atravessar o vão em meia abertura deixa o
            // jogador escorregar para o bolso oeste do umbral. Espera o giro completo.
            if (door.angle < 1.53f) break;
            if ((door.open || attempts_) && go(doorstep)) {
                probe_ = 2;
                attempts_ = 0;
            }
            break;
        }
        if (probe_ == 2) {
            // Contorna o capô até alcançar a porta do passageiro e acomoda a moradora no banco.
            const vec2 route[]{gardenCorner,truckNose,truckCorner};
            if (attempts_ == 0) {
                if (!path(route,true)) break;
                look(view,Case::passengerWindow);
                attempts_ = 1;
            } else if (attempts_ == 1) {
                look(view,Case::passengerWindow);
                shiftKey(SDL_SCANCODE_G);
                attempts_ = 2;
            } else {
                shiftClear();
                require(game.consequences_.carried() < 0 && game.consequences_.residentSheltered(Mara) &&
                        game.consequences_.physical(Mara) == Physical::Stabilized,
                        "Shift+G não acomodou a moradora no banco da F-1000");
                std::printf("Prova acomodar com Shift+G na F-1000: concluída.\n");
                capture_ = "07a-mara-na-f1000";
                probe_ = 3;
                attempts_ = 0;
            }
            break;
        }
        // A porta segue aberta desde a evacuação; volta ao vestíbulo pela faixa da
        // fachada, uma perna por quadro — dois alvos opostos no mesmo quadro travam o passo.
        if (!attempts_) { waypoint_ = 0; attempts_ = 1; }
        const vec2 route[]{truckCorner,truckNose,gardenCorner,vec2{facade.x,gardenCorner.y},doorstep,entrance};
        if (path(route,true)) {
            probe_ = 0;
            attempts_ = 0;
            waypoint_ = 0;
            next(Reopen,"07-mara-acomodada");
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
        } else if (door.open && door.angle >= 1.53f) {
            // A evacuação já deixou a porta aberta; nada a reabrir.
            game.key(SDL_SCANCODE_0);
            game.key(SDL_SCANCODE_R);
            next(Climb);
        } else if (door.angle < .03f && player.target == front) {
            attempts_ += open();
        }
        break;
    case Climb: {
        const vec2 route[]{stairBase,stairTop};
        if (probe_ == 0) {
            // Antes de subir, a vasilha na bancada da cozinha libera a conversa sobre a janta.
            // No caminho, entrevista Nilo na sala e Daren na lavanderia.
            const vec2 workshop[]{livingRoom,livingSide,diningAisle,laundryArch};
            if (!game.interviews_[Daren] && (talk_ || !game.interviews_[Nilo])) {
                if (!waypoint_) {
                    if (!go(livingSide)) break;
                    look(view,point(livingDoor,1.f));
                    if (player.doors[living].angle >= 1.53f) waypoint_ = 1;
                    else if (player.target == living) open();
                    break;
                }
                attempts_ = 0;
                if ((talk_ || go(livingRoom)) && meet(Nilo,"06d-conversa-nilo")) waypoint_ = 0;
                break;
            }
            if (talk_ || !game.interviews_[Daren]) {
                // A lavanderia está às escuras: F acende na chegada e apaga na saída.
                if (!path(workshop)) break;
                flashlight_ = !view.flashlight;
                if (meet(Daren,"06e-conversa-daren")) {
                    waypoint_ = 0;
                    flashlight_ = true;
                }
                break;
            }
            const vec2 kitchen[]{laundryArch,diningAisle,interviewRoute[2],{-.60f,10.60f}};
            if (!path(kitchen)) break;
            look(view,{-2.f,.97f,11.40f});
            if (!attempts_++) {
                require(!game.interviewTermsMatch("janta"),"a conversa sobre a janta abriu antes da prova");
                game.key(SDL_SCANCODE_O);
                break;
            }
            require((game.evidence_ & (1u << int(Case::Evidence::Meal))) && game.interviewTermsMatch("janta"),
                    "a vasilha não virou prova nem liberou a conversa sobre a janta");
            capture_ = "06c-vasilha";
            std::printf("Prova da vasilha e assunto da janta: concluída.\n");
            attempts_ = 0;
            waypoint_ = 3;
            probe_ = 1;
            break;
        }
        if (probe_ == 1) {
            if (go(interviewRoute[waypoint_-1])) --waypoint_;
            if (!waypoint_) probe_ = 2;
            break;
        }
        if (path(route)) {
            require(player.grounded && player.floor >= 2.99f,"não alcançou o patamar sobre a escada");
            look(view,point(upperHall,view.eye.y));
            next(Collect,"07-patamar");
        }
        break;
    }
    case Collect: {
        const vec2 route[]{upperHall,liaApproach};
        if (!game.interviews_[Lia] || talk_) {
            if (waypoint_ || go(upperHall)) {
                waypoint_ = 1;
                meet(Lia,"07b-conversa-lia");
            }
            break;
        }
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
            press(SDL_SCANCODE_F5);
        } else {
            require(game.feedback_ == "Sessão salva.","F5 não confirmou o salvamento");
            next(Breach,"09-f5-salvo");
        }
        break;
    case Breach: {
        look(view,bedroomWall);
        const auto behind = bedroomWall+vec3(.32f,0,0);
        if (ticks_ == 1) {
            const auto hit = player.sweep(view.eye,view.forward,3.f);
            require(hit.body >= 0 && squared(view.eye+view.forward*hit.distance-bedroomWall) < .01f &&
                    !visible(room,view,view.eye,behind),"a divisória de Lia já estava aberta ou inacessível");
            flashlight_ = !view.flashlight;
            wall_ = hit.body;
            originalBodies_ = room.bodies.size();
            capture_ = "09a-divisoria";
        } else if (ticks_ == 2) {
            require(view.flashlight,"F não acendeu a lanterna");
            game.key(SDL_SCANCODE_Z);
            game.key(SDL_SCANCODE_RETURN);
        } else if (ticks_ == 3) {
            require(game.loaded_ == savedLoaded_-1 && game.impacts.size() == 1 && game.state.damaged &&
                    !room.collides(wall_), "a carga não removeu a parede original");
            brokenBodies_ = room.bodies.size();
        } else if (ticks_ == 16) {
            capture_ = "09b-queda";
        } else if (ticks_ > 60 && room.bodies.size() > brokenBodies_) {
            require(visible(room,view,view.eye,behind) &&
                    player.sweep(view.eye,view.forward,3.f).distance > glm::length(behind-view.eye),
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
        if (ticks_ == 1) press(SDL_SCANCODE_F9);
        else {
            require(game.impacts.empty() && !game.state.damaged && room.bodies.size() == originalBodies_ &&
                    room.collides(wall_) && !visible(room,view,view.eye,bedroomWall+vec3(.32f,0,0)),
                    "F9 não restaurou a divisória intacta ou deixou colisores dos escombros");
            require(game.loadRevision == revision_+1 && game.inventory_.equipped() == Tool::Shotgun &&
                    game.loaded_ == savedLoaded_ && carrying() && game.electronics_.center(speaker_) == savedAmplifier_ &&
                    player.position == savedPosition_ && squared(view.forward-savedForward_) < 1e-6f,
                    "F9 não restaurou o checkpoint de posição, mira, arma e amplificador");
            require(game.consequences_.residentSheltered(Mara) &&
                    game.consequences_.physical(Mara) == Physical::Stabilized &&
                    game.clinic_.bandages() == 5 && game.clinic_.antiseptic() == 3,
                    "F9 não restaurou o socorro e o abrigo da moradora");
            next(Return,"11-f9-restaurado");
        }
        break;
    case Return: {
        if (ticks_ == 1) {
            require(!view.flashlight,"F9 não restaurou a lanterna apagada do F5");
            flashlight_ = true;
        } else if (ticks_ == 2) require(view.flashlight,"F não acendeu a lanterna depois do F9");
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
            for (int i = Mara; i < Parasite; ++i)
                require(game.consequences_.physical(i) != Physical::Critical &&
                        game.consequences_.physical(i) != Physical::Dead,
                        "um morador ficou ferido no disparo");
            require(!game.state.damaged,"o disparo danificou a casa");
            shotLoaded_ = 0;
        }
        if (!bug.alive) {
            require(game.consequences_.link() == P06Link::Recovering && game.outcome() == Case::Outcome::Success &&
                    game.consequences_.result() == P06Result::Success &&
                    game.consequences_.paidPercent() == 0 && !game.received() &&
                    game.consequences_.paymentRoute() == P06PaymentRoute::Mara,
                    "o abate não encerrou o contrato com Daren a salvo e pagamento pendente com Mara");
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
                if (player.sweep(view.eye,step,.82f).distance < .82f ||
                    player.sweep(view.eye-up*(Exploration::standing-.20f),step,.82f).distance < .82f ||
                    !clearShot(game,player,view.eye+step*.54f,target)) continue;
                go(player.position+dir*.54f);
                break;
            }
        }
        break;
    }
    case Pay:
        if (attempts_ == 0) {
            // Caminho até a moradora abrigada no banco da F-1000.
            const vec2 route[]{laundryArch, vec2{laundryArch.x,diningAisle.y}, diningAisle,
                vec2{diningAisle.x,2.04f}, entrance, doorstep, vec2{facade.x,gardenCorner.y},
                gardenCorner, truckNose, truckCorner};
            if (path(route)) {
                require(game.consequences_.residentSheltered(Mara) && !game.received(),
                        "a moradora não estava abrigada para o pagamento");
                look(view,Case::passengerWindow);
                game.key(SDL_SCANCODE_E);
                game.release(SDL_SCANCODE_E);
                ++attempts_;
            }
        } else if (attempts_ == 1) {
            // E retira a moradora da F-1000; G a põe no chão, no primeiro lado livre.
            require(game.consequences_.carried() == Mara && !game.consequences_.residentSheltered(Mara),
                    "E não retirou a moradora da F-1000");
            game.key(SDL_SCANCODE_G);
            ++attempts_;
        } else if (attempts_ == 2) {
            require(game.consequences_.carried() < 0 && !game.consequences_.residentSheltered(Mara) &&
                    game.consequences_.physical(Mara) == Physical::Stabilized &&
                    std::abs(game.state.actors[Mara].feet.y) < .1f &&
                    glm::length(xz(game.state.actors[Mara].feet)-player.position) > .6f,
                    "G não apoiou a moradora estabilizada no chão, ao alcance e fora do jogador");
            resident(Mara);
            game.key(SDL_SCANCODE_E);
            game.release(SDL_SCANCODE_E);
            ++attempts_;
        } else if (attempts_ == 3) {
            require(game.interview_ && game.interviews_[Mara] > 1 &&
                    game.consequences_.paidPercent() == 100 &&
                    game.received() == game.consequences_.paidAmount() && game.received() == game.agreedPayment,
                    "a conversa não registrou o pagamento integral com a casa intacta");
            std::printf("Prova pagamento com Mara (R$ %d): concluída.\n",game.received());
            game.key(SDL_SCANCODE_ESCAPE);
            ++attempts_;
        } else if (attempts_ == 4) {
            // Uma segunda conversa não pode duplicar o recebimento.
            require(!game.interview_,"Esc não fechou a entrevista do pagamento");
            resident(Mara);
            game.key(SDL_SCANCODE_E);
            game.release(SDL_SCANCODE_E);
            ++attempts_;
        } else if (attempts_ == 5) {
            require(game.interview_ && game.consequences_.paidPercent() == 100 &&
                    game.received() == game.consequences_.paidAmount() && game.received() == game.agreedPayment,
                    "a segunda conversa duplicou ou alterou o pagamento");
            std::printf("Prova pagamento sem duplicação na segunda conversa: concluída.\n");
            game.key(SDL_SCANCODE_ESCAPE);
            look(view,game.state.actors[Mara].feet);
            next(Balance,"16-mara-pagou");
        }
        break;
    case Balance:
        if (ticks_ == 1) press(SDL_SCANCODE_F6);
        else if (ticks_ == 2) {
            require(game.page() == "relatorio" && !game.consequences_.reportStatus().empty() &&
                    !game.consequences_.uninhabitable(),
                    "F6 não abriu o relatório final com a casa habitável");
            capture_ = "17-relatorio";
        } else {
            press(SDL_SCANCODE_F6);
            next(Close);
        }
        break;
    case Close:
        require(game.page().empty() && game.consequences_.link() == P06Link::Recovering && game.received() == game.agreedPayment &&
                game.outcome() == Case::Outcome::Success,
                "o resgate não terminou com o pagamento confirmado");
        std::printf("Ocorrência encerrada: desfecho %d, recebido R$ %d.\n",int(game.outcome()),game.received());
        next(End);
        break;
    case End:
        break;
    }
    return move;
}
} // namespace venn
