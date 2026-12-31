#include "case.hpp"
#include "../gameplay/driving.hpp"
#include "../gameplay/devices.hpp"
#include "../blueprint/domains/criaturas.hpp"
#include "../audio/audio.hpp"
#include "../animation/avatar.hpp"
#include "../actors/creature.hpp"
#include "../gameplay/exploration.hpp"
#include "incident.hpp"
#include "pilot.hpp"
#include "../world/navigation.hpp"
#include "../world/weather_exposure.hpp"
#include "../blueprint/nodes/casa.hpp"
#include "../blueprint/nodes/som.hpp"
#include "../blueprint/nodes/tela.hpp"
#include "../gameplay/player_actions.hpp"
#include "../render/renderer.hpp"
#include "../gameplay/scene_targets.hpp"

#include <SDL3/SDL_keyboard.h>

#include <algorithm>
#include <cmath>
#include <string_view>
#include <vector>
namespace venn {

namespace {
constexpr float day = 86400.f;
constexpr glm::vec3 up{0, 1, 0};
constexpr float doorSeconds = 1.35f; // A espera do pronto `bater-e-ser-recebido`.
constexpr uint32_t firstPoint = 1u << 16; // Pontos do manifesto como alvos, longe dos itens que o jogador põe na cena.

float lengthSquared(glm::vec3 v) { return glm::dot(v,v); }
glm::vec3 normal(glm::vec3 v, glm::vec3 fallback = glm::vec3(0,0,1)) {
    const float squared = lengthSquared(v);
    return squared > 1e-8f ? v/std::sqrt(squared) : fallback;
}
float daySecond(float clock) { return std::fmod(clock,day); }
bool within(const Body& b, glm::vec3 point) {
    const glm::vec2 way = xz(point)-b.center;
    return point.y >= b.bottom && point.y <= b.top && std::abs(glm::dot(way,b.axis)) <= b.half.x &&
           std::abs(glm::dot(way,glm::vec2(-b.axis.y,b.axis.x))) <= b.half.y;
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

Case::Case(const Room& room, const OccurrenceSpec& spec, Playable who, std::span<const CastMember> cast)
    : state(cast), room_(room), spec_(spec),
      occurrenceId_(newOccurrenceId()),
      startSeconds(float(spec.clock)), agreedPayment(spec.payment),
      tailgate_(spec.deposit ? spec.deposit->position : glm::vec3{}),
      who_(std::move(who)) {
    if (cast.size() > size_t(castSlots)) throw std::logic_error("o save só tem lugar para " + std::to_string(castSlots) + " no elenco");
    for (std::size_t i = 0; i < spec_.watch.size(); ++i) watchIds_.push_back("vigilia-"+std::to_string(i+1));
    samples_.reserve(maximumSamples);
    for (std::size_t i = 0; i < spec_.traces.size(); ++i) {
        const auto& trace = spec_.traces[i];
        if (trace.group == decltype(trace.group){}) ++traceTotal_;
        else {
            hasTraceGroups_ = true;
            const auto end = spec_.traces.begin() + i;
            if (std::ranges::none_of(spec_.traces.begin(), end, [&](const auto& earlier) {
                    return earlier.group == trace.group;
                })) ++traceTotal_;
        }
        if (trace.washMinutes) traceRain_.push_back({i});
    }
    feedback_ = spec_.notice;
}

void Case::translate(glm::vec3 d) {
    tailgate_ += d;
    loudest_ += d;
    for (Sample& sample : samples_) sample.origin += d, sample.position += d;
    for (Sample& sample : album_) sample.origin += d, sample.position += d;
    for (Blow& blow : blows_) blow.impulse.point += d;
    for (Impact& impact : impacts) impact.point += d;
    for (WallImpact& wall : wallImpacts) wall.point += d;
    for (Actor& actor : state.actors) {
        actor.feet += d;
        if (actor.reach) actor.reach->point += d;
    }
    for (int i = 0; i < int(state.hitCount); ++i) state.hits[size_t(i)].at += d;
    spec_.eye += d;
    spec_.step += d;
    if (spec_.deposit) spec_.deposit->position += d;
    if (spec_.breaker) *spec_.breaker += d;
    for (glm::vec3& point : spec_.watch) point += d;
    for (OccurrenceTrace& trace : spec_.traces) trace.position += d;
    for (Habitat::Member& member : spec_.creatures) {
        member.who.position += d;
        for (Individual::Memory& seen : member.who.memory) seen.point += d;
        if (member.who.territory) member.who.territory->center += d;
    }
}

std::unique_ptr<Case> Case::open(const Room& room, const OccurrenceSpec& spec, Playable who) {
    if (!spec.hasCast()) return std::make_unique<Case>(room,spec,std::move(who));
    return caseContent->open(room,spec,std::move(who)); // OccurrenceSpec::load já conferiu o módulo.
}

std::unique_ptr<Pilot> Case::pilot(unsigned fps) const { return std::make_unique<Pilot>(fps); }

std::pair<int,float> Case::figure(glm::vec3 origin, glm::vec3 direction, float limit) const {
    std::pair nearest{-1,limit};
    for (int i = 0; i < int(state.members.size()); ++i) {
        const auto& actor = state.actors[i];
        const auto& member = state.members[i];
        if (!actor.visible) continue;
        const bool down = lying(i);
        const float half = down ? lyingReach*member.height : member.radius;
        const float height = down || !actor.alive ? lyingHeight*member.height : member.height;
        const auto hit = rayBox(origin,direction,actor.feet-glm::vec3(half,0.f,half),
                                actor.feet+glm::vec3(half,height,half),nearest.second);
        if (hit.distance < nearest.second) nearest = {i,hit.distance};
    }
    return nearest;
}

const Thing* Case::castOf(int resident) const {
    const auto found = std::ranges::find_if(room_.things,[&](const Thing& one) {
        return one.kind == Target::Kind::Npc && embodied(one.id,state.members[size_t(resident)]);
    });
    return found == room_.things.end() ? nullptr : &*found;
}

// Num mundo de várias casas, o mesmo sufixo existe em cada uma: o elenco é o da casa do manifesto.
bool Case::embodied(std::string_view id, const CastMember& member) const {
    if (!id.ends_with(member.npc)) return false;
    const auto house = id.find("/npc/");
    return spec_.house.empty() || house == std::string_view::npos || id.substr(0,house) == spec_.house;
}

// Os moradores para o sistema de pessoas, que não os encena.
int Case::resident(std::string_view id) const {
    for (int i = 0; i < int(state.members.size()); ++i) if (person(i) && embodied(id,state.members[i])) return i;
    return -1;
}

int Case::beast() const {
    const auto found = std::ranges::find_if(state.members,&CastMember::creature);
    return found == state.members.end() ? -1 : int(found-state.members.begin());
}

bool Case::handsFree() const {
    return !(handsBusy() || careOpen() || page() == "guia" || page() == "relatorio");
}

const People::Aid* Case::aid() const { return systems_ && systems_->people ? systems_->people->aid() : nullptr; }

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
    if (actor >= 0 && actor == beast()) return SceneTargets::Touch{{.kind = Target::Kind::Creature,.index = uint32_t(creatureCount())},metres};
    const Thing* const placed = actor < 0 ? nullptr : castOf(actor);
    if (!placed) return std::nullopt;
    return SceneTargets::Touch{{.kind = Target::Kind::Npc,.index = uint32_t(placed-room_.things.data())},metres};
}

uint32_t Case::castPoint() const { return firstPoint+2+uint32_t(spec_.traces.size()+spec_.watch.size()); }

void Case::beings(std::vector<Being>& out) const {
    if (spec_.breaker)
        out.push_back({.id = "disjuntor",.name = "Disjuntor",.kind = Target::Kind::Placed,.index = firstPoint,
                       .feet = *spec_.breaker-glm::vec3(0,.25f,0),.height = .5f,.radius = .2f,
                       .group = "disjuntor",.grip = *spec_.breaker});
    if (systems_) for (size_t i = 0; i < spec_.traces.size(); ++i) { // Registrado, o vestígio sai da cena.
        const auto& trace = spec_.traces[i];
        if (traceAvailable(i))
            out.push_back({.id = trace.id,.name = trace.title,.kind = Target::Kind::Placed,.index = firstPoint+1+uint32_t(i),
                           .feet = trace.position,.group = "vestigio",.note = trace.note,.reach = trace.reach});
    }
    if (spec_.deposit) {
        out.push_back({.id = "deposito",.name = "Depósito",.kind = Target::Kind::Placed,.index = firstPoint+1+uint32_t(spec_.traces.size()),
                       .feet = onVehicle(tailgate_),.group = Items::depot,.grip = depositGrip()});
    }
    for (std::size_t i = 0; i < spec_.watch.size(); ++i)
        out.push_back({.id = watchIds_[i],.name = "Ponto de vigília",.kind = Target::Kind::Placed,.index = firstPoint+2+uint32_t(spec_.traces.size()+i),
                       .feet = spec_.watch[i],.group = "vigilia"});
}

Stance Case::stance(const View& view) const {
    Stance s;
    const bool inTalk = talking();
    s.firstPerson = seated() || inTalk || photoMode() || monitorOpen() || clinic().buried();
    s.hidden = seated() || clinic().atHome();
    if (inTalk) {
        const int r = resident(story().talking());
        s.speaker = r >= 0 ? state.members[size_t(r)].id : std::string_view(story().talking());
    }
    s.tool = items().wielded();
    s.aiming = items().braced() && s.tool == "espingarda";
    s.placing = placingCamera();
    s.pointing = s.tool == "martelo";
    s.carrying = burdened();
    s.hurt = clinic().impairment().legs;
    s.tending = clinic().busy() && !clinic().buried();
    if (const int victim = aid() && aid()->held ? slotOf(aid()->who) : -1; person(victim)) {
        // Corpo caído: a mão vai ao alto do quadril; soterrado, ao ponto do chão.
        const auto spot = fallen_ ? fallen_->top(bodyId(victim)) : std::nullopt;
        s.work = spot ? Grip{*spot,up} : Grip{state.actors[victim].feet+up*.35f,up};
    }
    s.armed = s.tool == "espingarda" && !s.carrying && clinic().canUseShotgun() && who_.can(Gear::Shotgun) && !s.work;
    s.marks = clinic().marks();
    s.weapon = items().weaponGesture();
    s.shots = items().strikes();
    const auto ahead = normal(view.forward);
    s.figure = figure(view.eye,ahead,s.figure).second;
    if (const auto* wild = habitat()) s.figure = wild->aim(view.eye,ahead,s.figure).distance;
    return s;
}

bool Case::at(const View& view, glm::vec3 point, float range) const {
    return lengthSquared(point-view.eye) <= range*range && visible(room_,view,view.eye,point);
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
    aboard_ = seated();
}

bool Case::watching() const { return story().hurrying(); }

void Case::wake() {
    if (watching()) story().hurry(1,{},{});
}

Case::DoorVisit Case::visit() const {
    const Machine* rules = player_ ? player_->blueprintMachine() : nullptr;
    return DoorVisit(rules ? int(rules->shared("recepcao")) : 0);
}

bool Case::seated() const { return (car_ && car_->riding()) || (systems_ && systems_->house->seat()); }
glm::vec3 Case::onVehicle(glm::vec3 rest) const { return car_ ? car_->carried(rest) : rest; }
float Case::vehicleTurn() const { return car_ ? car_->yaw() : 0.f; }
bool Case::boardCab() {
    if (car_) car_->enter(false);
    return car_;
}
void Case::swing(VehiclePart::Kind door) {
    vehicle_.swing(door);
    if (car_) car_->swingDoor(door == VehiclePart::PassengerDoor);
}

bool Case::pointerOpen() const {
    return clockOpen_ || talking() || careOpen() || !page().empty() ||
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

void Case::skip(double gameSeconds) {
    const float before = state.elapsed;
    state.elapsed += float(gameSeconds)/clockScale;
    clockJumps_ += double(state.elapsed) - before;
    skipped_ += float(gameSeconds);
}

void Case::sampleRain(double total, bool align) {
    if (traceRain_.empty() || (!rainAligned_ && !align)) return;
    const bool restoring = !rainAligned_;
    rainAligned_ = true;
    const double delta = total - lastRain_.value_or(total);
    lastRain_ = total;
    if (delta <= 0.) return;
    for (TraceRain& row : traceRain_) {
        if (!traceAvailable(row.index)) continue;
        const auto& trace = spec_.traces[row.index];
        if (restoring ? row.exposedWhenSaved : weatherExposed(room_, trace.position))
            row.dose = std::min(*trace.washMinutes, row.dose + delta);
    }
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
    if (clockOpen_) return true;
    if (key == SDL_SCANCODE_M) return talking() || careOpen() || items().bagOpen() || gadgets().windowOpen();
    if (key == SDL_SCANCODE_F7) return handsBusy();
    if (key == SDL_SCANCODE_C) return pointerOpen() || items().bagOpen() || seated();
    return talking() && !always(key);
}

void Case::key(SDL_Scancode key) {
    if (key == SDL_SCANCODE_U && !operating() && !photoMode() && page().empty() && !talking()) {
        clockOpen_ = !clockOpen_;
        if (clockOpen_) {
            const double target = alarmAt_ ? alarmAt_ : startSeconds + seconds() + 3600;
            alarmMinute_ = int(target/60) % 1440;
        }
        return;
    }
    if (clockOpen_) {
        if (key == SDL_SCANCODE_ESCAPE) clockOpen_ = false;
        if (key != SDL_SCANCODE_X && key != SDL_SCANCODE_V &&
            key != SDL_SCANCODE_LEFTBRACKET && key != SDL_SCANCODE_RIGHTBRACKET) return;
    }
    switch (key) {
    case SDL_SCANCODE_F2: tutorial_.key(key); return;
    default: break;
    }
    if (careOpen()) return;
    if (items().bagOpen()) return; // As teclas do mundo ficam paradas.
    if (gadgets().key(int(key))) return;
    if (gadgets().windowOpen()) return;
    if (cameras().monitorOpen()) return;
    if ((key == SDL_SCANCODE_F5 || key == SDL_SCANCODE_F9) && player_ && !player_->ruled()) { store({},key == SDL_SCANCODE_F5); return; }
    if (!queues(key)) return;
    if (inputCount_ < inputs_.size()) inputs_[inputCount_++] = key;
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

bool Case::topicAllowed(std::string_view, const nlohmann::json& when) const {
    return !when.is_object() || !when.value("requires_photo", false) || story().notebook().photoCount() > 0;
}

void Case::talkClosed() { inputCount_ = 0; }

bool Case::focusedOnHouse(const Exploration& player) const {
    return player.focused() || player.trigger >= 0 || player.evidence >= 0 ||
           (player.target >= 0 && player.target < room_.doors);
}

void Case::updatePrompt(const Exploration& player, const View& view) {
    prompt_ = alarm();
    if (!prompt_.empty()) return;
    if (seated() || clinic().atHome() || clinic().buried()) prompt_ = systems_->screen->tip();
    else if (aid()) prompt_ = "Socorro em andamento; segure [E] e permaneça junto ao morador.";
    if (!prompt_.empty()) return;
    prompt_ = gadgets().windowOpen() ? gadgets().prompt() : invite(player,view);
    if (prompt_.empty() && car_ && !seated() && !car_->transitioning() && !gadgets().windowOpen() &&
        !player.usable() && (car_->nearDoor(false) || car_->nearDoor(true))) {
        const auto key = systems_->actions->key("cab");
        if (!key.empty()) prompt_ = "[" + key + "] Reembarcar";
    }
}

// Terminado o contrato, a dica de receber cede à da casa.
std::string Case::invite(const Exploration& player, const View&) const {
    return !finished() || !focusedOnHouse(player) ? std::string(systems_->screen->tip()) : std::string{};
}

Case::Outcome Case::outcome() const {
    if (!finished()) return Outcome::Open;
    return Outcome(std::ranges::find(outcomeNames,story().result())-outcomeNames.begin()+1);
}

double Case::fact(std::string_view name) const {
    if (name == "vestigios") return double(traceTotal_);
    if (name == "vestigios_pendentes") return hasTraceGroups_ ? double(traceTotal_ - tracesCollected()) : 0.;
    return name == "a_receber" && received() == 0 ? due() : 0;
}

int Case::due() const {
    return !finished() || outcome() == Outcome::Failure ? 0 : spec_.payout(state.damaged);
}

int Case::received() const { return systems_ ? int(story().received()) : 0; }

bool Case::collected(std::size_t trace) const { return story().recorded(spec_.traces[trace].id); }

bool Case::traceAvailable(std::size_t index) const {
    const auto& trace = spec_.traces[index];
    if (trace.group == decltype(trace.group){}) {
        if (collected(index)) return false;
    } else {
        for (std::size_t i = 0; i < spec_.traces.size(); ++i)
            if (spec_.traces[i].group == trace.group && collected(i)) return false;
    }
    if (!trace.washMinutes) return true;
    return std::ranges::find(traceRain_, index, &TraceRain::index)->dose < *trace.washMinutes;
}

bool Case::allowsRecord(std::string_view kind, std::string_view id) const {
    if (!hasTraceGroups_) return true;
    const auto trace = std::ranges::find(spec_.traces, id, &OccurrenceTrace::id);
    if (trace == spec_.traces.end() || trace->group == decltype(trace->group){}) return true;
    return kind == "prova" && traceAvailable(std::size_t(trace - spec_.traces.begin()));
}

std::size_t Case::tracesCollected() const {
    std::size_t count = 0;
    for (std::size_t i = 0; i < spec_.traces.size(); ++i) {
        if (!collected(i)) continue;
        const auto& trace = spec_.traces[i];
        bool counted = false;
        if (trace.group != decltype(trace.group){})
            for (std::size_t j = 0; j < i; ++j)
                if (spec_.traces[j].group == trace.group && collected(j)) { counted = true; break; }
        if (!counted) ++count;
    }
    return count;
}

std::vector<std::string> Case::evidence() const {
    std::vector<std::string> ids;
    for (std::size_t i = 0; i < spec_.traces.size(); ++i) if (collected(i)) ids.push_back(spec_.traces[i].id);
    return ids;
}

std::vector<Requirement> Case::successRequirements() {
    const auto found = tracesCollected(), total = traceTotal_;
    return {{"traces", found == total, total, found, "Colete os vestígios que faltam. [O]"}};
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
    if (use(player,view,key)) return;
    switch (key) {
    // O martelo ainda não golpeia aqui: disparo, recarga e mira só passam com a espingarda na mão e as mãos livres.
    case SDL_SCANCODE_R:
    case SDL_SCANCODE_Z:
    case SDL_SCANCODE_RETURN:
    case SDL_SCANCODE_KP_ENTER: {
        const bool steadies = key == SDL_SCANCODE_Z, fires = !steadies && key != SDL_SCANCODE_R;
        if ((finished() && !steadies) || aid() || clinic().busy() || burdened() ||
            (fires && !clinic().canUseShotgun())) break;
        if (items().wielded() != "espingarda") {
            if (!who_.can(Gear::Shotgun)) {
                feedback_ = "Este personagem não usa espingarda.";
                break;
            }
            if (!items().count("espingarda", Items::hand)) {
                feedback_ = spec_.deposit ? "Retire a espingarda na caçamba. [J]" : "Sem espingarda nesta ocorrência.";
                break;
            }
            if (!items().wielded().empty() && !steadies) {
                feedback_ = "Equipe a espingarda com [0] ou mire com o botão direito.";
                break;
            }
            if (!items().wield("espingarda")) break;
        }
        player.request(PlayerActions::idOf(fires ? SDL_SCANCODE_RETURN : key,false),false);
        break;
    }
    default:
        ask(player,key);
        break;
    }
}

bool Case::use(Exploration& player, View&, SDL_Scancode key) {
    if (key == SDL_SCANCODE_O) {
        player.request(PlayerActions::idOf(key,false),false);
        return true;
    }
    if (key != SDL_SCANCODE_E) return false;
    // O que está na mira tem prioridade; aparelho e item na mão só respondem sem alvo.
    if (focusedOnHouse(player)) return true;
    // Receber vem antes do que há por perto.
    if (finished() && !received()) player.request(PlayerActions::idOf(key,false),false);
    else if (SDL_GetModState() & SDL_KMOD_SHIFT) ask(player,key);
    else spareE_ = true;
    return true;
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
        if (who.index < count) return castSlots+int(who.index);
        return who.index == count ? beast() : -1;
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
            if (i < castSlots) trapped(i);
            audio.effect(3,systems_->targets->at(record.who).value_or(record.at));
            feedback_ = "Uma armadilha disparou. A criatura está presa por alguns segundos.";
            feedbackHold_ = 6.f;
        }
    }
}

void Case::live(Exploration&, const View&, Audio&, float, float) { state.feedback = 0.f; }

bool Case::structural(glm::vec3 contact) const {
    if (std::ranges::any_of(room_.slabs,[&](const NavSlab& slab) {
            return contact.y >= slab.bottom && contact.y <= slab.top && xz(contact) == glm::clamp(xz(contact),slab.low,slab.high);
        })) return true;
    bool wall = false;
    for (int i = room_.fixedBegin(); i < int(room_.bodies.size()) && !wall; ++i) {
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
    if (!impact.creature) return; // O golpe do jogador já fez o som e o ruído dele.
    if (audio_) audio_->effect(2,impact.point);
    if (creatureCount()) systems_->sounds->noise({.kind = Target::Kind::Point,.point = impact.point},1.f);
    else state.noise = 1.f;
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

void Case::finishLoad(Exploration& player, View& view, Audio& audio, const Ticket& ticket, const std::string& problem) {
    if (!problem.empty()) {
        if (ticket.serial) {
            std::array<Value,1> out;
            out[0].text = problem;
            player.resume(ticket,0,out);
            showNotice();
        } else {
            feedback_ = problem;
            feedbackHold_ = 5.f;
        }
        return;
    }
    noticeHold_ = 0.f;
    player.returned(view);
    if (!ticket.serial) {
        feedback_ = "Sessão carregada.";
        feedbackHold_ = 5.f;
    }
    showNotice(); // O aviso emitido ao voltar pertence a este quadro.
    stopVoice_ = false;
    inputCount_ = 0;
    gadgets().closePanel();
    audio.feedback({},0.f);
    updatePrompt(player,view);
}

void Case::finishSave(Exploration& player, const Ticket& ticket, const std::string& problem) {
    if (problem.empty()) ++saveRevision_;
    if (ticket.serial) {
        std::array<Value,2> out;
        out[1].text = problem;
        player.resume(ticket,!problem.empty(),out);
    } else {
        feedback_ = problem.empty() ? "Sessão salva." : problem;
        feedbackHold_ = 5.f;
    }
    showNotice();
}

void Case::advance(Exploration& player, View& view, Audio& audio, Incident& incident, float dt, const std::function<void()>& scene) {
    dt = std::clamp(dt,0.f,.1f);
    feedbackHold_ = std::max(0.f,feedbackHold_-dt);
    if (!page().empty()) { // Uma folha aberta fecha os painéis do caso.
        clockOpen_ = false;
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
    if (!journey_ && request_ == Request::Save) {
        const auto ticket = *takeSave();
        flush(player,audio,incident);
        finishSave(player,ticket,save(player,view,incident.rubble().get()));
    }
    if (stopVoice_) {
        audio.voice(-1, {}, nullptr, 0.f);
        stopVoice_ = false;
    }
    // O inventário pausa a física, mas não a animação de acesso ao estoque.
    if (!car_) vehicle_.advance(room_.vehicle,items().bagOpen() && items().atDepot(),dt,view);
    else if (items().bagOpen() && items().atDepot()) car_->advanceTailgate(dt,true);
    if (paused()) {
        showNotice(); // O inventário avisa com o jogo parado.
        audio.feedback({},0.f);
        return;
    }
    listen(player);
    for (std::size_t i = 0; i < inputCount_; ++i) {
        act(player,view,inputs_[i]);
        player.hear();
    }
    inputCount_ = 0;
    if (std::exchange(aboard_,seated()) != seated()) {
        vehicle_.swing(VehiclePart::DriverDoor);
        if (!seated()) tutorial_.fieldEntered();
    }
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
    const double toAlarm = alarmAt_ - (startSeconds + seconds());
    const bool alarmDue = alarmAt_ && toAlarm <= passed * clockScale;
    if (alarmDue) passed = float(std::max(0.,toAlarm) / clockScale);
    const float alarmStep = passed;
    if (const auto until = story().until()) {
        float left = float(*until)-daySecond(startSeconds+state.elapsed*clockScale);
        if (left <= 0.f) left += day;
        if (passed*clockScale >= left) {
            passed = left/clockScale;
            story().arrive();
        }
    }
    state.elapsed += passed;
    if (alarmDue && passed == alarmStep) {
        alarmAt_ = 0;
        wake();
        audio.ui("alarm_clock",.65f);
        feedback_ = "Despertador · horário atingido";
        feedbackHold_ = 5.f;
    }
    step_ = passed*clockScale+std::exchange(skipped_,0.f);
    clinic().setExternalBusy(handsBusy());
    scene();
    if (const Machine* rules = player.blueprintMachine()) state.evacuated = rules->shared("evacuando") != 0;
    showNotice(); // O de uma recarga que acabou, por exemplo.
    for (const auto& one : systems_->sounds->noises()) state.noise = std::max(state.noise,one.strength);
    state.noise = std::max(std::max(0.f,state.noise-1.4f*dt),.27f*player.effort);
    if (visit() == DoorVisit::Waiting) doorWait_ = doorSeconds;
    else if (doorWait_ > 0) doorWait_ -= dt;
    state.baneAway = !clinic().canBeAttacked(seated());
    live(player,view,audio,dt,passed);
    audio.setEnclosed(seated() || clinic().buried());
    state.feedback = std::max(state.feedback, gadgets().feedback());
    if (state.feedback > 0.f)
        gadgets().recordEvent(Devices::CueKind::Microphone, loudest_, state.feedback, "Microfonia");
    gadgets().recordEvent(Devices::CueKind::Breath, view.eye,
        clinic().breathVolume(player.effort > 0.f, clinic().busy(),
                             clinic().atHome() || cameras().monitorOpen() || gadgets().windowOpen()),
        "Respiração");
    if (const int threat = beast(); threat >= 0 && state.actors[size_t(threat)].alive) {
        const auto& actor = state.actors[size_t(threat)];
        gadgets().recordEvent(Devices::CueKind::Creature, actor.feet, actor.visible ? .8f : .55f, state.members[size_t(threat)].name);
    }
    sample(audio);
    judge(player,dt);
    tutorial_.observe(tutorialContext(player), passed);
    // O que as regras da saúde fizeram com Bane conta para as lições.
    const bool nursing = clinic().busy() && !clinic().buried(), down = clinic().life() <= 0.f;
    if (std::exchange(wasBuried_,clinic().buried()) && !clinic().buried()) tutorial_.complete(Tutorial::Lesson::SelfRescue);
    if (!std::exchange(wasNursing_,nursing) && nursing) tutorial_.complete(Tutorial::Lesson::Clinic);
    if (!std::exchange(wasDown_,down) && down) tutorial_.setPending(Tutorial::Lesson::Defeat, true);
    if (!std::exchange(wasAway_,clinic().atHome()) && clinic().atHome() && finished()) tutorial_.complete(Tutorial::Lesson::Departure);
    teach();
    if (clinic().atHome()) {
        if (player.effort <= 0.f) tutorial_.completeAction(Tutorial::Action::HomeRest);
        if (careOpen()) tutorial_.completeAction(Tutorial::Action::HomeClinic);
        if (items().bagOpen()) tutorial_.completeAction(Tutorial::Action::HomeKit);
    }
    updatePrompt(player,view);
}
}
