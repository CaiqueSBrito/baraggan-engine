#include "case.hpp"
#include "devices.hpp"
#include "domains/criaturas.hpp"
#include "audio.hpp"
#include "avatar.hpp"
#include "behavior.hpp"
#include "creature.hpp"
#include "exploration.hpp"
#include "incident.hpp"
#include "navigation.hpp"
#include "nodes/casa.hpp"
#include "nodes/som.hpp"
#include "nodes/tela.hpp"
#include "player_actions.hpp"
#include "renderer.hpp"
#include "scene_targets.hpp"

#include <SDL3/SDL_keyboard.h>

#include <algorithm>
#include <cmath>
#include <string_view>
#include <vector>
namespace venn {

namespace {
constexpr float day = 86400.f;
constexpr float hour = 3600.f;
constexpr float flightTime = .42f;
constexpr glm::vec3 up{0, 1, 0};
constexpr float heights[]{1.62f, 1.76f, 1.63f, 1.23f, .43f};
constexpr float lyingReach = .3f, lyingHeight = .28f; // Meia-largura e altura de um corpo caído, em alturas dele.
constexpr float shotForce = 70.f;     // N·s de uma carga em quem ela derruba.
constexpr float actorRadius[]{.28f, .31f, .26f, .24f, .33f};
constexpr float trapSeconds = 4.8f;
constexpr float doorSeconds = 1.35f; // A espera do pronto `bater-e-ser-recebido`.
constexpr float aimCone = .92f; // Cone de mira (~23°) para vítimas.
constexpr uint32_t firstPoint = 1u << 16; // Pontos do manifesto como alvos, longe dos itens que o jogador põe na cena.

float lengthSquared(glm::vec3 v) { return glm::dot(v,v); }
glm::vec3 normal(glm::vec3 v, glm::vec3 fallback = glm::vec3(0,0,1)) {
    const float squared = lengthSquared(v);
    return squared > 1e-8f ? v/std::sqrt(squared) : fallback;
}
float daySecond(float clock) { return std::fmod(clock,day); }
glm::vec3 midpoint(const Body& b) { return {b.center.x,(b.bottom+b.top)*.5f,b.center.y}; }
glm::vec3 center(const Actor& a, int i) { return a.feet + up*(.59f*heights[i]); }

bool within(const Body& b, glm::vec3 point) {
    const glm::vec2 way = xz(point)-b.center;
    return point.y >= b.bottom && point.y <= b.top && std::abs(glm::dot(way,b.axis)) <= b.half.x &&
           std::abs(glm::dot(way,glm::vec2(-b.axis.y,b.axis.x))) <= b.half.y;
}

bool aiming(const View& view, glm::vec3 point, float maxDistance, float cosine) {
    const auto delta = point-view.eye;
    const float range = lengthSquared(delta);
    return range <= maxDistance*maxDistance && range > 1e-6f &&
           glm::dot(view.forward,delta) >= std::sqrt(range)*cosine;
}
}

bool toolHasFunction(std::string_view tool) {
    return !std::ranges::contains(std::array{"microfone","uv","termica","kit_amostras","martelo"},tool,
                                  [](const char* id) { return std::string_view(id); });
}

Playable Case::playerIn(const Room& room, std::string_view id) {
    if (auto who = playableFrom(room.players, id)) return *who;
    throw std::runtime_error("Personagem jogável \"" + std::string(id) + "\" não existe neste lugar.");
}

Case::Case(const Room& room, const OccurrenceSpec& spec, Playable who)
    : room_(room), spec_(spec),
      occurrenceId_(newOccurrenceId()),
      startSeconds(float(spec.clock)), agreedPayment(spec.payment),
      tailgate_(spec.deposit ? spec.deposit->position : glm::vec3{}),
      bed_{5.22f,3.48f,10.94f}, pipe_{5.31f,2.87f,11.32f},
      weakWall_{5.25f,1.45f,8.70f},
      who_(std::move(who)) {
    if (!spec_.venn()) {
        for (int i = 0; i < Parasite; ++i) {
            state.actors[i].visible = false;
            state.actors[i].alive = true;
        }
        state.actors[Parasite].visible = false;
        state.actors[Parasite].alive = true;
    }
    for (std::size_t i = 0; i < spec_.watch.size(); ++i) watchIds_.push_back("vigilia-"+std::to_string(i+1));
    auto nearestDoor = [&](glm::vec3 point) {
        int index = -1;
        float best = 1.0f;
        for (int i = 0; i < room.doors; ++i) {
            const float d = lengthSquared(midpoint(room.bodies[i])-point);
            if (d < best) { best = d; index = i; }
        }
        return index;
    };
    // Só a casa dos Venn tem quem receba à porta; nas outras ocorrências o acesso começa destrancado.
    if (spec_.venn()) {
        frontDoor_ = nearestDoor({4.03f,1,-.73f});
        backDoor_ = nearestDoor({3.65f,1,13.25f});
    }
    rebuild();
    samples_.reserve(maximumSamples);
    feedback_ = spec_.notice;
    wireModules();
}

void Case::rebuild() {
    const auto& room = room_;
    weakBody_ = -1;
    if (!spec_.venn()) return;
    float span = .6f;
    for (int i = room.radiogram()+1; i < int(room.bodies.size()); ++i) {
        const auto& b = room.bodies[i];
        if (!room.collides(i)) continue;
        if (b.bottom > .5f || b.top < 2.45f || std::min(b.half.x,b.half.y) > .25f ||
            std::max(b.half.x,b.half.y) < .65f) continue;
        const glm::vec2 delta = xz(weakWall_)-b.center;
        const glm::vec2 local{glm::dot(delta,b.axis),glm::dot(delta,glm::vec2(-b.axis.y,b.axis.x))};
        const float distance = glm::length(glm::max(glm::abs(local)-b.half,glm::vec2(0)));
        if (distance < span) { span = distance; weakBody_ = i; }
    }
}

std::pair<int,float> Case::figure(glm::vec3 origin, glm::vec3 direction, float limit) const {
    std::pair nearest{-1,limit};
    for (int i = 0; i < ActorCount; ++i) {
        const auto& actor = state.actors[i];
        if (!actor.visible) continue;
        const bool down = lying(i);
        const float half = down ? lyingReach*heights[i] : actorRadius[i];
        const float height = down || !actor.alive ? lyingHeight*heights[i] : heights[i];
        const auto hit = rayBox(origin,direction,actor.feet-glm::vec3(half,0.f,half),
                                actor.feet+glm::vec3(half,height,half),nearest.second);
        if (hit.distance < nearest.second) nearest = {i,hit.distance};
    }
    return nearest;
}

const Thing* Case::castOf(int resident) const {
    const auto found = std::ranges::find_if(room_.things,[&](const Thing& one) {
        return one.kind == Target::Kind::Npc && spec_.embodies(one.id) && one.id.ends_with(residentIds[size_t(resident)]);
    });
    return found == room_.things.end() ? nullptr : &*found;
}

// Os moradores para o sistema de pessoas, que não os encena.
int Case::resident(std::string_view id) const {
    if (vennCast() && spec_.embodies(id))
        for (int i = 0; i < Parasite; ++i) if (id.ends_with(residentIds[size_t(i)])) return i;
    return -1;
}

std::optional<People::State> Case::condition(std::string_view id) const {
    if (const int i = resident(id); i >= 0) {
        const auto& body = consequences_.resident(i);
        constexpr Condition conditions[]{Condition::Healthy,Condition::Injured,Condition::Critical,Condition::Stable,Condition::Dead};
        static_assert(std::size(conditions) == size_t(Physical::Dead)+1);
        const Harm harm = body.cause == Cause::Shot ? Harm::Shot : body.cause == Cause::Creature ? Harm::Creature :
                          body.cause == Cause::None ? Harm::None : Harm::Collapse;
        return People::State{conditions[size_t(body.physical)],harm,consequences_.canWalk(i) && !lying(i),body.buried,body.treatmentStage > 0};
    }
    return std::nullopt;
}

void Case::change(std::string_view id, Condition condition, Harm harm) {
    constexpr Physical physical[]{Physical::Healthy,Physical::Injured,Physical::Critical,Physical::Stabilized,Physical::Dead};
    const Cause cause = harm == Harm::None ? Cause::None : harm == Harm::Shot ? Cause::Shot : harm == Harm::Creature ? Cause::Creature : Cause::Accident;
    consequences_.change(resident(id),physical[size_t(condition)],cause);
}

void Case::bury(std::string_view id, bool buried) {
    if (buried) consequences_.bury(resident(id));
    else consequences_.unbury(resident(id));
}

void Case::bandage(std::string_view id, bool dressed) { consequences_.bandage(resident(id),dressed); }

bool Case::carry(std::string_view id) {
    const int i = resident(id);
    if (!consequences_.carry(i)) return false;
    if (!state.actors[size_t(i)].alive) tutorial_.completeAction(Tutorial::Action::CorpseLift);
    return true;
}

// No banco da F-1000, na cama ou no sofá à frente, ou no chão, à frente do jogador.
bool Case::settle(const Target& place, const View& view) {
    const bool bench = place.kind == Target::Kind::Placed && place.index == benchPoint();
    const bool done = bench || place.kind == Target::Kind::Point
        ? consequences_.setDown(bench ? "" : aiming(view,bed_,2.6f,.82f) ? "DoubleBed" : aiming(view,sofa,2.6f,.82f) ? "Sofa" : "")
        : consequences_.setDownOnGround();
    if (done) tutorial_.complete(Tutorial::Lesson::SetDown);
    return done;
}

bool Case::handsFree() const {
    return !(handsBusy() || careOpen() || page() == "guia" || page() == "relatorio");
}

const People::Aid* Case::aid() const { return systems_ && systems_->people ? systems_->people->aid() : nullptr; }

std::string_view Case::shouldered() const {
    const Thing* const placed = consequences_.carrying() ? castOf(consequences_.carried()) : nullptr;
    return placed ? std::string_view(placed->id) : std::string_view{};
}

Habitat* Case::habitat() const {
    return systems_ && systems_->beasts ? beastsHabitat(*systems_->beasts) : nullptr;
}

size_t Case::creatureCount() const {
    const auto* wild = habitat();
    return wild ? wild->size() : 0;
}

std::optional<SceneTargets::Touch> Case::touch(glm::vec3 from, glm::vec3 way, float reach) const {
    const auto [actor,metres] = figure(from,way,reach);
    if (const auto* wild = habitat()) {
        if (const auto met = wild->aim(from,way,metres); met.creature >= 0)
            return SceneTargets::Touch{{.kind = Target::Kind::Creature,.index = uint32_t(met.creature)},met.distance,met.part};
    }
    if (actor == Parasite) return SceneTargets::Touch{{.kind = Target::Kind::Creature,.index = uint32_t(creatureCount())},metres};
    const Thing* const placed = actor < 0 ? nullptr : castOf(actor);
    if (!placed) return std::nullopt;
    return SceneTargets::Touch{{.kind = Target::Kind::Npc,.index = uint32_t(placed-room_.things.data())},metres};
}

uint32_t Case::benchPoint() const { return supportPoint()+3+uint32_t(spec_.watch.size()); }

uint32_t Case::reservePoint() const { return benchPoint() + 1; }

uint32_t Case::supportPoint() const { return firstPoint+2+uint32_t(spec_.traces.size()); }

void Case::beings(std::vector<Being>& out) const {
    if (spec_.breaker) // Sem volume: a mira não o pega, e as regras o acham pelo grupo.
        out.push_back({.id = "disjuntor",.name = "Disjuntor",.kind = Target::Kind::Placed,.index = firstPoint,.feet = *spec_.breaker,.group = "disjuntor"});
    if (weakBody_ >= 0 && !structureFailed_)
        out.push_back({.id = "apoio",.name = "Apoio",.kind = Target::Kind::Placed,.index = supportPoint(),.feet = weakWall_,.group = "apoio",.body = weakBody_});
    if (systems_) for (size_t i = 0; i < spec_.traces.size(); ++i) { // Registrado, o vestígio sai da cena.
        const auto& trace = spec_.traces[i];
        if (!collected(i))
            out.push_back({.id = trace.id,.name = trace.title,.kind = Target::Kind::Placed,.index = firstPoint+1+uint32_t(i),
                           .feet = trace.position,.group = "vestigio",.note = trace.note,.reach = trace.reach});
    }
    if (spec_.deposit) {
        // Pega-se pela borda da caçamba mais perto do jogador, se o depósito está junto dela.
        const glm::vec2 low{rimMinX, rimMinZ}, high{rimMaxX, rimMaxZ};
        std::optional<glm::vec3> grip;
        if (systems_ && glm::distance(xz(tailgate_), glm::clamp(xz(tailgate_), low, high)) < 1.f) {
            const glm::vec2 near = glm::clamp(xz(*systems_->targets->at(systems_->targets->player())), low, high);
            grip = {near.x,rimTop,near.y};
        }
        out.push_back({.id = "deposito",.name = "Depósito",.kind = Target::Kind::Placed,.index = firstPoint+1+uint32_t(spec_.traces.size()),
                       .feet = tailgate_,.group = Items::depot,.grip = grip});
    }
    if (spec_.cab) {
        out.push_back({.id = "cabine",.name = "Cabine da F-1000",.kind = Target::Kind::Placed,.index = supportPoint()+1,.feet = cabSeat,.group = "veiculo"});
        out.push_back({.id = "saida-da-cabine",.name = "Calçada",.kind = Target::Kind::Placed,.index = supportPoint()+2,.feet = cabStep+up,
                       .group = "saida_do_veiculo"});
    }
    if (const bool full = shelteredResident() >= 0; consequences_.atPassengerDoor() && (full || consequences_.passengerAvailable()))
        out.push_back({.id = "banco",.name = "Banco da F-1000",.kind = Target::Kind::Placed,.index = benchPoint(),.feet = passengerStep,
                       .group = full ? "abrigo_ocupado" : "abrigo"});
    if (spec_.venn() && consequences_.canCollectPayment())
        out.push_back({.id = "reserva",.name = "Reserva",.kind = Target::Kind::Placed,.index = reservePoint(),
                       .feet = money - glm::vec3(0.f,.25f,0.f),.height = .5f,.radius = .35f,.group = "pagador",.grip = money});
    for (std::size_t i = 0; i < spec_.watch.size(); ++i)
        out.push_back({.id = watchIds_[i],.name = "Ponto de vigília",.kind = Target::Kind::Placed,.index = supportPoint()+3+uint32_t(i),
                       .feet = spec_.watch[i],.group = "vigilia"});
    using Kind = Target::Kind;
    if (vennCast()) for (int i = 0; i < ActorCount; ++i) {
        const auto& actor = state.actors[i];
        const float height = (lying(i) || !actor.alive ? lyingHeight : 1.f)*heights[i];
        Being one{.id = bodyId(i),.name = speakers[size_t(i)],.kind = Kind::Creature,
                  .index = i == Parasite ? uint32_t(creatureCount()) : 0u,
                  .feet = actor.feet,.yaw = actor.yaw,.height = height,.radius = actorRadius[i],.visible = actor.visible,.alive = actor.alive,
                  .trappable = i != Parasite || vulnerable_ == 0.f};
        if (i == Parasite) {
            out.push_back(one);
            break;
        }
        one.kind = Kind::Npc;
        if (const Thing* placed = castOf(i)) {
            one.id = placed->id;
            out.push_back(one);
        }
    }
}

Stance Case::stance(const View& view) const {
    Stance s;
    const bool inTalk = talking();
    s.firstPerson = seated() || inTalk || photoMode() || monitorOpen() || clinic().buried();
    s.hidden = seated() || clinic().atHome();
    if (inTalk) {
        const int r = resident(story().talking());
        s.speaker = r >= 0 ? std::string_view(residentIds[size_t(r)]) : std::string_view(story().talking());
    }
    s.tool = items().wielded();
    s.aiming = items().braced() && s.tool == "espingarda";
    s.placing = placingCamera();
    s.pointing = s.tool == "martelo";
    s.carrying = consequences_.carrying();
    s.hurt = clinic().impairment().legs;
    s.tending = clinic().busy() && !clinic().buried();
    if (const int victim = aid() ? slotOf(aid()->who) : -1; holdingE_ && victim >= 0 && victim < Parasite) {
        // Corpo caído: a mão vai ao alto do quadril; soterrado, ao ponto do chão.
        const auto spot = fallen_ ? fallen_->top(bodyId(victim)) : std::nullopt;
        s.work = spot ? Grip{*spot,up} : Grip{state.actors[victim].feet+up*.35f,up};
    }
    s.armed = !s.carrying && clinic().canUseShotgun() && who_.can(Gear::Shotgun) && !s.work;
    s.marks = clinic().marks();
    if (const auto reload = items().reloading(); reload.left > 0.f) s.reload = 1.f-reload.left/reload.total;
    s.shots = items().strikes();
    const auto ahead = normal(view.forward);
    s.figure = figure(view.eye,ahead,s.figure).second;
    if (const auto* wild = habitat()) s.figure = wild->aim(view.eye,ahead,s.figure).distance;
    return s;
}

bool Case::at(const View& view, glm::vec3 point, float range) const {
    return lengthSquared(point-view.eye) <= range*range && visible(room_,view,view.eye,point);
}

int Case::nearbyResident(const View& view, float range, bool aliveOnly) const {
    int nearest = -1;
    float best = range*range;
    for (int i = 0; i < Parasite; ++i) {
        const auto& a = state.actors[i];
        if (aliveOnly && !a.alive) continue;
        const auto point = center(a,i);
        const auto distance = lengthSquared(view.eye-point);
        if (distance < best && a.visible &&
            visible(room_,view,view.eye,lying(i) ? a.feet+up*.25f : point)) {
            best = distance;
            nearest = i;
        }
    }
    return nearest;
}

int Case::casualtyAimed(const View& view) const {
    int nearest = -1;
    float best = 2.15f*2.15f;
    for (int i = 0; i < Parasite; ++i) {
        const auto& body = state.actors[i];
        const auto& care = consequences_.resident(i);
        // Vítimas: soterradas ou em estado crítico ainda não estabilizadas.
        if (!body.alive) continue;
        if (!care.buried && care.physical != Physical::Critical) continue;
        const auto point = body.feet+up*.75f;
        const auto distance = lengthSquared(body.feet+up*.55f-view.eye);
        if (distance < best && aiming(view,point,2.15f,aimCone) && (care.buried || at(view,point,2.15f))) {
            best = distance;
            nearest = i;
        }
    }
    return nearest;
}

bool Case::allowsInteraction(const Exploration& player) const {
    if (seated() || talking()) return false;
    const int index = player.target;
    return player.focused() || player.trigger >= 0 || player.evidence >= 0 || index < 0 ||
           index >= room_.doors || !player.locked(index);
}

void Case::arrive(Exploration& player) {
    systems_ = player.systems;
    player_ = &player;
    systems_->people->share(*this);
    items().witness([this](std::span<const Items::Pellet> pellets) { struck(pellets); });
    story().dress(*this);
    cameras().attach(state);
    // Numa casa habitada, a TV está ligada.
    gadgets().placed([&](const DevicePlacement& one, bool) {
        if (one.kind == venn::DeviceKind::Television) gadgets().setOn(one.id,true);
    });
    items().dress(*this);
    if (spec_.cab) systems_->house->sit({.kind = Target::Kind::Placed,.index = supportPoint()+1},cabEyes);
    aboard_ = seated();
    if (backDoor_ >= 0) // A da frente é da regra que recebe o jogador.
        if (const Target leaf = systems_->house->leaf(backDoor_)) systems_->house->lock(leaf,true);
}

bool Case::watching() const { return story().hurrying(); }

void Case::wake() {
    if (watching()) story().hurry(1,{},{});
}

Case::DoorVisit Case::visit() const {
    const Machine* rules = player_ ? player_->blueprintMachine() : nullptr;
    return DoorVisit(rules ? int(rules->shared("recepcao")) : 0);
}

bool Case::seated() const { return systems_ && systems_->house->seat(); }

bool Case::pointerOpen() const {
    return talking() || careOpen() || !page().empty() ||
           gadgets().pointerOpen() || cameras().monitorOpen();
}

bool Case::placingCamera() const {
    return !seated() && page() != "caderno" && !finished() &&
           items().wielded() == "camera";
}

bool Case::photoMode() const {
    return cameras().photoMode();
}

bool Case::monitorOpen() const {
    return cameras().monitorOpen();
}

bool Case::operating() const { return careOpen() || items().bagOpen() || gadgets().windowOpen() || cameras().monitorOpen(); }

bool Case::handsBusy() const { return gadgets().windowOpen() || cameras().monitorOpen() || talking() || story().notebook().editing(); }

bool Case::careOpen() const {
    return systems_ && std::ranges::any_of(systems_->domains,[](const Domain* one) { return one->shows("saude"); });
}

void Case::closeCare() {
    for (Domain* one : systems_->domains) if (one->shows("saude")) one->panel("saude",false);
}

// As horas que uma regra pulou passam também para os moradores.
void Case::skip(double gameSeconds) {
    const float before = state.elapsed;
    state.elapsed += float(gameSeconds)/clockScale;
    clockJumps_ += double(state.elapsed) - before;
    skipped_ += float(gameSeconds);
    if (spec_.venn()) consequences_.skip(float(gameSeconds));
}

// Teclas que `Case` guarda na fila: chegam às regras em `act`, depois de o jogador andar. As outras valem na hora.
bool Case::queues(SDL_Scancode key) {
    switch (key) {
    case SDL_SCANCODE_J: case SDL_SCANCODE_O: case SDL_SCANCODE_0:
    case SDL_SCANCODE_P: case SDL_SCANCODE_G:
    case SDL_SCANCODE_Y: case SDL_SCANCODE_B:
    case SDL_SCANCODE_H: case SDL_SCANCODE_Q: case SDL_SCANCODE_K:
    case SDL_SCANCODE_T: case SDL_SCANCODE_L:
    case SDL_SCANCODE_R: case SDL_SCANCODE_Z: case SDL_SCANCODE_E:
    case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: case SDL_SCANCODE_X:
    case SDL_SCANCODE_V: case SDL_SCANCODE_LEFTBRACKET: case SDL_SCANCODE_RIGHTBRACKET:
        return true;
    default:
        return false;
    }
}

bool Case::always(SDL_Scancode key) {
    return key == SDL_SCANCODE_F || key == SDL_SCANCODE_F2 || key == SDL_SCANCODE_F5 || key == SDL_SCANCODE_F7 || key == SDL_SCANCODE_F9;
}

bool Case::instant(SDL_Scancode key) {
    return key == SDL_SCANCODE_F || key == SDL_SCANCODE_TAB || key == SDL_SCANCODE_N || key == SDL_SCANCODE_M || key == SDL_SCANCODE_C || key == SDL_SCANCODE_F1 || key == SDL_SCANCODE_F6 ||
           key == SDL_SCANCODE_F5 || key == SDL_SCANCODE_F9 || key == SDL_SCANCODE_F7 || key == SDL_SCANCODE_I;
}

bool Case::blocks(SDL_Scancode key) const {
    if (key == SDL_SCANCODE_M) return talking() || careOpen() || items().bagOpen() || gadgets().windowOpen();
    if (key == SDL_SCANCODE_F7) return handsBusy();
    if (key == SDL_SCANCODE_C) return pointerOpen() || items().bagOpen() || seated();
    return talking() && !always(key);
}

void Case::key(SDL_Scancode key) {
    switch (key) {
    case SDL_SCANCODE_F2: tutorial_.key(key); return;
    default: break;
    }
    if (careOpen()) return;
    if (items().bagOpen()) return; // As teclas do mundo ficam paradas.
    if (gadgets().key(int(key))) return;
    if (gadgets().windowOpen()) return;
    if (cameras().monitorOpen()) return;
    if (!queues(key)) return;
    if (key == SDL_SCANCODE_E) holdingE_ = true;
    if (inputCount_ < inputs_.size()) inputs_[inputCount_++] = key;
}

void Case::release(SDL_Scancode scancode) {
    if (scancode == SDL_SCANCODE_E) holdingE_ = false;
}

bool Case::escape() {
    if (seated()) return false;
    // Uma coisa por toque: painel, inventário e, por fim, a ferramenta.
    if (gadgets().windowOpen()) { gadgets().closePanel(); return true; }
    if (items().bagOpen()) { items().closeBag(); return true; }
    if (!items().wielded().empty()) { unequip(); return true; }
    return false;
}

void Case::unequip() {
    items().unequip(); // A unidade continua na mão.
    showNotice();
}

void Case::addEvidence(Evidence evidence) {
    const int index = int(evidence);
    if (evidence == Evidence::Count) return;
    if (evidence_ & (1u << index)) return;
    evidence_ |= 1u << index;
    story().notebook().record(Notebook::Kind::Evidence, evidenceTitles[std::size_t(index)]);
}

void Case::speakLine(int actor, std::string_view text, float seconds, Evidence evidence) {
    state.speaking = actor;
    state.actors[actor].talk = 1.f;
    talkRemaining_ = seconds;
    subtitle_ = text;
    gadgets().recordEvent(Devices::CueKind::Voice, state.actors[actor].feet, .65f, speakers[actor]);
    addEvidence(evidence);
}

void Case::stopTalking() {
    if (state.speaking >= 0 || talkRemaining_ > 0.f) stopVoice_ = true;
    if (state.speaking >= 0 && state.speaking < ActorCount) state.actors[state.speaking].talk = 0.f;
    state.speaking = -1;
    talkRemaining_ = 0.f;
    subtitle_.clear();
}

Case::Evidence Case::evidenceNamed(std::string_view grants) {
    if (grants == "denial") return Evidence::Denial;
    if (grants == "appetite") return Evidence::Appetite;
    if (grants == "fever") return Evidence::Fever;
    if (grants == "television") return Evidence::Television;
    if (grants == "party") return Evidence::Party;
    if (grants == "work") return Evidence::Work;
    if (grants == "daren_recovered") return Evidence::DarenRecovered;
    return Evidence::Count;
}

bool Case::termsMatch(const nlohmann::json& terms) const {
    if (!terms.is_array() || terms.empty()) return true;
    const auto matches = [&](std::string_view text) {
        return std::ranges::any_of(terms, [&](const nlohmann::json& term) {
            return term.is_string() && text.find(term.get_ref<const std::string&>()) != text.npos;
        });
    };
    for (int i = 0; i < int(Evidence::Count); ++i) {
        if (!(evidence_ & (1u << i))) continue;
        if (matches(evidenceTitles[i]) || matches(evidenceNotes[i])) return true;
    }
    const auto sampleMatches = [&](const Sample& frame) {
        return matches(deviceNames[frame.kind]) ||
               (frame.actor >= 0 && frame.actor < ActorCount && matches(speakers[frame.actor]));
    };
    return std::ranges::any_of(samples_, sampleMatches) || std::ranges::any_of(album_, sampleMatches);
}

Case::Gate Case::topicGate(const nlohmann::json& when) const {
    if (when.is_object()) {
        if (when.value("requires_photo", false))
            return {"photo", !album_.empty(), "Guarde uma foto no álbum. [C]"};
        if (when.value("after_fall", false))
            return {"after", !state.actors[Parasite].alive && state.actors[Daren].alive,
                    "Disponível depois da morte da criatura, com o hospedeiro vivo."};
        if (when.contains("terms"))
            return {"terms", termsMatch(when["terms"]), "Registre uma prova com um destes termos"};
    }
    return {"section", true, ""};
}

Case::Gates Case::talkGates(int r) const {
    const auto& care = consequences_.resident(r);
    Gates gates;
    gates.add({"on-foot", !seated(), "Desembarque para entrevistar os moradores. [E]"});
    gates.add({"alive", state.actors[r].alive, "Sem sinais de vida."});
    gates.add({"conscious", !care.buried && care.physical != Physical::Critical,
               "Esse morador precisa de socorro, não de perguntas. Segure [E]."});
    gates.add({"silence", talkRemaining_ <= 0.f, "Aguarde a pessoa terminar de falar."});
    if (r == Daren)
        gates.add({"host", !consequences_.hostCritical(), "Daren mal responde. O estado crítico não é um óbito."});
    return gates;
}

TalkStart Case::talkOpened(std::string_view npcId) {
    const int r = resident(npcId);
    if (r < 0) return {};
    if (const auto gates = talkGates(r); const Gate* gate = gates.blocked())
        return {.blocked = gate->fix};
    stopTalking();
    if (interviews_[r] < 255) ++interviews_[r];
    inputCount_ = 0;
    const TalkResult spoken = (r == Mara || r == Daren) ? consequences_.talk(r) : TalkResult{};
    if (spoken.recordedWork) addEvidence(Evidence::Work);
    if (spoken.deliveredPayment && systems_)
        systems_->signals.push({.event = eventNamed("evento.recebido"), .out = {}, .filter = "pagar_agora", .about = {}});
    TalkStart out;
    if (!state.actors[Parasite].alive && state.actors[Daren].alive) out.section = "Depois";
    if (spoken.recordedWork) {
        out.opening = spoken.text;
        out.openingTitle = "A obra";
    }
    return out;
}

bool Case::topicAllowed(std::string_view npcId, const nlohmann::json& when) const {
    if (resident(npcId) < 0)
        return !when.is_object() || !when.value("requires_photo", false) || story().notebook().photoCount() > 0;
    return topicGate(when).met;
}

bool Case::talkSpoke(std::string_view npcId, std::string_view /*topicId*/, std::string_view title,
                     std::string_view text, std::string_view grants, float seconds) {
    const int r = resident(npcId);
    if (r < 0) return false;
    stopTalking();
    speakLine(r, text, seconds, evidenceNamed(grants));
    feedback_ = std::string(speakers[size_t(r)]) + " · " + std::string(title) + "\n" + std::string(text);
    feedbackHold_ = 6.f;
    return true;
}

void Case::talkSilence() { stopTalking(); }

void Case::talkClosed() {
    stopTalking();
    inputCount_ = 0;
}

bool Case::talkSpeaking(std::string_view npcId) const {
    return resident(npcId) >= 0 && talkRemaining_ > 0.f;
}

std::string_view Case::talkSpeech() const {
    return state.speaking >= 0 ? std::string_view(subtitle_) : std::string_view{};
}

bool Case::focusedOnHouse(const Exploration& player) const {
    return player.focused() || player.trigger >= 0 || player.evidence >= 0 ||
           (player.target >= 0 && player.target < room_.doors);
}

void Case::updatePrompt(const Exploration& player, const View& view) {
    prompt_.clear();
    const int occupant = consequences_.carrying() || !atPassengerDoor(view) ? -1 : shelteredResident();
    if (collapseGrace_ > 0.f) prompt_ = "Estrutura cedendo; recue do vão!";
    else if (seated()) prompt_ = systems_->screen->tip();
    else if (clinic().atHome() || clinic().buried()) prompt_ = systems_->screen->tip();
    else if (aid()) prompt_ = "Socorro em andamento; segure [E] e permaneça junto ao morador.";
    if (!prompt_.empty()) return;
    if (gadgets().windowOpen()) prompt_ = gadgets().prompt();
    // Terminado o contrato, a dica de receber cede à da casa.
    else if (!spec_.venn()) {
        if (!finished() || !focusedOnHouse(player)) prompt_ = systems_->screen->tip();
    } else {
        int victim = occupant >= 0 ? occupant : casualtyAimed(view);
        if (victim < 0 && !gadgets().carried(venn::DeviceKind::Amplifier).empty()) {
            prompt_ = "[E] Apoiar a caixa";
            return;
        }
        if (victim < 0) victim = nearbyResident(view,2.25f,false);
        prompt_ = consequences_.casePrompt(victim, clinic().bandages() > 0, clinic().antiseptic() > 0,
                                           consequences_.canCollectPayment() && at(view,money,2.15f));
        if (prompt_.empty()) prompt_ = systems_->screen->tip();
    }
}

bool Case::atPassengerDoor(const View& view) const {
    return spec_.cab && !seated() && glm::distance(xz(view.eye),xz(passengerStep)) < 2.15f &&
           aiming(view,passengerWindow,4.f,.64f);
}

int Case::shelteredResident() const {
    for (int i = 0; i < Parasite; ++i)
        if (consequences_.residentSheltered(i)) return i;
    return -1;
}

Case::Outcome Case::outcome() const {
    if (!finished()) return Outcome::Open;
    return Outcome(std::ranges::find(outcomeNames,story().result())-outcomeNames.begin()+1);
}

double Case::fact(std::string_view name) const {
    if (name == "vestigios") return double(spec_.traces.size());
    if (name != "a_receber" || !finished() || received() > 0) return 0;
    if (!spec_.venn()) return spec_.payout(state.damaged);
    const auto route = consequences_.paymentRoute();
    const bool valid = route == P06PaymentRoute::Mara || route == P06PaymentRoute::Reserve || route == P06PaymentRoute::Bank;
    return valid && !consequences_.baneDeath() ? spec_.payout(state.damaged) : 0;
}

int Case::received() const { return systems_ ? int(story().received()) : 0; }

bool Case::collected(std::size_t trace) const { return story().recorded(spec_.traces[trace].id); }

std::size_t Case::tracesCollected() const {
    std::size_t count = 0;
    for (std::size_t i = 0; i < spec_.traces.size(); ++i) count += collected(i);
    return count;
}

Case::Gates Case::actionGates(SDL_Scancode key) const {
    Gates gates;
    if (key != SDL_SCANCODE_E && key != SDL_SCANCODE_X && key != SDL_SCANCODE_V &&
        key != SDL_SCANCODE_LEFTBRACKET && key != SDL_SCANCODE_RIGHTBRACKET)
        gates.add({"on-foot", !seated(), "Desembarque para usar o equipamento ou abordar a família. [E]"});
    switch (key) {
    case SDL_SCANCODE_0:
        gates.add({"has-cargo", supplied() || spec_.deposit.has_value(), "Esta ocorrência não tem depósito de equipamento."});
        gates.add({"supplied", supplied(), "Retire o equipamento junto à caçamba. [J]"});
        break;
    case SDL_SCANCODE_P: {
        const auto equipped = items().wielded();
        gates.add({"equipped", equipped == "camera" || equipped == "sensor",
                   "Equipe uma câmera ou um sensor antes de instalar."});
        break;
    }
    default: break;
    }
    return gates;
}

void Case::act(Exploration& player, View& view, SDL_Scancode key) {
    feedbackHold_ = 6.f;
    if (const auto gates = actionGates(key); const Gate* gate = gates.blocked()) {
        feedback_ = gate->fix;
        return;
    }
    switch (key) {
    case SDL_SCANCODE_O: {
        if (!spec_.venn()) { player.request(PlayerActions::idOf(key,false),false); break; }
        struct Site { glm::vec3 point; Evidence evidence; };
        const auto& creature = state.actors[Parasite];
        const Site sites[]{
            {{1.84f,1.87f,-.60f},Evidence::Clock}, {pipe_,Evidence::Laundry}, {bed_,Evidence::Bed},
            {{-2.f,.97f,11.40f},Evidence::Meal}
        };
        if (player.target == weakBody_ && weakBody_ >= 0 && !structureFailed_) {
            weakWarned_ = true;
            feedback_ = "O apoio está trincado. Uma pancada pode provocar colapso; não fique no vão.";
            break;
        }
        Evidence observed = Evidence::Count;
        if (player.target >= 0 && player.target < room_.doors && !player.doors[player.target].open)
            observed = Evidence::Seal;
        const auto trace = creature.feet+up*.12f;
        glm::vec3 seenAt = trace;
        if (observed == Evidence::Count && creature.visible && aiming(view,trace,2.85f,.82f) &&
            at(view,trace,2.85f)) {
            if (!creature.alive) observed = Evidence::Body;
            else if (const float clock = daySecond(startSeconds+state.elapsed*clockScale);
                     state.expelled || clock >= 23*hour || clock < 6*hour) observed = Evidence::Trail;
        }
        for (const Site& site : sites) {
            if (observed != Evidence::Count) break;
            if (site.evidence == Evidence::Laundry && structureFailed_) continue;
            if (aiming(view,site.point,2.85f,.82f) && at(view,site.point,2.85f)) {
                observed = site.evidence;
                seenAt = site.point;
            }
        }
        if (observed != Evidence::Count) {
            if (observed == Evidence::Seal) {
                if (const auto grip = player.knob(player.target,view.eye)) player.used(Handling::Press,*grip,player.target);
            } else player.used(Handling::Take,player.contact(view,seenAt));
            addEvidence(observed);
            feedback_ = evidenceTitles[int(observed)];
            feedback_ += " · ";
            feedback_ += evidenceNotes[int(observed)];
        } else feedback_ = "Aproxime-se e mire no vestígio: relógio da sala, vasilha da cozinha, teto da lavanderia ou junto à cama do casal.";
        break;
    }
    case SDL_SCANCODE_E: {
        // O que está na mira tem prioridade; aparelho e item na mão só respondem sem alvo.
        if (focusedOnHouse(player)) break;
        // Receber vem antes do que há por perto.
        if (!spec_.venn() && finished() && !received()) { player.request(PlayerActions::idOf(key,false),false); break; }
        if (const int occupant = shelteredResident();
            occupant >= 0 && !consequences_.carrying() && atPassengerDoor(view)) {
            spareE_ = true;
            break;
        }
        const int casualty = casualtyAimed(view);
        const int person = nearbyResident(view,2.25f,false);
        const bool holdsBox = !gadgets().carried(venn::DeviceKind::Amplifier).empty();
        if (SDL_GetModState() & SDL_KMOD_SHIFT) {
            ask(player,key);
            break;
        }
        if (casualty >= 0) { // É da regra do socorro.
            spareE_ = true;
            break;
        }
        if (person >= 0 && !holdsBox) { // com a caixa nas mãos, E a apoia mesmo perto de alguém
            if (consequences_.residentSheltered(person)) {
                feedback_ = "Para retirar o ocupante, vá até a porta do passageiro da F-1000.";
                break;
            }
            if (!state.actors[person].alive) { consequences_.inspectBody(person); break; }
        }
        spareE_ = true;
        break;
    }
    // O martelo ainda não golpeia aqui: disparo, recarga e mira só passam com a espingarda na mão e as mãos livres.
    case SDL_SCANCODE_R:
    case SDL_SCANCODE_Z:
    case SDL_SCANCODE_RETURN:
    case SDL_SCANCODE_KP_ENTER: {
        const bool steadies = key == SDL_SCANCODE_Z, fires = !steadies && key != SDL_SCANCODE_R;
        if ((finished() && !steadies) || items().wielded() != "espingarda" || aid() || clinic().busy() ||
            (fires && !clinic().canUseShotgun())) break;
        player.request(PlayerActions::idOf(fires ? SDL_SCANCODE_RETURN : key,false),false);
        break;
    }
    default:
        ask(player,key);
        break;
    }
}

void Case::ask(Exploration& player, SDL_Scancode key) {
    const bool shift = (key == SDL_SCANCODE_E || key == SDL_SCANCODE_G) && SDL_GetModState() & SDL_KMOD_SHIFT;
    player.request(PlayerActions::idOf(key,shift),false);
}

float Case::hours() const { return daySecond(startSeconds+state.elapsed*clockScale)/3600.f; }

// O lugar de quem um sistema da cena aponta entre os registros: o elenco e, depois dele, as criaturas do manifesto. -1: ninguém deles.
int Case::slotOf(const Target& who) const {
    if (who.kind == Target::Kind::Creature && who.serial == 0) {
        const size_t count = creatureCount();
        if (who.index < count) return ActorCount+int(who.index);
        return who.index == count && vennCast() ? Parasite : -1;
    }
    return who.kind == Target::Kind::Npc ? resident(systems_->targets->saved(who)) : -1;
}

// O que os aparelhos postos registraram neste quadro.
void Case::sample(Audio& audio) {
    for (const auto& record : items().records()) {
        const int i = slotOf(record.who);
        const auto kind = std::ranges::find(watchers,record.item)-watchers.begin();
        if (i < 0 || kind == std::ssize(watchers)) continue;
        if (samples_.size() == maximumSamples) {
            samples_.erase(samples_.begin());
            sampleCursor_ = std::max(0,sampleCursor_-1);
        }
        const bool latest = samples_.empty() || sampleCursor_ == int(samples_.size())-1;
        samples_.push_back({uint8_t(kind),record.from,record.at,state.elapsed,i});
        if (latest) sampleCursor_ = int(samples_.size())-1;
        if (record.item == "armadilha") {
            if (i == Parasite) {
                trapHold_ = state.actors[i].feet;
                trapped_ = trapSeconds;
                state.actors[i].hurt = 1.f;
            }
            audio.effect(3,systems_->targets->at(record.who).value_or(record.at));
            feedback_ = "Uma armadilha disparou. A criatura está presa por alguns segundos.";
            feedbackHold_ = 6.f;
        }
    }
}

void Case::advanceSound(const Exploration& player, const View& view, Audio& audio, float dt) {
    state.feedback = 0.f;
    if (!spec_.venn()) return;
    // O blueprint da caixa já emite o ruído. Aqui só interessa a expulsão do parasita.
    gadgets().liveAmplifiers(speakers_);
    auto& bug = state.actors[Parasite];
    auto& host = state.actors[Daren];
    if (!speakers_.empty()) {
        loudest_ = speakers_.front();
        if (bug.alive && !consequences_.creatureBuried()) {
            const bool roaming = bug.visible || state.expelled;
            const bool inStructure = !roaming && lengthSquared(bug.feet-host.feet) > .5f*.5f;
            const auto hostEars = host.feet+up*.70f;
            const auto source = roaming || inStructure ? bug.feet+up*.19f : hostEars;
            const auto receivedSound = [&](glm::vec3 speaker, glm::vec3 point, bool embedded) {
                const float distance = glm::length(point-speaker);
                if (distance >= 8.f) return 0.f;
                const auto* zone = room_.zone(point);
                const bool exposed = visible(room_,view,speaker,point);
                const float path = exposed ? 1.f : (embedded || (zone && zone == room_.zone(speaker))) ? .80f : .16f;
                return path / (1.f+.16f*distance);
            };
            float peak = 0.f;
            for (const auto speaker : speakers_) {
                float volume = receivedSound(speaker,source,inStructure);
                if ((roaming || inStructure) && !state.expelled)
                    volume = std::max(volume,receivedSound(speaker,hostEars,false));
                if (volume > peak) { peak = volume; loudest_ = speaker; }
            }
            if (peak > .43f) state.feedback = peak;
            if (state.feedback > 0.f && !state.expelled && host.alive && (soundBeat_ += dt) >= 3.f) {
                // A caixa projeta a criatura para o lado livre, não para outro cômodo.
                auto start = roaming ? source : host.feet+up*.88f;
                if (inStructure) {
                    const glm::vec3 upper = pipeTop+up*.18f;
                    const glm::vec3 lower{pipe_.x,.18f,pipe_.z};
                    start = lengthSquared(source-upper) <= lengthSquared(source-lower) ? upper : lower;
                }
                const auto offset = start-loudest_;
                const auto dir = normal({offset.x,0.f,offset.z},normal({view.forward.x,0.f,view.forward.z}));
                const auto available = player.sweep(start,dir,2.05f).distance;
                const auto perch = start + dir*std::max(0.f,available-.32f);
                const auto floor = player.sweep(perch,-up,3.f);
                trapHold_ = perch - up*(floor.distance < 3.f ? std::max(0.f,floor.distance-.025f)
                                                             : std::max(0.f,perch.y-host.feet.y));
                bug.feet = start;
                bug.visible = true;
                bug.hurt = 1.f;
                bug.speed = 0.f;
                vulnerable_ = -flightTime; // Fase aérea; janela positiva só depois da queda.
                trapped_ = 0.f;
                state.expelled = true;
                wake();
                feedback_ = "Expulsão! Mire na criatura no chão. O nódulo fica exposto só por um instante.";
                feedbackHold_ = 6.f;
            }
        }
        audio.feedback(loudest_,1.f);
    } else audio.feedback({},0.f);
    if (!state.expelled && state.feedback <= 0.f) soundBeat_ = 0.f;
    // A do elenco anda por fases próprias, sem eventos de passo: um a cada passada, na cadência da velocidade.
    if (const auto& sheet = spec_.parasite; bug.alive && bug.visible && sheet && sheet->stride > 0.f && story().times() == 1) {
        const float beat = bug.speed/sheet->stride;
        if (std::floor(state.elapsed*beat) != std::floor((state.elapsed-dt)*beat))
            audio.tread(bug.feet,up,.12f*sheet->model.height,sheet->model.height);
    }

    // Uma vedação impede atravessar aquela fresta, não transforma a parede em barreira.
    if (bug.alive && bug.visible && trapped_ <= 0.f && vulnerable_ == 0.f) {
        const auto seals = player.systems->house->seals();
        for (int i = 0; i < room_.doors; ++i) {
            if (!seals[i] || !room_.collides(i)) continue;
            const auto& door = player.body(i);
            if (bug.feet.y < door.bottom-.15f || bug.feet.y > door.bottom+.34f) continue;
            const auto offset = xz(bug.feet)-door.center;
            const glm::vec2 side{-door.axis.y,door.axis.x};
            const auto axis = door.half.x > door.half.y ? door.axis : side;
            const auto across = door.half.x > door.half.y ? side : door.axis;
            const float depth = glm::dot(offset,across);
            if (std::abs(glm::dot(offset,axis)) < std::max(door.half.x,door.half.y) &&
                std::abs(depth) < std::min(door.half.x,door.half.y)+.21f) {
                const auto rebound = across*std::copysign(.35f-std::abs(depth),depth);
                bug.feet += glm::vec3(rebound.x,0.f,rebound.y);
                break;
            }
        }
    }
}

// O que um golpe faz com o elenco. As fichas recebem o tiro pelas regras da cena.
void Case::struck(std::span<const Items::Pellet> pellets) {
    std::array<float,ActorCount> highest;
    highest.fill(-1.f);
    bool nodule = false;
    bool wild = false;
    for (const auto& [who,from,way,metres,solid,part] : pellets) {
        const int slot = slotOf(who);
        if (slot < 0) continue;
        const auto at = from+way*metres;
        if (slot >= ActorCount) {
            wild = true;
            continue;
        }
        const auto& actor = state.actors[slot];
        if (highest[slot] < 0.f) blow(bodyId(slot),at,way,shotForce);
        highest[slot] = std::max(highest[slot],from.y+way.y*metres-actor.feet.y);
        if (slot == Parasite && !nodule && vulnerable_ > 0.f) {
            const auto aimAt = actor.feet+up*.28f;
            const float range = glm::dot(aimAt-from,way);
            nodule = range > 0.f && range < solid && lengthSquared(from+way*range-aimAt) <= .19f*.19f;
        }
    }
    auto& bug = state.actors[Parasite];
    if (highest[Parasite] >= 0.f && bug.alive) {
        if (++parasiteHits_ >= 2 || nodule) {
            bug.speed = 0;
            consequences_.creatureKilled(); // o espelho desliga o ator no estado do jogo
            feedback_ = "VIG-001 abatido. Confira a condição dos moradores.";
        }
    }
    bool wounded = false;
    for (int i = 0; i < Parasite; ++i) {
        auto& victim = state.actors[i];
        if (highest[i] < 0.f || !victim.alive) continue;
        victim.hurt = 1.f;
        consequences_.hit({victim.feet+up*highest[i], i, Cause::Shot, false}, state);
        wounded = true;
    }
    if (wounded)
        feedback_ = "Disparo atingiu um morador. Aproxime-se e segure [E] para socorrer.";
    if (wild || std::ranges::any_of(highest,[](float height) { return height >= 0.f; })) return;
    // Só o centro de uma carga sem contato com figuras causa dano estrutural.
    const auto& middle = pellets.front();
    if (!props(middle.who) || collapseGrace_ > 0) return;
    const auto point = middle.from+middle.way*middle.solid;
    collapsePoint_ = point+middle.way*.025f;
    collapseGrace_ = 2.4f;
    weakWarned_ = true;
    wake();
    wallImpacts.push_back({point,-middle.way,false,false});
}

bool Case::props(const Target& who) const {
    return weakBody_ >= 0 && !structureFailed_ && who.kind == Target::Kind::Placed && who.index == supportPoint();
}

glm::vec3 Case::giveWay(int force, float radius) {
    if (collapseGrace_ <= 0) collapsePoint_ = weakWall_; // Uma regra o derruba sem tiro nenhum.
    falling_ = Impact{collapsePoint_,uint32_t(force),uint32_t(std::lround(100*radius))};
    return collapsePoint_;
}

bool Case::structural(glm::vec3 contact) const {
    if (std::ranges::any_of(room_.slabs,[&](const NavSlab& slab) {
            return contact.y >= slab.bottom && contact.y <= slab.top && xz(contact) == glm::clamp(xz(contact),slab.low,slab.high);
        })) return true;
    bool wall = false;
    for (int i = room_.radiogram()+1; i < int(room_.bodies.size()) && !wall; ++i) {
        const auto& b = room_.bodies[i];
        wall = room_.collides(i) && b.top-b.bottom >= .65f && std::min(b.half.x,b.half.y) <= .30f && within(b,contact);
    }
    return wall && std::ranges::any_of(room_.zones,[&](const Zone& zone) {
        if (contact.y < zone.floor || contact.y >= zone.floor+3.f) return false;
        const auto offset = xz(contact)-glm::clamp(xz(contact),zone.low,zone.high);
        return glm::dot(offset,offset) <= .25f*.25f;
    });
}

void Case::ruptured(const Impact& impact) {
    wallImpacts.push_back({impact.point,impact.normal,true,false});
    (impact.creature ? state.breached : state.damaged) = true;
    consequences_.markSiteImpact();
    if (lengthSquared(impact.point-money) < 1.f)
        consequences_.applyDamageSource(kP06ReserveSite,impact.creature ? int(impact.destruction) : 4);
    if (!impact.creature) return; // O golpe do jogador já fez o som e o ruído dele.
    if (audio_) audio_->effect(2,impact.point);
    if (creatureCount()) systems_->sounds->noise({.kind = Target::Kind::Point,.point = impact.point},1.f);
    else state.noise = 1.f;
}

void Case::collapse(Audio& audio) {
    impacts.push_back(*std::exchange(falling_,std::nullopt));
    collapseGrace_ = 0;
    wallImpacts.push_back({collapsePoint_,glm::vec3(0.f),false,true});
    audio.effect(2,collapsePoint_);
    if (creatureCount()) systems_->sounds->noise({.kind = Target::Kind::Point,.point = collapsePoint_},1.f);
    else state.noise = 1.f;
    state.damaged = true;
    structureFailed_ = true;
    if (!clinic().buried()) { // Senão, fica o aviso da regra que o soterrou.
        feedback_ = "O apoio cedeu. Verifique se há alguém nos escombros; segure [E] para socorrer.";
        feedbackHold_ = 6.f;
    }
    std::vector<int> inside;
    constexpr float dustReach = 5.f; // Metros até onde o pó do desabamento cobre alguém.
    for (int i = 0; i < ActorCount; ++i) {
        auto& actor = state.actors[i];
        if (!actor.alive || !actor.visible) continue;
        const auto d = xz(actor.feet-collapsePoint_);
        if (glm::dot(d,d) > 2.2f*2.2f || std::abs(actor.feet.y-collapsePoint_.y) > 1.8f) {
            if (glm::dot(d,d) < dustReach*dustReach && std::abs(actor.feet.y-collapsePoint_.y) < 3.f)
                consequences_.dusted(i,.7f);
            continue;
        }
        if (i == Parasite) {
            consequences_.buryCreature(collapsePoint_); // a criatura fica sob os escombros
            continue;
        }
        actor.hurt = 1.f;
        actor.speed = 0;
        inside.push_back(i);
    }
    consequences_.collapseArea({}, inside, Cause::PlayerCollapse);
    // Quem foge do desabamento abre as portas neste mesmo quadro; a regra da evacuação as mantém abertas.
    House& house = *systems_->house;
    for (int i : {frontDoor_,backDoor_}) if (const Target leaf = i >= 0 && room_.collides(i) ? house.leaf(i) : Target{}) {
        house.lock(leaf,false);
        house.open(leaf,true);
    }
}

void Case::notice(std::string_view text, float seconds) {
    notice_ = text;
    noticeHold_ = seconds;
}

void Case::showNotice() {
    if (noticeHold_ <= 0.f) return;
    feedback_ = std::move(notice_);
    feedbackHold_ = std::exchange(noticeHold_,0.f);
}

void Case::advance(Exploration& player, View& view, Audio& audio, Incident& incident, float dt, const std::function<void()>& scene) {
    dt = std::clamp(dt,0.f,.1f);
    feedbackHold_ = std::max(0.f,feedbackHold_-dt);
    if (!page().empty()) { // Uma folha aberta fecha os painéis do caso.
        items().closeBag();
        closeCare();
        gadgets().closePanel();
        cameras().closeMonitor();
        inputCount_ = 0;
    } else if (items().bagOpen()) {
        closeCare(); // Um painel por vez: o que abriu por último fica.
        inputCount_ = 0;
    }
    state.difficulty = tutorial_.difficulty = Difficulty(story().difficulty());
    if (tutorial_.takeSkip()) {
        systems_->signals.push({.event = eventNamed("evento.recebido"), .out = {}, .filter = "pular_rota", .about = {}});
        player.hear();
        showNotice();
    }
    gadgets().setContext(seated(), page() == "caderno", careOpen() || page() == "guia" || page() == "relatorio");
    gadgets().setMains(view.mains);
    cameras().allowPreview(placingCamera());
    if (const auto asked = std::exchange(request_,Request::None); asked != Request::None) {
        const bool saving = asked == Request::Save;
        const auto ticket = std::exchange(ticket_,{});
        if (saving) { // O que já aconteceu entra no salvamento.
            if (falling_) {
                collapse(audio);
                incident.rebuild(impacts,false);
            }
            consumeHits(player);
        } else noticeHold_ = 0.f; // aviso de blueprint não atravessa uma sessão carregada
        const std::string problem = saving ? save(player,view,incident.rubble.get()) : load(player,view,incident);
        if (saving && problem.empty()) ++saveRevision_;
        if (!saving && problem.empty()) player.returned(view); // Quem pediu ficou na partida que saiu.
        else if (ticket.serial) {
            std::array<Value,2> out;
            out[saving].text = problem;
            player.resume(ticket,saving && !problem.empty(),std::span(out).first(saving ? 2 : 1));
        } else { // O menu lê daqui.
            feedback_ = problem.empty() ? "Sessão salva." : problem;
            feedbackHold_ = 5.f;
        }
        showNotice();
        if (!saving) {
            stopVoice_ = false;
            inputCount_ = 0;
            gadgets().closePanel();
            audio.feedback({},0.f);
            updatePrompt(player,view);
            return;
        }
    }
    if (stopVoice_) {
        audio.voice(-1, {}, nullptr, 0.f);
        stopVoice_ = false;
    }
    if (paused()) {
        showNotice(); // O inventário avisa com o jogo parado.
        audio.feedback({},0.f);
        return;
    }
    consumeHits(player);
    for (std::size_t i = 0; i < inputCount_; ++i) {
        act(player,view,inputs_[i]);
        player.hear();
    }
    inputCount_ = 0;
    if (std::exchange(aboard_,seated()) && !seated()) tutorial_.fieldEntered();
    showNotice(); // o aviso do blueprint vence as teclas deste quadro
    if (spareE_) {
        spareE_ = false;
        const std::string equipped(items().wielded());
        const auto bodies = room_.bodies.size();
        if (player.request(PlayerActions::idOf(SDL_SCANCODE_E,false),false)) {
            player.hear();
            if (room_.bodies.size() != bodies) { // Uma regra retirou escombro.
                incident.reroute();
                tutorial_.complete(Tutorial::Lesson::Rubble);
            }
        } else if (!toolHasFunction(equipped)) {
            feedback_ = std::string(items().title(equipped)) + ": ainda não funciona nesta versão.";
            feedbackHold_ = 6.f;
        }
        showNotice();
    }
    if (stopVoice_) {
        audio.voice(-1, {}, nullptr, 0.f);
        stopVoice_ = false;
    }
    gadgets().setMains(view.mains);
    if (aid() || clinic().busy()) wake();
    float passed = dt*float(story().times());
    if (const auto until = story().until()) {
        float left = float(*until)-daySecond(startSeconds+state.elapsed*clockScale);
        if (left <= 0.f) left += day;
        if (passed*clockScale >= left) {
            passed = left/clockScale;
            story().arrive();
        }
    }
    state.elapsed += passed;
    step_ = passed*clockScale+std::exchange(skipped_,0.f);
    clinic().setExternalBusy(handsBusy());
    scene();
    if (const Machine* rules = player.blueprintMachine()) state.evacuated = rules->shared("evacuando") != 0;
    showNotice(); // O de uma recarga que acabou, por exemplo.
    for (const auto& one : systems_->sounds->noises()) state.noise = std::max(state.noise,one.strength);
    state.noise = std::max(std::max(0.f,state.noise-1.4f*dt),.27f*player.effort);
    if (visit() == DoorVisit::Waiting) doorWait_ = doorSeconds;
    else if (doorWait_ > 0) doorWait_ -= dt;
    if (talkRemaining_ > 0) {
        talkRemaining_ = std::max(0.f,talkRemaining_-dt);
        if (talkRemaining_ <= 0.f || !state.actors[state.speaking].alive) {
            state.actors[state.speaking].talk = 0.f;
            state.speaking = -1;
            talkRemaining_ = 0.f;
            subtitle_.clear();
        }
    }
    auto& bug = state.actors[Parasite];
    if (bug.alive && vulnerable_ < 0.f) {
        const float previous = -vulnerable_;
        const float remaining = std::max(0.f,previous-dt);
        const auto arc = [](float r) { return 3.4f*r*(flightTime-r); };
        bug.feet = glm::mix(trapHold_,bug.feet-up*arc(previous),remaining/previous)+up*arc(remaining);
        vulnerable_ = remaining > 0.f ? -remaining : 1.2f;
    } else if (bug.alive && (trapped_ > 0.f || vulnerable_ > 0.f)) {
        trapped_ = std::max(0.f,trapped_-dt);
        vulnerable_ = std::max(0.f,vulnerable_-dt);
        bug.feet = trapHold_;
        bug.speed = 0.f;
        bug.hurt = trapped_ > 0.f || vulnerable_ > 0.f ? 1.f : .5f;
    } else if (bug.alive) bug.hurt = std::max(0.f,bug.hurt-dt*.60f);
    if (falling_) collapse(audio);
    if (spec_.venn()) feedConsequences(player, view);
    state.baneAway = !clinic().canBeAttacked(seated());
    if (spec_.venn()) consequences_.advance(state, room_, view, dt, passed*clockScale);
    if (consequences_.takeBurialEmerged()) {
        feedback_ = "A criatura escapou dos escombros; o colapso não confirmou o abate.";
        feedbackHold_ = 6.f;
    }
    if (consequences_.takeCreatureKill()) {
        feedback_ = "O vínculo cedeu com a morte do hospedeiro.";
        feedbackHold_ = 6.f;
    }
    audio.setEnclosed(seated() || clinic().buried());
    advanceSound(player,view,audio,dt);
    state.feedback = std::max(state.feedback, gadgets().feedback());
    if (state.feedback > 0.f)
        gadgets().recordEvent(Devices::CueKind::Microphone, loudest_, state.feedback, "Microfonia");
    gadgets().recordEvent(Devices::CueKind::Breath, view.eye,
        clinic().breathVolume(player.effort > 0.f, clinic().busy(),
                             clinic().atHome() || cameras().monitorOpen() || gadgets().windowOpen()),
        "Respiração");
    if (spec_.venn() && bug.alive) gadgets().recordEvent(Devices::CueKind::Parasite, bug.feet, bug.visible ? .8f : .55f, "Parasita");
    sample(audio);
    if (spec_.venn()) {
        consequences_.evaluateOutcome();
        // As regras do caso decidem o desfecho e o pagamento pelos eventos abaixo.
        if (!finished()) {
            const char* event = consequences_.resident(Daren).physical == Physical::Dead ? "hospedeiro_morto"
                              : consequences_.escaped() ? "escapou"
                              : consequences_.killed() ? "ameaca_eliminada" : nullptr;
            if (event) {
                systems_->signals.push({.event = eventNamed("evento.recebido"), .out = {}, .filter = event, .about = {}});
                player.hear();
                showNotice();
            }
        }
        bankRetry_ = std::max(0.f, bankRetry_ - dt);
        if (finished() && received() == 0 && consequences_.canDeliverPayment(P06PaymentRoute::Bank) && bankRetry_ <= 0.f) {
            bankRetry_ = 6.f;
            systems_->signals.push({.event = eventNamed("evento.recebido"), .out = {}, .filter = "pagar_agora", .about = {}});
            player.hear();
            showNotice();
        }
        if (received() > 0 && consequences_.paidPercent() == 0)
            consequences_.confirmPayment(consequences_.paymentRoute());
    }
    if (feedbackHold_ <= 0.f && !consequences_.notice().empty()) {
        feedback_ = consequences_.notice();
        feedbackHold_ = 4.f;
    }
    consequences_.clearNotice();
    tutorial_.observe(tutorialContext(player), passed);
    // O que as regras da saúde fizeram com Bane conta para as lições.
    const bool nursing = clinic().busy() && !clinic().buried(), down = clinic().life() <= 0.f;
    if (std::exchange(wasBuried_,clinic().buried()) && !clinic().buried()) tutorial_.complete(Tutorial::Lesson::SelfRescue);
    if (!std::exchange(wasNursing_,nursing) && nursing) tutorial_.complete(Tutorial::Lesson::Clinic);
    if (!std::exchange(wasDown_,down) && down) tutorial_.setPending(Tutorial::Lesson::Defeat, true);
    if (!std::exchange(wasAway_,clinic().atHome()) && clinic().atHome() && finished()) tutorial_.complete(Tutorial::Lesson::Departure);
    for (int i = 0; i < Parasite; ++i) {
        if (physicalWas_[i] == Physical::Critical && consequences_.physical(i) == Physical::Stabilized)
            tutorial_.complete(Tutorial::Lesson::Critical);
        if (std::exchange(physicalWas_[i],consequences_.physical(i)) == consequences_.physical(i)) continue;
        if (const Thing* who = castOf(i)) { // As regras ouvem pessoa.mudou.
            const auto now = *condition(who->id);
            const Target one{.kind = Target::Kind::Npc,.index = uint32_t(who-room_.things.data())};
            systems_->signals.push({.event = eventNamed("pessoa.mudou"),
                                    .out = {Value{.target = one},Value{.text = nameOf(now.condition)},Value{.text = nameOf(now.harm)}},.about = one});
        }
    }
    if (clinic().atHome()) {
        if (player.effort <= 0.f) tutorial_.completeAction(Tutorial::Action::HomeRest);
        if (careOpen()) tutorial_.completeAction(Tutorial::Action::HomeClinic);
        if (items().bagOpen()) tutorial_.completeAction(Tutorial::Action::HomeKit);
    }
    updatePrompt(player,view);
}
}
