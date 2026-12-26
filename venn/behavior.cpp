#include "behavior.hpp"
#include "acoustics.hpp"
#include "creature.hpp"
#include "exploration.hpp"
#include "occurrence.hpp"
#include "renderer.hpp"
#include "trace.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <optional>
#include <stdexcept>
#include <utility>

namespace venn {
namespace {
using glm::vec2;
using glm::vec3;
constexpr float pi = std::numbers::pi_v<float>;
constexpr float startMinute = 20.5f*60, clockRate = 12.f;
// OccurrenceThreatAuthoring.cs: jejum ao deitar e entre saídas; limite de 04h30.
constexpr float nightLimit = 4.5f*60, mealDelay = 2.5f*3600/clockRate;
constexpr vec3 sofa{.65f,0,.89f};
// O cano do caso sobe em XZ (5.31, 11.32), sob a cama. A curva leva até o piso
// livre ao lado dela; só a criatura percorre o interior oculto.
constexpr vec3 pipeLowerBend{5.31f,2.76f,11.32f}, pipeBottom{5.31f,0,11.32f};
constexpr float pipeBendDistance = .84481f, pipeLength = pipeBendDistance+pipeLowerBend.y;
constexpr vec3 laundry{5.36f,0,11.61f}, shelter{4.30f,0,12.71f};
constexpr std::array<vec3,4> evacuation{{{3.38f,0,-3.1f},{4.24f,0,-3.4f},{5.12f,0,-3.f},{3.72f,0,-2.45f}}};
constexpr Terrain lot{{-7,-7},{12,20}};
constexpr float tread = .026f;  // Nesta casa, até o rodapé segura o pé.
constexpr float blow = .29f;    // Dano de um golpe no corpo ou numa membrana.
constexpr float dread = 8;      // Segundos sem atacar depois de um susto.
constexpr float earshot = 10;   // Até onde os moradores ouvem.
constexpr float hurtShow = .25f; // Por quanto tempo a criatura mostra a última ferida.
struct Profile { Traveler body; float speed, hearing = 0, memory = 0; };
constexpr std::array<Profile,4> family{{
    {{.19f,1.61f,0,false,tread},1.03f,.25f,4.6f}, {{.21f,1.75f,0,false,tread},.88f,.39f,2.8f},
    {{.17f,1.52f,0,false,tread},1.13f,.18f,6.5f}, {{.14f,1.17f,0,false,tread},1.05f,.13f,8.f}
}};
struct Agenda {
    vec3 home, activity, rest;
    int bedtime, wakes;
    float homeYaw, activityYaw, pauseHome, pauseActivity;
};
// Horários dos moradores em venn_resident.gd; esta planta usa os pontos junto
// ao tanque, à bancada, à escrivaninha e ao rádio no sistema XYZ da engine.
constexpr std::array<Agenda,4> agendas{{
    {{4.12f,0,1.07f},{.64f,0,10.6f},{4.04f,3,11.96f},22*60+15,5*60+45,pi,0,14,8},
    {{6.21f,0,9.84f},{4.88f,0,10.55f},{5.22f,3,10.73f},21*60+50,5*60+10,pi,.3f,18,9},
    {{1.00f,3,11.54f},{.36f,3,5.48f},{-.94f,3,11.85f},23*60+35,7*60+10,pi,0,16,6},
    {{.37f,0,4.87f},{.06f,3,1.65f},{.03f,3,.27f},21*60+25,6*60+40,pi,-pi*.5f,12,7}
}};

void turn(Actor& actor, float yaw, float dt) { venn::turn(actor.yaw,yaw,dt); }
void face(Actor& actor, vec3 target, float dt) { venn::face(actor.feet,actor.yaw,target,dt); }
bool asleepAt(const Agenda& a, float minute) { return minute >= a.bedtime || minute < a.wakes; }
vec3 pipePosition(float progress) {
    if (progress <= pipeBendDistance) return pipeTop+(pipeLowerBend-pipeTop)*(progress/pipeBendDistance);
    return {pipeBottom.x,pipeLength-progress,pipeBottom.z};
}
float pipeCoordinate(vec3 position) {
    const vec3 bend = pipeLowerBend-pipeTop;
    const float diagonal = std::clamp(glm::dot(position-pipeTop,bend)/norm2(bend),0.f,1.f)*pipeBendDistance;
    const float vertical = std::clamp(pipeLength-position.y,pipeBendDistance,pipeLength);
    return norm2(position-pipePosition(diagonal)) < norm2(position-pipePosition(vertical)) ? diagonal : vertical;
}
bool atSofa(vec3 feet) {
    const auto horizontal = xz(feet-sofa);
    return feet.y >= -.05f && feet.y < .62f && glm::dot(horizontal,horizontal) < .40f*.40f;
}
int part(const Species& species, const char* id) {
    const auto found = std::ranges::find(species.parts,id,&Species::Part::id);
    if (found == species.parts.end())
        throw std::runtime_error("espécie \""+species.id+"\": esta ocorrência precisa da parte \""+id+"\"");
    return int(found-species.parts.begin());
}
std::array<Profile,ActorCount> profilesWith(const Species& species) {
    using Gait = Species::Gait;
    const auto& floor = species.speeds[size_t(Gait::Floor)];
    if (!floor) throw std::runtime_error("espécie \""+species.id+"\": esta ocorrência precisa do deslocamento no chão");
    std::array<Profile,ActorCount> all;
    std::ranges::copy(family,all.begin());
    for (int id = Mara; id < Parasite; ++id) all[id].body.opens = true; // Moradores abrem as portas; a criatura não.
    const bool gap = species.speeds[size_t(Gait::Gap)].has_value();
    all[Parasite] = {{species.model.radius,species.model.height,gap ? species.clearance : 0.f,gap,tread},*floor};
    return all;
}
std::optional<float> paceOf(const Species& species, Species::Conduct conduct) {
    const auto found = std::ranges::find(species.behaviours,conduct,&Species::Behaviour::conduct);
    if (found == species.behaviours.end()) return std::nullopt;
    return found->pace;
}
} // namespace

struct Behavior::State {
    struct Memory {
        vec3 cue{}, hide{};
        float heard{}, startled{}, wait{};
        bool nextTask{}, resting{}, sofa{};
        float falling{};
        // VennFamilyReactions.cs: alerta/urgência e luto/choque por morador.
        float alert{}, urgency{}, shock{}, treatTimer{}, grief{}, distrust{};
        vec3 protectionGoal{};
        int protectionLevel{};
        std::array<bool,4> knownDead{};
        bool emptyGoal{};
    };
    enum class Phase { Host, Leaving, ToPipe, DownPipe, Forage, Retreat, UpPipe, Returning, Free, Hidden, Gone };
    // Um ruído se espalha uma vez e serve a todos os ouvidos.
    struct Heard {
        Acoustics::Field field;
        vec3 origin{};
        float strength{};
        bool due{}, fresh{};
    };
    State(const Species& sheet, const Acoustics& paths)
        : species(sheet), profiles(profilesWith(sheet)), mantle(part(sheet,"manto")),
          leftWing(part(sheet,"membrana-esquerda")), rightWing(part(sheet,"membrana-direita")),
          nodule(part(sheet,"nodulo")), curiosity(paceOf(sheet,Species::Conduct::InvestigateSound)),
          escape(paceOf(sheet,Species::Conduct::FleeWound).value_or(1.f)), acoustics(paths), wounds(sheet) {
        const auto organ = std::ranges::find(sheet.senses,Sense::Hearing,&Species::Organ::sense);
        if (organ != sheet.senses.end()) hearing = &*organ;
        reach = std::max(earshot,hearing ? hearing->range : 0.f);
    }
    const Species& species;
    const std::array<Profile,ActorCount> profiles;
    const int mantle, leftWing, rightWing, nodule;
    const Species::Organ* hearing{};
    const std::optional<float> curiosity;
    const float escape;
    const Acoustics& acoustics;
    float reach{};
    Ear ear;
    Heard noise, squeal;
    const Room* room{};
    std::array<Route,ActorCount> routes;
    std::array<Footing,ActorCount> footings;
    float wetness{};
    std::array<Memory,4> memory{};
    Navigator navigator{lot,{-7.04f,-7.04f},{12.16f,20.16f}};
    float elapsed{}, observed{}, huntAfter{}, phaseTime{}, alarm{}, pipeProgress{};
    float creatureMemory{}, creatureHurt{}, creatureFall{};
    float hurtAge = std::numeric_limits<float>::infinity(); // Segundos desde a última ferida; transitório.
    vec3 creatureCue{}, refuge{};
    bool restArmed{}, mealCompleted{}, noiseHigh{}, feedbackHigh{}, fleeing{}, externalClock{};
    Phase phase = Phase::Host;
    // VennHunt.cs / VennP03Combat.cs (P03Damage, Threat/Lunge/Recoil, Escape).
    using Phases = Strike::Phase;
    bool alerted{}, grave{}, shotNotified{}, fleeThroughPipe{}, expelled{};
    float panic{}, counter{}, fleeRetry{};
    float nodeLastY{}; int nodeStill{}; bool nodeAirborne{};
    int attackTarget = -1, limp{};
    vec3 attackOrigin{}, attackEnd{}, danger{};
    // O tempo do preparo conta para trás; o do bote e o do recuo são a fração já percorrida.
    Strike strike;
    const Species::Skill* attack{};
    Wounds wounds;

    // O ruído chega no quadro seguinte ao que o causou, já com os caminhos que ele abriu.
    void spread(Heard& heard) const {
        if (!heard.due) return;
        acoustics.start(heard.field,heard.origin,reach);
        acoustics.expand(heard.field,std::numeric_limits<int>::max());
        heard.due = false;
        heard.fresh = true;
    }
    void emit(Heard& heard, vec3 origin, float strength) const {
        heard.origin = origin;
        heard.strength = strength;
        heard.due = true;
    }
    float audible(Heard& heard, vec3 ears) const {
        const float distance = glm::length(ears-heard.field.origin);
        if (!heard.fresh || distance >= earshot) return 0;
        return heard.strength*acoustics.hear(heard.field,heard.field.origin,ears).gain/(1.f+.19f*distance);
    }
    bool noticed(Heard& heard, const View& view, const Actor& bug, vec3 ears) {
        if (!hearing || !heard.fresh || glm::length(ears-heard.field.origin) >= hearing->range) return false;
        const float gain = acoustics.hear(heard.field,heard.field.origin,ears).gain;
        return sensed(*room,view,nullptr,ear,*hearing,ears,bug.yaw,heard.field.origin,heard.strength*gain) > 0;
    }
    void rebuild(const Room& geometry) {
        Span span(Slice::Navigation);
        room = &geometry;
        navigator.rebuild(geometry);
        reroute();
    }
    // Quem estava a caminho refaz a rota nos quadros seguintes, um por vez.
    void reroute() {
        float wait = .03f;
        for (auto& route : routes) {
            route.points.reserve(navigator.nodeCount()*2+1);
            route.points.clear();
            route.next = 0;
            route.retry = wait;
            wait += .02f;
        }
    }

    void updateGeometry(const View& view) { if (navigator.updateGeometry(view)) reroute(); }

    void plan(Route& route, vec3 from, vec3 goal, int actor) {
        Span span(Slice::Navigation);
        navigator.plan(route,from,goal,profiles[actor].body);
    }

    bool move(Actor& actor, int id, vec3 goal, float dt, float pace = 1) {
        const auto& profile = profiles[id];
        const float asked = profile.speed*pace/(1.f+std::max(0.f,actor.hurt)*.75f);
        const auto& route = routes[id];
        const float speed = route.next < route.points.size()
            ? footings[id].along(*room,wetness,actor.feet,route.points[route.next].p,asked,profile.speed,actor.speed,
                                 profile.body.radius,dt)
            : asked;
        const auto progress = navigator.follow(routes[id],actor.feet,actor.yaw,goal,dt,speed,profile.body,
                                               id == Parasite ? .05f : .26f);
        actor.speed = progress.traveled/dt;
        actor.door = progress.door;
        return progress.arrived;
    }

    // O morador não divide o espaço com quem joga: para, encara e recua se ficar perto demais.
    bool giveWay(Actor& actor, int id, const View& view, float dt) {
        constexpr float personal = 1.10f, crowded = .90f;
        const float height = view.eye.y-actor.feet.y;
        const vec2 apart = xz(actor.feet-view.eye);
        const float distance = glm::length(apart);
        if (height < .3f || height > 2.f || distance >= personal) return false;
        actor.speed = 0;
        routes[id].clear();
        if (distance < crowded) {
            const auto& profile = profiles[id];
            const vec2 away = distance > .01f ? apart/distance : vec2(-std::sin(actor.yaw),-std::cos(actor.yaw));
            const float amount = std::min(profile.speed*dt,crowded-distance);
            // Encurralado, sai de lado.
            for (const vec2 way : {away,across(away),-across(away)}) {
                const vec3 p = actor.feet+vec3(way.x,0,way.y)*amount;
                if (!navigator.walk(actor.feet,p,profile.body)) continue;
                actor.feet = p;
                actor.speed = amount/dt;
                break;
            }
        }
        face(actor,view.eye,dt);
        return true;
    }

    bool mouthOpen(vec3 mouth) const { return navigator.walk(mouth,mouth,profiles[Parasite].body); }

    bool enterPipe(Actor& bug, bool down) {
        const vec3 mouth = down ? pipeTop : pipeBottom;
        if (norm2(bug.feet-mouth) > 1e-6f || !mouthOpen(mouth)) return false;
        pipeProgress = down ? 0.f : pipeLength;
        bug.visible = false;
        transition(down ? Phase::DownPipe : Phase::UpPipe);
        return true;
    }

    void traversePipe(Actor& bug, bool down, float dt) {
        // Enquanto oculto, uma alteração externa de pose/visibilidade prevalece.
        if (bug.visible || norm2(bug.feet-pipePosition(pipeProgress)) > 1e-5f) {
            fleeThroughPipe = false;
            transition(bug.visible ? Phase::Returning : Phase::Hidden);
            return;
        }
        const float next = std::clamp(pipeProgress+(down ? 1.f : -1.f)*profiles[Parasite].speed*dt,0.f,pipeLength);
        const bool exit = down ? next == pipeLength : next == 0.f;
        if (exit && !mouthOpen(down ? pipeBottom : pipeTop)) {
            if (mouthOpen(down ? pipeTop : pipeBottom)) transition(down ? Phase::UpPipe : Phase::DownPipe);
            return;
        }
        const vec3 destination = pipePosition(next);
        face(bug,destination,dt);
        bug.feet = destination;
        bug.speed = std::abs(next-pipeProgress)/dt;
        pipeProgress = next;
        if (exit) {
            if (std::exchange(fleeThroughPipe,false) && !down) {
                bug.visible = false;
                bug.speed = 0;
                transition(Phase::Gone);
            } else {
                bug.visible = true;
                transition(down ? Phase::Forage : Phase::Returning);
            }
        }
    }

    bool fall(Actor& actor, int id, float& velocity, float dt) {
        const float floor = support(*room,xz(actor.feet),actor.feet.y+.025f,lot);
        if (floor >= actor.feet.y-.045f || !std::isfinite(floor)) { velocity = 0; return false; }
        const vec3 p{actor.feet.x,std::max(floor,actor.feet.y-(velocity+4.9f*dt)*dt),actor.feet.z};
        velocity += 9.8f*dt;
        if (navigator.clear(actor.feet,p,profiles[id].body)) actor.feet = p;
        else velocity = 0;
        routes[id].clear();
        return true;
    }

    void reset(GameState& game) {
        memory = {};
        for (auto& route : routes) route.clear();
        footings = {};
        elapsed = observed = game.elapsed;
        huntAfter = phaseTime = alarm = creatureMemory = creatureFall = 0;
        restArmed = game.elapsed >= (24.f*60-startMinute)*60/clockRate;
        mealCompleted = noiseHigh = feedbackHigh = fleeing = externalClock = false;
        alerted = grave = shotNotified = fleeThroughPipe = false;
        panic = counter = fleeRetry = 0;
        attackTarget = -1; limp = 0;
        strike.enter(Phases::Idle);
        wounds = Wounds(species);
        auto& bug = game.actors[Parasite];
        const auto& host = game.actors[Daren];
        creatureHurt = bug.hurt;
        hurtAge = std::numeric_limits<float>::infinity();
        nodeStill = 0; nodeLastY = bug.feet.y; nodeAirborne = false;
        for (int i = Mara; i < Parasite; ++i) {
            lastPhysical[i] = game.physical[i];
            for (int j = Mara; j < Parasite; ++j)
                memory[i].knownDead[j] = game.physical[j] == Physical::Dead || !game.actors[j].alive;
        }
        expelled = game.expelled;
        pipeProgress = pipeCoordinate(bug.feet);
        const bool insidePipe = !bug.visible && norm2(bug.feet-pipePosition(pipeProgress)) < 1e-5f;
        if (game.creatureFled) { phase = Phase::Gone; bug.visible = false; }
        else if (expelled) {
            // Sem hospedeiro para onde voltar, só entra no cano quem foge.
            fleeThroughPipe = insidePipe;
            phase = insidePipe ? Phase::UpPipe : Phase::Free;
        }
        else if (bug.visible) phase = Phase::Forage;
        else if (norm2(bug.feet-host.feet) < .025f) phase = Phase::Host;
        else if (insidePipe) phase = host.feet.y > 2.75f ? Phase::UpPipe : Phase::DownPipe;
        else phase = Phase::Hidden;
    }

    static bool hardOrMore(const GameState& game) {
        return game.difficulty == Difficulty::Hard || game.difficulty == Difficulty::Extreme;
    }
    static bool deadOrAway(const GameState& game, int id) {
        return game.carried == id || game.physical[id] == Physical::Dead || !game.actors[id].alive;
    }
    static bool canWalk(const GameState& game, int id) {
        const auto& a = game.actors[id];
        if (!a.alive || a.hurt >= 1.f) return false;
        if (game.carried == id || game.support[id] != -1 || game.physical[id] == Physical::Dead ||
            game.physical[id] == Physical::Critical || game.physical[id] == Physical::Stabilized) return false;
        return !(id == Daren && game.critical && !game.rescued);
    }
    void hit(GameState& game, vec3 at, int victim, Cause cause, bool piercing = false) {
        if (game.hitCount >= game.hits.size()) return;
        game.hits[game.hitCount++] = {at,victim,cause,piercing};
    }
    // Quanto o corpo já levou, de 0 a 1: os golpes sem lugar certo pegam no manto.
    float taken() const {
        const float wound = wounds.wound(mantle);
        return (wounds.lost(mantle) ? std::max(wound,species.life-wounds.life()) : wound)/species.life;
    }
    int torn(int wing) const { return int(std::lround(wounds.wound(wing)/blow)); }
    void tear(int wing, int hits) {
        if (hits > 0)
            wounds.mark(wing,std::min(1.f,(wounds.wound(wing)+float(hits)*blow)/species.parts[wing].resistance));
    }
    float jumpReach(const Species::Skill& skill) const {
        return skill.range/(1.f+.19f*float(limp))/(1.f+.23f*float(torn(leftWing)+torn(rightWing)));
    }
    vec3 threatPoint(const GameState& game, const View& view, int target) const {
        if (target == 4) return view.eye-vec3(0,.62f,0);
        const auto& a = game.actors[target];
        return a.feet+vec3(0,memory[target].resting ? .65f : .90f,0);
    }
    int closeThreat(GameState& game, const View& view, const Species::Skill& skill) const {
        if (!alerted || counter > 0 || grave || game.baneAway) return -1;
        // Unity exige regra de ataque; no nativo a criatura só é ameaça quando livre.
        if (phase != Phase::Forage && phase != Phase::Free) return -1;
        const auto& bug = game.actors[Parasite];
        const vec3 origin = bug.feet+vec3(0,.09f,0);
        const float best = std::min(panic > 0 ? 1.45f : skill.range,jumpReach(skill));
        int chosen = -1; float distance = best*best;
        for (int id = Mara; id < Parasite; ++id) {
            if (deadOrAway(game,id) || game.support[id] != -1) continue;
            const vec3 p = threatPoint(game,view,id);
            const float d = norm2(p-origin);
            if (d >= distance || !visible(*room,view,origin,p)) continue;
            distance = d; chosen = id;
        }
        if (!game.baneAway) {
            const vec3 p = threatPoint(game,view,4);
            const float d = norm2(p-origin);
            if (d < distance && visible(*room,view,origin,p)) chosen = 4;
        }
        return chosen;
    }
    void startFlight(vec3 dangerPoint, float cooldown) {
        alerted = true;
        panic = 5.5f;
        counter = cooldown;
        danger = dangerPoint;
        strike.enter(Phases::Idle);
        attackTarget = -1;
        routes[Parasite].clear();
    }
    void emitAttack(GameState& game, int victim, vec3 contact, bool piercing) {
        const auto& bug = game.actors[Parasite];
        attackEnd = contact;
        hit(game,contact,victim,Cause::Creature,piercing);
        attackTarget = -1;
        strike.enter(Phases::Recoil);
        if (phase == Phase::Free) refuge = chooseRefuge(bug.feet,danger);
    }
    bool shootImpl(GameState& game, float body, int leftHits, int rightHits, bool core) {
        auto& bug = game.actors[Parasite];
        if (!bug.alive || phase == Phase::Gone || phase == Phase::Host) return false;
        tear(leftWing,leftHits);
        tear(rightWing,rightHits);
        wounds.hit(mantle,body);
        limp = std::max(limp,int(std::floor(taken()*5.f)));
        grave = taken() >= .56f;
        const bool pierced = core && wounds.hit(nodule,species.parts[nodule].resistance).dead;
        if (pierced || taken() >= 1.f) {
            bug.alive = false; bug.speed = 0; bug.hurt = 0;
            phase = Phase::Gone;
            strike.enter(Phases::Idle); attackTarget = -1;
            return true;
        }
        if (strike.phase == Phases::Lunge) {
            strike.enter(Phases::Recoil);
            if (phase == Phase::Free) refuge = chooseRefuge(bug.feet,danger);
        } else {
            startFlight(viewDanger,grave ? dread : 1.15f);
            if (phase == Phase::Free) refuge = chooseRefuge(bug.feet,viewDanger);
        }
        return false;
    }
    vec3 viewDanger{};
    std::array<Physical,4> lastPhysical{};

    bool reachable(vec3 from, vec3 goal, int id) {
        if (norm2(from-goal) < .0064f) return true;
        Route probe;
        plan(probe,from,goal,id);
        return !probe.points.empty();
    }
    vec3 safeGoal(const GameState& game, int id, bool crisis) {
        const auto& a = agendas[id];
        const std::array<vec3,4> choices = crisis
            ? std::array<vec3,4>{sofa,a.rest,a.home,agendas[Daren].activity}
            : std::array<vec3,4>{a.home,agendas[Daren].activity,a.rest,sofa};
        for (const auto& p : choices)
            if (reachable(game.actors[id].feet,p,id)) return p;
        return a.home;
    }
    float injuredPace(const GameState& game, const View& view, int id) const {
        for (int other = Mara; other < Parasite; ++other) {
            if (other == id || !canWalk(game,other) || memory[other].shock > 0) continue;
            if (norm2(game.actors[other].feet-game.actors[id].feet) <= 1.05f*1.05f &&
                visible(*room,view,game.actors[other].feet+vec3(0,.8f,0),
                        game.actors[id].feet+vec3(0,.8f,0))) return .91f;
        }
        return .68f;
    }
    // O caso publica a microfonia medida na criatura ou no hospedeiro.
    // Sem posição da caixa no estado compartilhado, esse ponto é o foco audível.
    static vec3 resonance(const GameState& game) {
        const auto& bug = game.actors[Parasite];
        return bug.visible ? bug.feet+vec3(0,.05f,0) : game.actors[Daren].feet+vec3(0,.70f,0);
    }
    void resident(GameState& game, const View& view, int id, float minute, float dt) {
        auto& actor = game.actors[id];
        if (!actor.alive || !actor.visible) return;
        actor.speed = 0;
        actor.door = -1;
        auto& m = memory[id];
        const auto& a = agendas[id];
        const auto& p = profiles[id];
        // P06CanWalk: abrigo da F-1000, carregado, morto, crítico ou estabilizado não andam.
        if (game.support[id] != -1 || game.carried == id || game.physical[id] == Physical::Dead ||
            game.physical[id] == Physical::Critical || game.physical[id] == Physical::Stabilized)
            return;
        // Luto/descoberta de corpos: testemunhas próximas entram em choque e desconfiam.
        for (int other = Mara; other < Parasite; ++other) {
            if (other == id) continue;
            const bool dead = game.physical[other] == Physical::Dead || !game.actors[other].alive;
            if (!dead || m.knownDead[other]) continue;
            m.knownDead[other] = true;
            if (m.shock > 0 || m.grief > 0) continue;
            const float d2 = norm2(actor.feet-game.actors[other].feet);
            if (d2 > 7.f*7.f) continue;
            if (d2 > .36f && !visible(*room,view,actor.feet+vec3(0,.9f,0),
                                      game.actors[other].feet+vec3(0,.45f,0))) continue;
            m.grief = 1.f; m.distrust = std::min(1.f,m.distrust+.6f);
            m.shock = 1800.f; m.alert = 1.f; m.urgency = 1.f;
            m.protectionLevel = 0;
        }
        m.heard = std::max(0.f,m.heard-dt);
        m.startled = std::max(0.f,m.startled-dt);
        m.alert = std::max(0.f,m.alert-dt*.085f);
        m.urgency = std::max(0.f,m.urgency-dt*.11f);
        m.shock = std::max(0.f,m.shock-dt*clockRate);
        m.treatTimer = std::max(0.f,m.treatTimer-dt);
        const vec3 eyes = actor.feet+vec3(0,p.body.height-.12f,0);
        const auto& bug = game.actors[Parasite];
        const vec3 bugPoint = bug.feet+vec3(0,.05f,0);
        const vec3 look{std::sin(actor.yaw),0,std::cos(actor.yaw)};
        const vec3 direction = bugPoint-eyes;
        const float range = norm2(direction);
        const bool saw = bug.alive && bug.visible && range < 25.f &&
            glm::dot(look,direction) > .34f*std::sqrt(range) && visible(*room,view,eyes,bugPoint);
        const bool heardFeedback = audible(squeal,eyes) > p.hearing;
        const bool heardNoise = audible(noise,eyes) > p.hearing;
        // VennFamilyReactions.cs: criatura a até 7 m com linha de visão gera alerta/urgência.
        if (saw && bug.visible) {
            const float d = std::sqrt(range);
            if (d < 7.f && glm::dot(look,direction) > .1f*std::max(1.f,glm::length(direction))) {
                m.alert = std::max(m.alert,.64f);
                m.urgency = std::max(m.urgency,d < 2.5f ? .92f : .68f);
            }
        }
        if (heardFeedback || (heardNoise && noise.strength >= .5f))
            m.alert = std::max(m.alert,heardFeedback ? .55f : .40f);
        // Tiros/ferimentos recentes de outro morador aumentam a desconfiança de quem vê.
        for (int other = Mara; other < Parasite; ++other) {
            if (other == id) continue;
            const bool wounded = game.actors[other].hurt >= 1.f &&
                lastPhysical[other] != Physical::Dead;
            if (wounded && m.alert > 0 && norm2(actor.feet-game.actors[other].feet) < 7.f*7.f &&
                visible(*room,view,eyes,game.actors[other].feet+vec3(0,.9f,0)))
                m.distrust = std::min(1.f,m.distrust+.25f*dt);
        }
        if (saw || heardFeedback || heardNoise) {
            if (m.heard == 0) {
                m.startled = id == Daren ? .65f : .32f;
                m.hide = id == Nilo && std::abs(actor.feet.y-a.rest.y) > 1.f ? agendas[Daren].activity : a.rest;
            }
            m.cue = saw ? bugPoint : heardFeedback ? squeal.field.origin : noise.field.origin;
            m.heard = p.memory;
        }
        const bool lying = asleepAt(a,minute);
        const bool onSofa = id == Daren && atSofa(actor.feet);
        if (actor.hurt >= 1.f || (id == Daren && game.critical && !game.rescued)) { m.resting = false; return; }
        if (onSofa) m.sofa = true;
        if (!(onSofa && lying && !game.evacuated && actor.feet.y > .045f) && fall(actor,id,m.falling,dt)) {
            m.resting = false;
            if (m.sofa && actor.feet.y < .62f && m.falling == 0)
                if (const auto access = sofaAccess(actor.feet,p))
                    crawl(actor,{access->x,actor.feet.y,access->z},p,dt);
            return;
        }
        if (!lying) m.resting = false;
        if (minute >= a.wakes && minute < a.wakes+1) m.sofa = false;
        if (game.speaking == id || actor.talk > .01f) { face(actor,view.eye,dt); return; }
        if (game.evacuated) {
            m.resting = false;
            move(actor,id,evacuation[id],dt,1.25f);
            return;
        }
        // P06FamilyGoal: choque congela a rotina; não anda sozinho.
        if (m.shock > 0) { m.resting = false; m.protectionLevel = 0; return; }
        // VennFamilyDecision.cs: proteção urgente vence rotina/ordem; alerta ou crise.
        if (m.urgency >= .18f) {
            const int level = m.urgency >= .62f ? 2 : 1;
            if (m.protectionLevel != level) {
                m.protectionGoal = safeGoal(game,id,level == 2);
                m.protectionLevel = level;
            }
            m.resting = false;
            if (norm2(actor.feet-m.protectionGoal) > .04f*.04f)
                move(actor,id,m.protectionGoal,dt,level == 2 ? 1.18f : 1.08f);
            else turn(actor,actor.yaw,dt);
            return;
        } else m.protectionLevel = 0;
        if (!lying && !onSofa && giveWay(actor,id,view,dt)) { m.resting = false; return; }
        // P06FamilyGoal: ferido (needsRest) vai ao abrigo seguro e anda mais devagar.
        const bool injuredRest = game.physical[id] == Physical::Injured;
        if (injuredRest) {
            const vec3 goal = safeGoal(game,id,true);
            m.resting = false;
            if (norm2(actor.feet-goal) > .04f*.04f)
                move(actor,id,goal,dt,injuredPace(game,view,id));
            return;
        }
        // P06FamilyGoal: luto persistente procura companhia/abrigo seguro.
        if (m.grief > 0) {
            const vec3 goal = safeGoal(game,id,true);
            m.resting = false;
            if (norm2(actor.feet-goal) > .04f*.04f) move(actor,id,goal,dt,.82f);
            return;
        }
        if (m.heard > 0) {
            m.resting = false;
            if (m.startled > 0 || id == Daren) { face(actor,m.cue,dt); return; }
            if (id == Mara) {
                vec3 source{m.cue.x,actor.feet.y,m.cue.z};
                const vec3 d = source-actor.feet;
                if (norm2(d) > 1.8f && std::abs(m.cue.y-actor.feet.y) < 2.6f)
                    move(actor,id,source-.80f*glm::normalize(d),dt,1.12f);
                face(actor,m.cue,dt);
                return;
            }
            if (id == Lia) {
                vec3 back = actor.feet-m.cue;
                back.y = 0;
                if (norm2(back) < 2.3f*2.3f && norm2(back) > .01f) {
                    if (m.startled == 0 && norm2(m.hide-a.rest) < .01f) m.hide = actor.feet+.85f*glm::normalize(back);
                    move(actor,id,m.hide,dt,1.12f);
                }
                face(actor,m.cue,dt);
                return;
            }
            move(actor,id,m.hide,dt,1.20f);
            return;
        }
        if (lying) {
            const vec3 rest = m.sofa ? sofa : a.rest;
            if (m.resting && norm2(actor.feet-rest) > .55f*.55f) m.resting = false;
            if (!m.resting) m.resting = (onSofa && actor.feet.y > .045f) || move(actor,id,rest,dt,.77f);
            if (m.resting) turn(actor,m.sofa ? pi : 0.f,dt);
            return;
        }
        const bool lastTask = minute >= a.bedtime-10 && minute < a.bedtime;
        const bool activity = lastTask ? id == Daren || id == Mara : m.nextTask;
        if (move(actor,id,activity ? a.activity : a.home,dt)) {
            turn(actor,activity ? a.activityYaw : a.homeYaw,dt);
            m.wait += dt;
            if (!lastTask && m.wait >= (activity ? a.pauseActivity : a.pauseHome)) {
                m.wait = 0;
                m.nextTask = !m.nextTask;
            }
        } else m.wait = 0;
    }

    void transition(Phase next) {
        phase = next;
        phaseTime = 0;
        routes[Parasite].clear();
    }
    std::optional<vec3> sofaAccess(vec3 perch, const Profile& profile) const {
        auto safe = [&](vec3 floor) {
            const vec3 edge{floor.x,perch.y,floor.z};
            return navigator.walk(floor,floor,profile.body) && navigator.clear(floor,edge,profile.body) &&
                navigator.clear(edge,perch,profile.body);
        };
        const vec3 floor = point(xz(perch),0.f);
        if (safe(floor)) return floor;
        for (const float distance : {.24f,.48f,.72f})
            for (const vec2 direction : std::array{vec2(0,1),vec2(1,0),vec2(-1,0),vec2(0,-1),
                    vec2(.7071f,.7071f),vec2(-.7071f,.7071f),vec2(.7071f,-.7071f),vec2(-.7071f,-.7071f)}) {
                const vec3 edge = floor+point(distance*direction,0.f);
                if (safe(edge)) return edge;
            }
        return std::nullopt;
    }

    bool crawl(Actor& actor, vec3 target, const Profile& profile, float dt) const {
        const vec3 delta = target-actor.feet;
        const float length = glm::length(delta);
        if (length < .001f) return true;
        const float amount = std::min(length,profile.speed*dt);
        const vec3 next = actor.feet+delta*(amount/length);
        if (!navigator.clear(actor.feet,next,profile.body)) return false;
        face(actor,next,dt);
        actor.feet = next;
        actor.speed = amount/dt;
        return amount == length;
    }

    bool dropCreature(Actor& bug, float dt) {
        const auto& route = routes[Parasite];
        return (route.next == route.points.size() || !route.points[route.next].climb) &&
            fall(bug,Parasite,creatureFall,dt);
    }

    vec3 chooseRefuge(vec3 from, vec3 danger) {
        constexpr std::array choices{shelter, vec3(3.35f,0,9.8f), vec3(6.14f,0,11.48f),
            vec3(-.06f,0,.84f), vec3(-1.95f,0,5.4f), vec3(4.75f,3,9.52f), vec3(-1.6f,3,7.f),
            vec3(5.25f,0,-1.65f), vec3(6.21f,0,14.64f)};
        std::array<std::pair<float,vec3>,choices.size()> candidates;
        size_t count = 0;
        for (const auto& p : choices) {
            const float distance = norm2(p-from);
            if (std::abs(p.y-from.y) > .5f || distance < .25f || !mouthOpen(p)) continue;
            const float score = std::min(25.f,norm2(p-danger))-.85f*distance;
            size_t slot = count++;
            while (slot && candidates[slot-1].first < score) {
                candidates[slot] = candidates[slot-1];
                --slot;
            }
            candidates[slot] = {score,p};
        }
        auto& route = routes[Parasite];
        for (size_t i = 0; i < count; ++i) {
            const auto p = candidates[i].second;
            plan(route,from,p,Parasite);
            if (route.points.empty()) continue;
            route.assigned = true;
            route.goal = p;
            return p;
        }
        route.clear();
        return from;
    }

    // Livre, ela alterna os pontos de abrigo e de ronda no compasso da rotina da ficha.
    bool patrolling() const {
        float cycle = 0;
        for (const auto& task : species.routine) cycle += task.seconds;
        if (!(cycle > 0)) return false;
        float left = std::fmod(phaseTime,cycle);
        for (const auto& task : species.routine) {
            if (left < task.seconds) return task.chore == Species::Chore::Patrol;
            left -= task.seconds;
        }
        return species.routine.back().chore == Species::Chore::Patrol;
    }

    void parasite(GameState& game, const View& view, float minute, float dt) {
        auto& bug = game.actors[Parasite];
        const auto& host = game.actors[Daren];
        if (!bug.alive) return;
        bug.speed = 0;
        viewDanger = view.eye;
        if (phase == Phase::Gone) {
            bug.visible = false;
            if (bug.alive && game.creatureFled) return;
            game.creatureFled = true;
            return;
        }
        if (phase != Phase::Gone && game.creatureFled) {
            phase = Phase::Gone;
            bug.visible = false;
            bug.speed = 0;
            return;
        }
        if (phase != Phase::Free && !host.alive) { bug.visible = false; return; }
        if (bug.hurt >= 1.f) return;
        const bool insidePipe = phase == Phase::DownPipe || phase == Phase::UpPipe;
        if (expelled && !insidePipe && phase != Phase::Free) transition(Phase::Free);
        if (!bug.visible && !insidePipe && phase != Phase::Host) return;
        if (phase == Phase::Hidden) transition(Phase::Returning);
        if (phase == Phase::Host && bug.visible) transition(Phase::Returning);
        const bool resting = host.visible && memory[Daren].resting && game.speaking != Daren && host.talk <= .01f;
        if (resting && !restArmed) {
            huntAfter = elapsed+mealDelay;
            restArmed = true;
        }
        phaseTime += dt;
        creatureMemory = std::max(0.f,creatureMemory-dt);
        const bool wasAlarmed = alarm > 0;
        alarm = game.feedback > 0 ? .85f : std::max(0.f,alarm-dt);
        const vec3 ears = bug.feet+vec3(0,.06f,0);
        const vec3 beam = ears-view.eye;
        const bool lit = view.flashlight && bug.visible && norm2(beam) < 36.f &&
            glm::dot(view.forward,beam) > .87f*glm::length(beam) && visible(*room,view,view.eye,ears);
        const bool injured = bug.hurt > creatureHurt;
        creatureHurt = bug.hurt;
        hurtAge = injured ? 0.f : hurtAge+dt;
        // Golpe direto do Case (V = .29 de dano corporal em VennPlayer.Strike) sem chamar shoot.
        const bool shellHurt = bug.hurt >= .8f && bug.hurt <= .95f;
        if (bug.hurt < .5f) shotNotified = false;
        if (shellHurt && !shotNotified) {
            shotNotified = true;
            shootImpl(game,blow,0,0,false);
        }
        if ((alarm > 0 && !wasAlarmed) || (lit && !fleeing)) {
            fleeing = true;
            creatureMemory = 4.f;
            startFlight(view.eye,dread);
            if (phase == Phase::Free) refuge = chooseRefuge(bug.feet,view.eye);
        } else if (injured) {
            fleeing = true;
            creatureMemory = 4.f;
            if (!shotNotified) startFlight(view.eye,grave ? dread : 1.15f);
            if (phase == Phase::Free) refuge = chooseRefuge(bug.feet,view.eye);
        } else if (!fleeing && curiosity && noticed(noise,view,bug,ears)) {
            creatureCue = {view.eye.x,bug.feet.y,view.eye.z};
            creatureMemory = species.memorySeconds;
        }
        if (creatureMemory == 0 && alarm == 0) fleeing = false;
        bool frightened = alarm > 0 || lit || fleeing;
        const bool upstairs = host.feet.y > 2.75f;
        const bool lower = bug.feet.y < .4f;
        const auto& profile = profiles[Parasite];
        // Caça (VennHunt.cs): cooldown, fuga, bote em três estados (Threat/Lunge/Recoil).
        counter = std::max(0.f,counter-dt);
        panic = std::max(0.f,panic-dt);
        fleeRetry = std::max(0.f,fleeRetry-dt);
        if (phase == Phase::Forage || phase == Phase::Free) {
            if (strike.phase == Phases::Idle && attackTarget < 0)
                for (const auto& skill : species.skills) {
                    if (skill.kind != Species::SkillKind::Attack || !skill.free) continue;
                    const int target = closeThreat(game,view,skill);
                    if (target < 0) continue;
                    attack = &skill;
                    attackTarget = target;
                    attackOrigin = bug.feet;
                    attackEnd = threatPoint(game,view,target);
                    strike.enter(Phases::Windup);
                    strike.time = Strike::duration(skill,Phases::Windup);
                    break;
                }
            if (strike.phase == Phases::Windup && attackTarget >= 0) {
                const vec3 point = threatPoint(game,view,attackTarget);
                const vec3 delta = point-(attackOrigin+vec3(0,.09f,0));
                const float reach = jumpReach(*attack);
                if (norm2(delta) > reach*reach ||
                    !visible(*room,view,attackOrigin+vec3(0,.09f,0),point)) {
                    startFlight(point,attack->recharge);
                    fleeing = true;
                    creatureMemory = 4.f;
                    frightened = true;
                } else {
                face(bug,point,dt);
                strike.time -= dt;
                if (strike.time <= 0) {
                    attackEnd = point;
                    attackOrigin = bug.feet;
                    strike.enter(Phases::Lunge);
                }
                return;
                }
            }
            if (strike.phase == Phases::Lunge) {
                const vec3 from = bug.feet;
                strike.time = std::min(1.f,strike.time+dt/attack->lunge);
                bug.feet = Strike::path(attackOrigin,attackEnd,attack->arc,strike.time);
                bug.speed = glm::length(bug.feet-from)/dt;
                const vec3 dir = attackEnd-attackOrigin;
                const float dirLength = glm::length(dir);
                const vec3 normal = dirLength > 1e-4f ? dir/dirLength : vec3(0,0,1);
                int victim = -1; float bestT = 2.f; vec3 contact{};
                auto test = [&](vec3 p, int id) {
                    const auto s = Strike::touches(from,bug.feet,p,id == 4 ? .37f : .34f);
                    if (!s || *s >= bestT) return;
                    const vec3 at = from+(bug.feet-from)**s;
                    bestT = *s; victim = id; contact = at+(p-at)*.5f;
                };
                for (int id = Mara; id < Parasite; ++id) {
                    if (deadOrAway(game,id) || game.support[id] != -1) continue;
                    test(threatPoint(game,view,id),id);
                }
                if (!game.baneAway) test(threatPoint(game,view,4),4);
                if (victim >= 0) {
                    const bool piercing = glm::dot(normal,glm::normalize(attackEnd-attackOrigin+vec3(1e-4f))) > .78f;
                    emitAttack(game,victim,contact,piercing);
                    return;
                }
                if (strike.time >= 1.f) {
                    // Fim da investida sem contato: foge e espera a recarga.
                    startFlight(attackEnd,attack->recharge);
                    fleeing = true;
                    creatureMemory = 4.f;
                    frightened = true;
                }
                return;
            }
            if (strike.phase == Phases::Recoil) {
                strike.time = std::min(1.f,strike.time+dt/attack->recoil);
                if (strike.time >= 1.f) {
                    startFlight(attackEnd,attack->recharge);
                    if (phase == Phase::Free) refuge = chooseRefuge(bug.feet,attackEnd);
                }
                return;
            }
            // VennHunt.cs 646: fuga por escolha de saída, Difícil+, noite, alertada.
            const bool night = minute >= 21.f*60 || minute < 6.f*60;
            if (fleeing && hardOrMore(game) && night && alerted && !grave && fleeRetry <= 0 &&
                mouthOpen(pipeBottom) && mouthOpen(pipeTop)) {
                // ChooseExit: cano sob a cama (saída usada pela criatura no caso).
                creatureMemory = std::max(creatureMemory,1.f);
                const vec3 exit = pipeBottom;
                if (norm2(xz(bug.feet-exit)) < .04f && std::abs(bug.feet.y-exit.y) < .25f) {
                    bug.visible = true;
                    bug.feet = pipeBottom;
                    fleeThroughPipe = true;
                    enterPipe(bug,false);
                    return;
                }
                move(bug,Parasite,exit,dt,1.45f);
                face(bug,exit,dt);
                if (routes[Parasite].points.empty()) fleeRetry = 3; // AbortExit: sem caminho, foge para um abrigo.
                return;
            }
        }
        switch (phase) {
        case Phase::Host:
            bug.feet = host.feet;
            if (resting && !game.critical && !game.evacuated && minute < nightLimit &&
                elapsed >= huntAfter && !frightened) {
                bug.visible = true;
                mealCompleted = false;
                transition(Phase::Leaving);
            }
            break;
        case Phase::Leaving:
            if (frightened || !resting) { transition(Phase::Returning); break; }
            if (atSofa(host.feet) && host.feet.y > .045f && std::abs(bug.feet.y-host.feet.y) < .001f) {
                const auto access = sofaAccess(host.feet,profile);
                if (!access || !crawl(bug,{access->x,host.feet.y,access->z},profile,dt)) break;
                transition(Phase::Forage);
                break;
            }
            if (fall(bug,Parasite,creatureFall,dt)) break;
            transition(upstairs && mouthOpen(pipeTop) && mouthOpen(pipeBottom) ? Phase::ToPipe : Phase::Forage);
            break;
        case Phase::ToPipe:
            if (frightened || !resting) transition(Phase::Returning);
            else if (phaseTime > 5.f || !mouthOpen(pipeTop) || !mouthOpen(pipeBottom)) transition(Phase::Forage);
            else if (move(bug,Parasite,pipeTop,dt,1.1f)) enterPipe(bug,true);
            break;
        case Phase::DownPipe:
            if (frightened && mouthOpen(pipeTop)) transition(Phase::UpPipe);
            else traversePipe(bug,true,dt);
            break;
        case Phase::Forage:
            if (frightened || phaseTime > 17.f || !resting) {
                mealCompleted = phaseTime > 17.f;
                transition(Phase::Retreat);
            } else if (dropCreature(bug,dt)) {
                break;
            } else if (creatureMemory > 0) {
                move(bug,Parasite,creatureCue,dt,curiosity.value_or(1.f));
                face(bug,creatureCue,dt);
            } else move(bug,Parasite,phaseTime < 9.f ? laundry : shelter,dt);
            break;
        case Phase::Retreat:
            if (!upstairs || !lower || phaseTime > 6.f || !mouthOpen(pipeBottom) || !mouthOpen(pipeTop))
                transition(Phase::Returning);
            else if (move(bug,Parasite,pipeBottom,dt,1.36f)) enterPipe(bug,false);
            break;
        case Phase::UpPipe:
            traversePipe(bug,false,dt);
            break;
        case Phase::Returning: {
            if (!host.visible) break;
            const bool perched = atSofa(host.feet) && host.feet.y > .045f;
            if (perched) {
                if (norm2(bug.feet-host.feet) >= .0025f) {
                    const auto access = sofaAccess(host.feet,profile);
                    if (!access) break;
                    const vec3 edge{access->x,host.feet.y,access->z};
                    if (std::abs(bug.feet.y-host.feet.y) < .001f &&
                        navigator.clear(bug.feet,host.feet,profile.body))
                        crawl(bug,host.feet,profile,dt);
                    else if (norm2(xz(bug.feet-*access)) < 1e-6f) crawl(bug,edge,profile,dt);
                    else move(bug,Parasite,*access,dt,1.28f);
                }
            } else move(bug,Parasite,host.feet,dt,1.28f);
            if (norm2(bug.feet-host.feet) < .0025f &&
                (perched ? navigator.clear(bug.feet,host.feet,profile.body)
                         : navigator.walk(bug.feet,host.feet,profile.body))) {
                bug.visible = false;
                bug.feet = host.feet;
                huntAfter = elapsed+(mealCompleted ? mealDelay : 20.f);
                transition(Phase::Host);
            }
            break;
        }
        case Phase::Free:
            if (dropCreature(bug,dt)) break;
            if (frightened) move(bug,Parasite,refuge,dt,escape);
            else if (creatureMemory > 0) move(bug,Parasite,creatureCue,dt,curiosity.value_or(1.f));
            else move(bug,Parasite,patrolling() ? vec3(3.35f,0,9.8f) : shelter,dt);
            break;
        case Phase::Hidden: case Phase::Gone:
            break;
        }
    }
};

Behavior::Behavior(const Room& room, const Species& species, const Acoustics& acoustics, GameState& game)
    : state(std::make_unique<State>(species,acoustics)) {
    rebuild(room);
    for (int id = Mara; id < Parasite; ++id) {
        auto& a = game.actors[id];
        if (a.alive && a.visible && a.feet == vec3(0) && game.elapsed == 0) {
            a.feet = agendas[id].home;
            a.yaw = agendas[id].homeYaw;
        }
    }
    auto& bug = game.actors[Parasite];
    if (!game.expelled && bug.alive && bug.feet == vec3(0) && game.elapsed == 0) {
        bug.feet = game.actors[Daren].feet;
        bug.visible = false;
    }
    state->reset(game);
}
Behavior::~Behavior() = default;

void Behavior::rebuild(const Room& room) { state->rebuild(room); }

void Behavior::bar(std::span<const uint8_t> bolted) { state->navigator.bar(bolted); }

Species::Clip Behavior::pose(const GameState& game) const {
    using Clip = Species::Clip;
    const auto& s = *state;
    const auto& bug = game.actors[Parasite];
    if (!bug.alive) return Clip::Death;
    if (game.nodeExposed) return Clip::Pain;
    const auto phase = s.strike.phase;
    if (phase == Strike::Phase::Windup) return Clip::Alert;
    if (phase == Strike::Phase::Lunge) return Clip::Attack;
    if (phase == Strike::Phase::Recoil) return Clip::Recoil;
    if (game.feedback > 0 || bug.hurt >= .99f) return Clip::Withdraw;
    if (s.hurtAge < hurtShow) return Clip::Pain;
    const bool moving = bug.speed > .025f;
    if (s.fleeing || s.alarm > 0) return moving ? Clip::Flee : Clip::Withdraw;
    if (s.creatureMemory > 0 && !moving) return Clip::Alert;
    return moving ? Clip::Walk : Clip::Idle;
}

void Behavior::advance(GameState& game, const View& view, float dt) {
    if (!(dt > 0) || !std::isfinite(dt)) return;
    auto& s = *state;
    s.updateGeometry(view);
    s.wetness = view.wetness;
    if (game.elapsed < s.observed) s.reset(game);
    const bool justExpelled = game.expelled && !std::exchange(s.expelled,game.expelled);
    if (justExpelled) {
        // O caso aplica o impulso e pode conter a criatura neste mesmo quadro.
        // VennP03Trap.cs: StartFlight(s.bug,0,8) ao ser expulsa.
        s.transition(State::Phase::Free);
        s.fleeing = true;
        s.alarm = 0;
        s.creatureMemory = 4.f;
        s.alerted = true;
        s.counter = dread;
        s.panic = 5.5f;
    }
    float seconds = 0;
    if (game.elapsed > s.observed) {
        s.externalClock = true;
        s.observed = game.elapsed;
        seconds = std::max(0.f,game.elapsed-s.elapsed);
    } else if (!s.externalClock) seconds = dt;
    const float deadline = s.elapsed+seconds;
    const int substeps = std::max(1,int(std::ceil(seconds/.25f)));
    const float interval = seconds > 0 ? seconds/substeps : std::min(dt,.25f);
    const float start = s.elapsed;
    s.spread(s.noise);
    s.spread(s.squeal);
    const bool noise = game.noise >= .10f, feedback = game.feedback > 0;
    if (noise && !s.noiseHigh) s.emit(s.noise,view.eye,game.noise);
    if (feedback && !s.feedbackHigh) s.emit(s.squeal,s.resonance(game),game.feedback);
    s.noiseHigh = noise;
    s.feedbackHigh = feedback;
    for (int i = 0; i < substeps; ++i) {
        s.elapsed = std::min(deadline,start+interval*(i+1));
        const float minute = std::fmod(startMinute+s.elapsed*clockRate/60,24.f*60);
        for (int id = Mara; id < Parasite; ++id) {
            s.resident(game,view,id,minute,interval);
            s.lastPhysical[id] = game.physical[id];
        }
        if (!justExpelled) s.parasite(game,view,minute,interval);
        s.noise.fresh = s.squeal.fresh = false;
    }
    const auto& bug = game.actors[Parasite];
    // Unity: exposed = p03Impact > 0 (janela após a queda), nunca em voo.
    if (std::abs(bug.feet.y-s.nodeLastY) > .002f) s.nodeStill = 0;
    else if (s.nodeStill < 3) ++s.nodeStill;
    s.nodeAirborne = game.expelled && s.nodeStill < 2;
    s.nodeLastY = bug.feet.y;
    game.nodeExposed = s.phase != State::Phase::Gone && bug.alive && bug.visible &&
        game.expelled && bug.hurt >= .99f && !s.nodeAirborne;
    float distrust = 0, grief = 0;
    for (const auto& m : s.memory) {
        distrust = std::max(distrust,m.distrust);
        grief = std::max(grief,m.grief);
    }
    game.distrust = std::max(game.distrust,distrust);
    game.grief = std::max(game.grief,grief);
}

bool Behavior::shoot(GameState& game, float bodyDamage, int leftWingHits, int rightWingHits, bool nodule) {
    auto& s = *state;
    const bool killed = s.shootImpl(game,bodyDamage,leftWingHits,rightWingHits,nodule);
    s.shotNotified = true;
    auto& bug = game.actors[Parasite];
    if (!killed && bug.alive) bug.hurt = std::max(bug.hurt,.88f);
    game.nodeExposed = !killed && s.phase != State::Phase::Gone && bug.alive && bug.visible &&
        game.expelled && bug.hurt >= .99f && !s.nodeAirborne;
    return killed;
}
} // namespace venn
