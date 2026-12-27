#include "case.hpp"
#include "devices.hpp"
#include "audio.hpp"
#include "avatar.hpp"
#include "behavior.hpp"
#include "creature.hpp"
#include "dialogue.hpp"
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
namespace dialogue {
#include "dialogue.inc"
}

namespace {
constexpr float day = 86400.f;
constexpr float hour = 3600.f;
constexpr float flightTime = .42f;
constexpr float speeds[]{1.f, 12.f, 60.f, 240.f};
constexpr glm::vec3 up{0, 1, 0};
constexpr float heights[]{1.62f, 1.76f, 1.63f, 1.23f, .43f};
constexpr float lyingReach = .3f, lyingHeight = .28f; // Meia-largura e altura de um corpo caído, em alturas dele.
constexpr float shotForce = 70.f;     // N·s de uma carga em quem ela derruba.
constexpr float actorRadius[]{.28f, .31f, .26f, .24f, .33f};
constexpr float trapSeconds = 4.8f;
constexpr float shellHarm = 1.f; // Vida que uma carga inteira tira de uma criatura do manifesto.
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
    : creatures(spec.creatures), room_(room), spec_(spec),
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
        inCab_ = spec_.cab;
    }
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

std::optional<SceneTargets::Touch> Case::touch(glm::vec3 from, glm::vec3 way, float reach) const {
    const auto [actor,metres] = figure(from,way,reach);
    if (const auto wild = creatures.aim(from,way,metres); wild.creature >= 0)
        return SceneTargets::Touch{{.kind = Target::Kind::Creature,.index = uint32_t(wild.creature)},wild.distance,wild.part};
    if (actor == Parasite) return SceneTargets::Touch{{.kind = Target::Kind::Creature,.index = uint32_t(creatures.size())},metres};
    const Thing* const placed = actor < 0 ? nullptr : castOf(actor);
    if (!placed) return std::nullopt;
    return SceneTargets::Touch{{.kind = Target::Kind::Npc,.index = uint32_t(placed-room_.things.data())},metres};
}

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
    using Kind = Target::Kind;
    if (vennCast()) for (int i = 0; i < ActorCount; ++i) {
        const auto& actor = state.actors[i];
        const float height = (lying(i) || !actor.alive ? lyingHeight : 1.f)*heights[i];
        Being one{.id = bodyId(i),.name = speakers[size_t(i)],.kind = Kind::Creature,.index = uint32_t(creatures.size()),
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
    for (const auto& victim : victims_) if (victim.wound >= 1) {
        const Thing& placed = *room_.thing(victim.id);
        out.push_back({.id = placed.id,.name = placed.name,.kind = Kind::Npc,.feet = victim.body.feet,.yaw = victim.body.yaw,
                       .height = lyingHeight*(placed.box->top-placed.box->bottom),.radius = placed.box->half.x});
    }
    for (size_t i = 0; i < creatures.size(); ++i) {
        const auto& c = creatures.creature(i);
        const glm::vec3 front = c.orientation()*glm::vec3(0,0,1);
        const auto& model = c.species().model;
        out.push_back({.id = creatures.id(i),.name = c.species().name,.kind = Kind::Creature,.index = uint32_t(i),.feet = c.feet(),
                       .yaw = std::atan2(front.x,front.z),.height = model.height,.radius = model.radius,.visible = c.manifested(),.alive = c.alive(),
                       .trappable = !c.species().bodiless});
    }
}

Stance Case::stance(const View& view) const {
    Stance s;
    s.firstPerson = inCab_ || interview_ || photoMode() || monitorOpen() || clinic_.buried();
    s.hidden = inCab_ || clinic_.atHome();
    if (interview_) s.speaker = residentIds[interviewResident_];
    s.tool = items().wielded();
    s.aiming = items().braced() && s.tool == "espingarda";
    s.placing = placingCamera();
    s.pointing = s.tool == "martelo";
    s.carrying = consequences_.carrying();
    s.hurt = clinic_.impairment().legs;
    s.tending = clinic_.busy() && !clinic_.buried();
    const int victim = consequences_.fieldVictim();
    if (holdingE_ && consequences_.caseBusy() && victim >= 0) {
        // Corpo caído: a mão vai ao alto do quadril; soterrado, ao ponto do chão.
        const auto spot = fallen_ ? fallen_->top(bodyId(victim)) : std::nullopt;
        s.work = spot ? Grip{*spot,up} : Grip{state.actors[victim].feet+up*.35f,up};
    }
    s.armed = !s.carrying && clinic_.canUseShotgun() && who_.can(Gear::Shotgun) && !s.work;
    s.marks = clinic_.marks();
    if (const auto reload = items().reloading(); reload.left > 0.f) s.reload = 1.f-reload.left/reload.total;
    s.shots = items().strikes();
    const auto ahead = normal(view.forward);
    s.figure = creatures.aim(view.eye,ahead,figure(view.eye,ahead,s.figure).second).distance;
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
    if (inCab_ || interview_) return false;
    const int index = player.target;
    return player.focused() || player.trigger >= 0 || player.evidence >= 0 || index < 0 ||
           index >= room_.doors || !player.locked(index);
}

void Case::arrive(Exploration& player) {
    systems_ = player.systems;
    systems_->health = &clinic_;
    items().witness([this](std::span<const Items::Pellet> pellets) { struck(pellets); });
    story().dress(*this);
    cameras().attach(state);
    // Numa casa habitada, a TV está ligada.
    gadgets().placed([&](const DevicePlacement& one, bool) {
        if (one.kind == venn::DeviceKind::Television) gadgets().setOn(one.id,true);
    });
    items().dress(*this);
    for (int i : {frontDoor_,backDoor_}) if (i >= 0) bolt(player,i,true);
}

void Case::bolt(Exploration& player, int door, bool shut) {
    House& house = *player.systems->house;
    if (const Target leaf = house.leaf(door)) house.lock(leaf,shut);
}

bool Case::pointerOpen() const {
    return interview_ || clinicOpen_ || !page().empty() ||
           gadgets().pointerOpen() || cameras().monitorOpen();
}

bool Case::placingCamera() const {
    return !inCab_ && page() != "caderno" && !finished() &&
           items().wielded() == "camera";
}

bool Case::photoMode() const {
    return cameras().photoMode();
}

bool Case::monitorOpen() const {
    return cameras().monitorOpen();
}

bool Case::operating() const { return items().bagOpen() || gadgets().windowOpen() || cameras().monitorOpen(); }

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
           key == SDL_SCANCODE_F5 || key == SDL_SCANCODE_F9;
}

bool Case::blocks(SDL_Scancode key) const {
    if (key == SDL_SCANCODE_M) return interview_ || clinicOpen_ || items().bagOpen() || gadgets().windowOpen();
    if (key == SDL_SCANCODE_C) return pointerOpen() || items().bagOpen() || inCab_;
    return interview_ && !always(key);
}

void Case::key(SDL_Scancode key) {
    if (interview_) {
        const int resident = interviewResident_;
        const int section = interviewSection_;
        switch (key) {
        case SDL_SCANCODE_ESCAPE:
        case SDL_SCANCODE_E:
        case SDL_SCANCODE_I:
            closeInterview();
            return;
        case SDL_SCANCODE_LEFT:
        case SDL_SCANCODE_RIGHT: {
            const int count = interviewSectionCount(resident);
            if (count > 1)
                selectInterviewSection((section + (key == SDL_SCANCODE_LEFT ? count - 1 : 1)) % count);
            return;
        }
        case SDL_SCANCODE_UP:
        case SDL_SCANCODE_DOWN: {
            const int count = interviewTopicCount(resident, section);
            if (count > 0) {
                const int focus = std::clamp(interviewFocus_, 0, count - 1);
                interviewFocus_ = (focus + (key == SDL_SCANCODE_UP ? count - 1 : 1)) % count;
            }
            return;
        }
        case SDL_SCANCODE_RETURN:
        case SDL_SCANCODE_KP_ENTER: {
            const int count = interviewTopicCount(resident, section);
            if (count > 0) {
                const int focus = std::clamp(interviewFocus_, 0, count - 1);
                if (const auto* topic = interviewTopicAt(resident, section, focus); topic && topic->line) {
                    interviewFocus_ = focus;
                    sayLine(*topic->line, topic->title);
                }
            }
            return;
        }
        case SDL_SCANCODE_1: case SDL_SCANCODE_2: case SDL_SCANCODE_3:
        case SDL_SCANCODE_4: case SDL_SCANCODE_5: case SDL_SCANCODE_6:
        case SDL_SCANCODE_7: case SDL_SCANCODE_8: case SDL_SCANCODE_9: {
            const int index = int(key - SDL_SCANCODE_1);
            if (const auto* topic = interviewTopicAt(resident, section, index); topic && topic->line) {
                interviewFocus_ = index;
                sayLine(*topic->line, topic->title);
            }
            return;
        }
        default:
            return;
        }
    }
    switch (key) {
    case SDL_SCANCODE_F2: tutorial_.key(key); return;
    case SDL_SCANCODE_I:
        // Clínica em campo: diagnóstico, procedimentos e reposição de estoque.
        clinicOpen_ = !clinicOpen_;
        items().closeBag();
        inputCount_ = 0;
        return;
    case SDL_SCANCODE_F7:
        if (clinic_.atHome()) clinic_.returnProperty();
        else if (clinic_.leaveProperty(finished()) && finished()) tutorial_.complete(Tutorial::Lesson::Departure);
        if (!clinic_.notice().empty()) feedbackHold_ = 0.f; // a resposta à tecla substitui a legenda na tela
        return;
    default: break;
    }
    if (clinicOpen_) { clinic_.key(key); return; }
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
    if (inCab_) return false;
    // Uma coisa por toque: clínica, guia e relatório; depois painel, inventário, caderno,
    // monitor e foto; por fim a ferramenta.
    if (clinicOpen_) { clinicOpen_ = false; clinic_.interrupt(); return true; }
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

void Case::talk(const dialogue::Line& line, Evidence evidence) {
    state.speaking = line.actor;
    state.actors[line.actor].talk = 1.f;
    talkRemaining_ = line.seconds;
    subtitle_ = line.text;
    gadgets().recordEvent(Devices::CueKind::Voice, state.actors[line.actor].feet, .65f, speakers[line.actor]);
    addEvidence(evidence);
}

void Case::stopTalking() {
    if (state.speaking >= 0 || talkRemaining_ > 0.f) stopVoice_ = true;
    if (state.speaking >= 0 && state.speaking < ActorCount) state.actors[state.speaking].talk = 0.f;
    state.speaking = -1;
    talkRemaining_ = 0.f;
    subtitle_.clear();
}

Case::Evidence Case::interviewEvidence(const dialogue::Line& line) const {
    const dialogue::Line* line_ = &line;
    if (line_ == &dialogue::maraReport || line_ == &dialogue::maraIntruder) return Evidence::Denial;
    if (line_ == &dialogue::maraAppetite) return Evidence::Appetite;
    if (line_ == &dialogue::maraFever) return Evidence::Fever;
    if (line_ == &dialogue::niloTelevision) return Evidence::Television;
    if (line_ == &dialogue::liaParty) return Evidence::Party;
    if (line_ == &dialogue::darenRecovered) return Evidence::DarenRecovered;
    if (line_ == &dialogue::maraWork || line_ == &dialogue::darenWork) return Evidence::Work;
    return Evidence::Count;
}

bool Case::interviewAfterUnlocked() const {
    return !state.actors[Parasite].alive && state.actors[Daren].alive;
}

bool Case::interviewHasSection(int resident, const char* section) const {
    if (!section) return false;
    for (const auto& topic : dialogue::topics) {
        if (!topic.line || int(topic.line->actor) != resident) continue;
        if (topic.section && std::string_view(topic.section) == section) return true;
    }
    return false;
}

int Case::interviewSectionCount(int resident) const {
    const int base = int(Section::After); // Relato até Foto.
    return interviewAfterUnlocked() &&
                   interviewHasSection(resident, interviewSectionName(int(Section::After)))
               ? int(Section::Count) : base;
}

const char* Case::interviewSectionName(int section) {
    return section >= 0 && section < int(sectionNames.size()) ? sectionNames[std::size_t(section)] : "";
}

std::span<const char* const> Case::interviewTerms(std::string_view title) {
    // Tabela tópico->termos copiada de Unity OccurrenceCastAuthoring.evidenceTopics.
    struct Rule { const char* topic; std::array<const char*, 4> terms; std::size_t count; };
    static constexpr Rule rules[] = {
        {"entradas", {"fechadura", "peitoril", "sola"}, 3},
        {"janta", {"Vasilha"}, 1},
        {"horário", {"Relógio", "Caderno", "Despertador"}, 3},
        {"cano", {"Cano", "tubulação", "Teto"}, 3},
        {"som", {"TV", "Amplificador", "Bilhete", "Anotação"}, 4},
        {"obra", {"obra", "Obra"}, 2},
        {"resíduo", {"Rodapé", "Piso"}, 2},
        {"membranas", {"Membranas"}, 1},
    };
    for (const auto& rule : rules)
        if (title == rule.topic) return {rule.terms.data(),rule.count};
    return {};
}

bool Case::interviewTermsMatch(const char* title) const {
    const auto terms = interviewTerms(title ? title : "");
    const auto matches = [&](std::string_view text) {
        return std::ranges::any_of(terms,[&](const char* term) { return text.find(term) != text.npos; });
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

const dialogue::Topic* Case::topic(std::string_view id) {
    const auto found = std::ranges::find_if(dialogue::topics,[&](const auto& t) { return t.line && id == t.id; });
    return found == std::ranges::end(dialogue::topics) ? nullptr : &*found;
}

Case::Gate Case::topicGate(const dialogue::Topic& topic) const {
    const std::string_view section(topic.section ? topic.section : "");
    if (section == interviewSectionName(int(Section::Photo)))
        return {"photo", !album_.empty(), "Guarde uma foto no álbum. [C]"};
    if (section == interviewSectionName(int(Section::After)))
        return {"after", interviewAfterUnlocked(), "Disponível depois da morte da criatura, com o hospedeiro vivo."};
    if (section == interviewSectionName(int(Section::Evidence)))
        return {"terms", interviewTermsMatch(topic.title), "Registre uma prova com um destes termos"};
    return {"section", true, ""};
}

bool Case::interviewTopicVisible(int resident, const dialogue::Topic& topic) const {
    if (!topic.line || int(topic.line->actor) != resident) return false;
    return topicGate(topic).met;
}

int Case::interviewTopicCount(int resident, int section) const {
    const char* name = interviewSectionName(section);
    if (!*name) return 0;
    int count = 0;
    for (const auto& topic : dialogue::topics) {
        if (!topic.section || std::string_view(topic.section) != name) continue;
        if (interviewTopicVisible(resident, topic)) ++count;
    }
    return count;
}

const dialogue::Topic* Case::interviewTopicAt(int resident, int section, int index) const {
    const char* name = interviewSectionName(section);
    if (!*name || index < 0) return nullptr;
    int seen = 0;
    for (const auto& topic : dialogue::topics) {
        if (!topic.section || std::string_view(topic.section) != name) continue;
        if (!interviewTopicVisible(resident, topic)) continue;
        if (seen++ == index) return &topic;
    }
    return nullptr;
}

void Case::sayLine(const dialogue::Line& line, const char* title) {
    stopTalking();
    talk(line, interviewEvidence(line));
    interviewAnswer_ = line.text ? line.text : "";
    const char* speaker = line.actor >= 0 && line.actor < ActorCount ? speakers[line.actor] : "";
    feedback_ = std::string(speaker) + " · " + (title ? title : "") + "\n" + interviewAnswer_;
    feedbackHold_ = 6.f;
}

void Case::selectInterviewSection(int section) {
    if (section < 0 || section >= int(Section::Count)) return;
    if (section == int(interviewSection_)) return;
    stopTalking();
    interviewAnswer_.clear();
    interviewSection_ = uint8_t(section);
    interviewFocus_ = interviewTopicCount(interviewResident_, section) > 0 ? 0 : -1;
}

void Case::closeInterview() {
    stopTalking();
    interview_ = false;
    interviewResident_ = 0;
    interviewSection_ = 0;
    interviewFocus_ = -1;
    interviewAnswer_.clear();
    inputCount_ = 0;
}

Case::Gates Case::interviewGates(int resident) const {
    const auto& care = consequences_.resident(resident);
    Gates gates;
    gates.add({"on-foot", !inCab_, "Desembarque para entrevistar os moradores. [E]"});
    gates.add({"alive", state.actors[resident].alive, "Sem sinais de vida."});
    gates.add({"conscious", !care.buried && care.physical != Physical::Critical,
               "Esse morador precisa de socorro, não de perguntas. Segure [E]."});
    gates.add({"silence", talkRemaining_ <= 0.f, "Aguarde a pessoa terminar de falar."});
    if (resident == Daren)
        gates.add({"host", !consequences_.hostCritical(), "Daren mal responde. O estado crítico não é um óbito."});
    return gates;
}

bool Case::openInterview(int resident) {
    feedbackHold_ = 6.f;
    if (resident < 0 || resident >= Parasite) return false;
    if (const auto gates = interviewGates(resident); const Gate* gate = gates.blocked()) {
        feedback_ = gate->fix;
        return false;
    }
    stopTalking();
    interview_ = true;
    interviewResident_ = uint8_t(resident);
    if (interviews_[resident] < 255) ++interviews_[resident];
    interviewAnswer_.clear();
    inputCount_ = 0;
    // As consequências decidem o que a conversa revela: pagamento, obra ou desconfiança.
    const TalkResult spoken = (resident == Mara || resident == Daren)
        ? consequences_.talk(resident) : TalkResult{};
    if (spoken.recordedWork) addEvidence(Evidence::Work);
    if (spoken.deliveredPayment) settlePayment();
    const bool after = interviewAfterUnlocked() &&
                       interviewHasSection(resident, interviewSectionName(int(Section::After)));
    const int section = after ? int(Section::After) : int(Section::Report);
    interviewSection_ = uint8_t(section);
    interviewFocus_ = spoken.recordedWork ? -1 :
                      interviewTopicCount(resident, section) > 0 ? 0 : -1;
    if (spoken.recordedWork) {
        interviewAnswer_ = spoken.text;
        feedback_ = std::string(speakers[resident]) + " · A obra\n" + spoken.text;
    } else if (const dialogue::Topic* first = interviewTopicAt(resident, section, 0))
        sayLine(*first->line, first->title);
    return true;
}

void Case::advanceReception(Exploration& player, const View& view, float dt) {
    if (!spec_.venn() || frontDoor_ < 0 || !state.actors[Mara].alive) return;
    if (visit_ == DoorVisit::Knocked) {
        doorWait_ -= dt;
        if (doorWait_ <= 0.f) {
            bolt(player,frontDoor_,false);
            player.doors[frontDoor_].open = true;
            visit_ = DoorVisit::Open;
            feedback_ = "Mara destrancou a porta. Entre e procure-a para conversar.";
            feedbackHold_ = 6.f;
        }
    } else if (visit_ == DoorVisit::Open && room_.zone(view.eye) && view.eye.z > room_.bodies[frontDoor_].center.y+.75f) {
        player.doors[frontDoor_].open = false;
        visit_ = DoorVisit::Received;
    }
}

bool Case::focusedOnHouse(const Exploration& player) const {
    return player.focused() || player.trigger >= 0 || player.evidence >= 0 ||
           (player.target >= 0 && player.target < room_.doors);
}

void Case::updatePrompt(const Exploration& player, const View& view) {
    prompt_.clear();
    const int occupant = consequences_.carrying() || !atPassengerDoor(view) ? -1 : shelteredResident();
    if (collapseGrace_ > 0.f) prompt_ = "Estrutura cedendo; recue do vão!";
    else if (inCab_) prompt_ = "[E] Desembarcar   [X] Vigiar";
    else if (clinic_.atHome()) prompt_ = "[F7] Voltar à propriedade";
    else if (spec_.cab && lengthSquared(view.eye-(cabStep+up)) < 2.2f) prompt_ = "[E] Reembarcar";
    else if (consequences_.caseBusy()) prompt_ = "Socorro em andamento; segure [E] e permaneça junto ao morador.";
    else if (clinic_.buried()) prompt_ = "Soterrado! Segure [E] para se libertar.";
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
        prompt_ = consequences_.casePrompt(victim, clinic_.bandages() > 0, clinic_.antiseptic() > 0,
                                           consequences_.canCollectPayment() && at(view,money,2.15f));
        if (prompt_.empty()) prompt_ = systems_->screen->tip();
    }
}

bool Case::atPassengerDoor(const View& view) const {
    return spec_.cab && !inCab_ && glm::distance(xz(view.eye),xz(passengerStep)) < 2.15f &&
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
    // Com o elenco, quem paga ainda são as consequências.
    return name == "a_receber" && !spec_.venn() && finished() && !received() ? spec_.payout(state.damaged) : 0;
}

int Case::received() const { return spec_.venn() ? received_ : int(story().received()); }

bool Case::collected(std::size_t trace) const { return story().recorded(spec_.traces[trace].id); }

std::size_t Case::tracesCollected() const {
    std::size_t count = 0;
    for (std::size_t i = 0; i < spec_.traces.size(); ++i) count += collected(i);
    return count;
}

bool Case::atWatchPoint(const View& view, float reach) const {
    return std::ranges::any_of(spec_.watch,[&](glm::vec3 point) { return at(view,point,reach); });
}

Case::Gates Case::actionGates(SDL_Scancode key) const {
    Gates gates;
    if (key != SDL_SCANCODE_E && key != SDL_SCANCODE_X && key != SDL_SCANCODE_V &&
        key != SDL_SCANCODE_LEFTBRACKET && key != SDL_SCANCODE_RIGHTBRACKET)
        gates.add({"on-foot", !inCab_, "Desembarque para usar o equipamento ou abordar a família. [E]"});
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

void Case::act(Exploration& player, View& view, Audio& audio, SDL_Scancode key) {
    feedbackHold_ = 6.f;
    const bool byCab = spec_.cab && lengthSquared(view.eye-(cabStep+up)) < 2.2f &&
                       !consequences_.carrying() && !(SDL_GetModState() & SDL_KMOD_SHIFT);
    const bool atWatch = inCab_ || atWatchPoint(view,2.15f);
    const float clock = daySecond(startSeconds+state.elapsed*clockScale);
    if (key == SDL_SCANCODE_E && (inCab_ || byCab)) {
        inCab_ = !inCab_;
        watch_ = false;
        speed_ = 0;
        items().lower();
        player.position = xz(inCab_ ? cabEye : cabStep);
        player.floor = cabStep.y;
        player.lowered = player.gait = player.effort = player.focus = player.fallSpeed = 0;
        player.inspection = player.held = -1;
        player.grounded = true;
        view.eye = inCab_ ? cabEye : cabStep+up*player.who().eye;
        view.zoom = 1.f;
        player.aim(view);
        if (!inCab_) tutorial_.fieldEntered();
        feedback_ = inCab_ ? "Na cabine, continue a vigília ou ajuste o horário. [X]"
                           : "Na calçada, contorne o canteiro. A caçamba fica na outra ponta da F-1000.";
        return;
    }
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
            else if (state.expelled || clock >= 23*hour || clock < 6*hour) observed = Evidence::Trail;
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
        // Bater à porta tem prioridade sobre aparelhos e caixas.
        if (frontDoor_ >= 0 && player.target == frontDoor_ && visit_ == DoorVisit::Waiting &&
            state.actors[Mara].alive) {
            visit_ = DoorVisit::Knocked;
            doorWait_ = 1.35f;
            audio.effect(0,midpoint(room_.bodies[frontDoor_]));
            feedback_ = "Você bateu. Aguarde Mara abrir a porta.";
            if (auto grip = player.knob(frontDoor_,view.eye)) {
                grip->point.y = room_.bodies[frontDoor_].bottom+1.45f;
                player.used(Handling::Press,*grip,frontDoor_);
            }
            break;
        }
        // O que está na mira tem prioridade; aparelho e item na mão só respondem sem alvo.
        if (focusedOnHouse(player)) break;
        // Receber vem antes do que há por perto.
        if (!spec_.venn() && finished() && !received()) { player.request(PlayerActions::idOf(key,false),false); break; }
        if (const int occupant = shelteredResident();
            occupant >= 0 && !consequences_.carrying() && atPassengerDoor(view)) {
            if (!who_.can(Gear::Person)) feedback_ = "Este personagem não consegue carregar ninguém.";
            else if (consequences_.carry(occupant)) feedback_ = "Ocupante retirado da F-1000.";
            break;
        }
        if (consequences_.canCollectPayment() && at(view,money,2.15f) && aiming(view,money,2.15f,.82f)) {
            if (consequences_.collectPayment()) {
                settlePayment();
                player.used(Handling::Take,{money,up});
            }
            break;
        }
        const int casualty = casualtyAimed(view);
        const int person = nearbyResident(view,2.25f,false);
        const bool holdsBox = !gadgets().carried(venn::DeviceKind::Amplifier).empty();
        if (SDL_GetModState() & SDL_KMOD_SHIFT) {
            // Shift+E carrega a vítima ou o corpo na mira.
            const int victim = casualty >= 0 ? casualty : person;
            if (victim >= 0) {
                if (!who_.can(Gear::Person)) feedback_ = "Este personagem não consegue carregar ninguém.";
                else if (consequences_.carry(victim)) {
                    if (!state.actors[victim].alive) tutorial_.completeAction(Tutorial::Action::CorpseLift);
                } else feedback_ = "Essa pessoa não pode ser carregada agora.";
            }
            break;
        }
        if (casualty >= 0) break; // o socorro lê holdingE_ no advance
        if (person >= 0 && !holdsBox) { // com a caixa nas mãos, E a apoia mesmo perto de alguém
            if (consequences_.residentSheltered(person)) {
                feedback_ = "Para retirar o ocupante, vá até a porta do passageiro da F-1000.";
                break;
            }
            if (!state.actors[person].alive) { consequences_.inspectBody(person); break; }
            if (talkRemaining_ > 0.f) { feedback_ = "Aguarde a pessoa terminar de falar."; break; }
            openInterview(person);
            break;
        }
        spareE_ = true;
        break;
    }
    case SDL_SCANCODE_K: {
        const int person = nearbyResident(view,2.5f);
        if (person < 0) feedback_ = "Avise um morador de perto para reunir a família no exterior.";
        else {
            state.evacuated = !state.evacuated;
            if (state.evacuated) for (int i : {frontDoor_,backDoor_}) if (i >= 0) {
                bolt(player,i,false);
                player.doors[i].open = true;
            }
            feedback_ = state.evacuated ? "Família orientada a procurar abrigo fora da casa." : "Pedido de evacuação cancelado.";
        }
        break;
    }
    // O martelo ainda não golpeia aqui: disparo, recarga e mira só passam com a espingarda na mão e as mãos livres.
    case SDL_SCANCODE_R:
    case SDL_SCANCODE_Z:
    case SDL_SCANCODE_RETURN:
    case SDL_SCANCODE_KP_ENTER: {
        const bool steadies = key == SDL_SCANCODE_Z, fires = !steadies && key != SDL_SCANCODE_R;
        if ((finished() && !steadies) || items().wielded() != "espingarda" || consequences_.caseBusy() || clinic_.busy() ||
            (fires && !clinic_.canUseShotgun())) break;
        player.request(PlayerActions::idOf(fires ? SDL_SCANCODE_RETURN : key,false),false);
        break;
    }
    case SDL_SCANCODE_LEFTBRACKET:
    case SDL_SCANCODE_RIGHTBRACKET: {
        const int adjustment = key == SDL_SCANCODE_LEFTBRACKET ? -3600 : 3600;
        watchTarget_ = (watchTarget_+86400+adjustment)%86400;
        break;
    }
    case SDL_SCANCODE_X:
        if (watch_) { watch_ = false; speed_ = 0; feedback_ = "Vigília encerrada; tempo normal."; }
        else if (atWatch && !consequences_.caseBusy() && !clinic_.busy()) {
            watch_ = true;
            feedback_ = "Vigília em curso. [V] muda a velocidade; [ ] mudam o horário alvo.";
        }
        else feedback_ = "Para vigiar, pare junto ao sofá da sala ou volte à F-1000.";
        break;
    case SDL_SCANCODE_V:
        if (watch_) speed_ = (speed_+1)%4;
        else feedback_ = "Comece uma vigília junto ao sofá ou à F-1000. [X]";
        break;
    case SDL_SCANCODE_G: {
        // Com uma vítima nos braços, Shift+G acomoda no banco da F-1000 ou no móvel sob a mira; G põe no chão.
        if (!consequences_.carrying()) break;
        const bool placed = SDL_GetModState() & SDL_KMOD_SHIFT
            ? consequences_.setDown(aiming(view,bed_,2.6f,.82f) ? "DoubleBed" :
                                    aiming(view,sofa,2.6f,.82f) ? "Sofa" : "")
            : consequences_.setDownOnGround();
        if (placed) tutorial_.complete(Tutorial::Lesson::SetDown);
        break;
    }
    default:
        player.request(PlayerActions::idOf(key,false),false);
        break;
    }
}

float Case::pace() const { return watch_ ? speeds[speed_] : 1.f; }
float Case::hours() const { return daySecond(startSeconds+state.elapsed*clockScale)/3600.f; }

// O lugar de quem um sistema da cena aponta entre os registros: o elenco e, depois dele, as criaturas do manifesto. -1: ninguém deles.
int Case::slotOf(const Target& who) const {
    if (who.kind == Target::Kind::Creature) return who.index < creatures.size() ? ActorCount+int(who.index) : Parasite;
    if (who.kind != Target::Kind::Npc || !vennCast()) return -1;
    const std::string id = systems_->targets->saved(who);
    for (int i = 0; i < Parasite; ++i) if (spec_.embodies(id) && id.ends_with(residentIds[size_t(i)])) return i;
    return -1;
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
        const bool trap = record.item == "armadilha";
        if (trap) {
            if (i >= ActorCount) {
                auto& wild = creatures.creature(size_t(i-ActorCount));
                wild.hold(trapSeconds);
                audio.effect(3,wild.feet());
            } else {
                trapHold_ = state.actors[i].feet;
                trapped_ = trapSeconds;
                state.actors[i].hurt = 1.f;
                audio.effect(3,trapHold_);
            }
            feedback_ = "Uma armadilha disparou. A criatura está presa por alguns segundos.";
            feedbackHold_ = 6.f;
        }
        if (i >= Parasite && watch_) {
            watch_ = false;
            speed_ = 0;
            feedback_ = trap ? "A armadilha disparou; vigília interrompida." :
                               "Dispositivo registrou a criatura; vigília interrompida. [N]";
            feedbackHold_ = 6.f;
        }
    }
}

void Case::advanceSound(const Exploration& player, const View& view, Audio& audio, float dt) {
    state.feedback = 0.f;
    gadgets().liveAmplifiers(speakers_);
    if (!spec_.venn()) {
        // Sem o elenco, a microfonia só interessa a quem veio do manifesto.
        const bool heard = !speakers_.empty() && !creatures.empty();
        audio.feedback(heard ? speakers_.front() : glm::vec3{},heard ? 1.f : 0.f);
        return;
    }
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
                watch_ = false;
                speed_ = 0;
                feedback_ = "Expulsão! Mire na criatura no chão. O nódulo fica exposto só por um instante.";
                feedbackHold_ = 6.f;
            }
        }
        audio.feedback(loudest_,1.f);
    } else audio.feedback({},0.f);
    if (!state.expelled && state.feedback <= 0.f) soundBeat_ = 0.f;
    // A do elenco anda por fases próprias, sem eventos de passo: um a cada passada, na cadência da velocidade.
    if (const auto& sheet = spec_.parasite; bug.alive && bug.visible && sheet && sheet->stride > 0.f && (!watch_ || speed_ == 0)) {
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

// O que um golpe faz com o elenco e com as criaturas do manifesto, que as regras ainda não comandam.
void Case::struck(std::span<const Items::Pellet> pellets) {
    std::array<float,ActorCount> highest;
    highest.fill(-1.f);
    bool nodule = false;
    int wild = -1;
    float wildLife = 0;
    for (const auto& [who,from,way,metres,solid,part] : pellets) {
        const int slot = slotOf(who);
        if (slot < 0) continue;
        const auto at = from+way*metres;
        if (slot >= ActorCount) {
            const auto index = size_t(slot-ActorCount);
            auto& target = creatures.creature(index);
            if (wild < 0) {
                wild = int(index);
                wildLife = target.wounds().life();
                blow(creatures.id(index),at,way,shotForce);
            }
            target.hit(part,shellHarm/float(pellets.size()),Agent::Shot);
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
    if (wild >= 0) {
        const auto& target = creatures.creature(size_t(wild));
        const auto& name = target.species().name;
        feedback_ = !target.alive() ? name+" morreu." : target.wounds().life() < wildLife ? "O tiro feriu "+name+"."
                                                      : "O tiro não feriu "+name+".";
        feedbackHold_ = 4.f;
        return;
    }
    if (std::ranges::any_of(highest,[](float height) { return height >= 0.f; })) return;
    // Só o centro de uma carga sem contato com figuras causa dano estrutural.
    const auto& middle = pellets.front();
    if (!props(middle.who) || collapseGrace_ > 0) return;
    const auto point = middle.from+middle.way*middle.solid;
    collapsePoint_ = point+middle.way*.025f;
    collapseGrace_ = 2.4f;
    weakWarned_ = true;
    watch_ = false;
    speed_ = 0;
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
    state.noise = 1.f;
    noises_.push_back({impact.point,1.f});
}

void Case::breached(const Impact& impact, const View& view) {
    ruptured(impact);
    if (lengthSquared(impact.point-view.eye) > 12.f*12.f) return;
    feedback_ = "Um golpe atingiu a estrutura da casa.";
    feedbackHold_ = 4.f;
}

void Case::collapse(Exploration& player, const View& view, Audio& audio) {
    impacts.push_back(*std::exchange(falling_,std::nullopt));
    collapseGrace_ = 0;
    wallImpacts.push_back({collapsePoint_,glm::vec3(0.f),false,true});
    audio.effect(2,collapsePoint_);
    state.noise = 1.f;
    noises_.push_back({collapsePoint_,1.f});
    state.damaged = true;
    structureFailed_ = true;
    feedback_ = "O apoio cedeu. Verifique se há alguém nos escombros; segure [E] para socorrer.";
    feedbackHold_ = 6.f;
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
    if (lengthSquared(view.eye-collapsePoint_) < 3.1f && clinic_.bury()) {
        items().lower();
        feedback_ = "O impacto tirou seu fôlego. Saia do vão e procure vítimas.";
    }
    state.evacuated = true;
    for (int i : {frontDoor_,backDoor_}) if (i >= 0 && room_.collides(i)) {
        bolt(player,i,false);
        player.doors[i].open = true;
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
        clinicOpen_ = false;
        gadgets().closePanel();
        cameras().closeMonitor();
        inputCount_ = 0;
    } else if (items().bagOpen()) {
        clinicOpen_ = false; // Um painel por vez: o que abriu por último fica.
        inputCount_ = 0;
    }
    state.difficulty = tutorial_.difficulty = Difficulty(story().difficulty());
    if (tutorial_.takeSkip()) {
        routePending_ = false;
        feedback_ = "Rota guiada encerrada. F5 grava o progresso.";
        feedbackHold_ = 6.f;
    }
    gadgets().setContext(inCab_, page() == "caderno", clinicOpen_ || page() == "guia" || page() == "relatorio");
    gadgets().setMains(view.mains);
    cameras().allowPreview(placingCamera());
    if (const auto asked = std::exchange(request_,Request::None); asked != Request::None) {
        const bool saving = asked == Request::Save;
        const auto ticket = std::exchange(ticket_,{});
        if (saving) { // O que já aconteceu entra no salvamento.
            if (falling_) {
                collapse(player,view,audio);
                incident.rebuild(impacts,false);
            }
            consumeHits(player,view);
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
            interview_ = false;
            interviewResident_ = 0;
            interviewSection_ = 0;
            interviewFocus_ = -1;
            interviewAnswer_.clear();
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
    consumeHits(player, view);
    for (std::size_t i = 0; i < inputCount_; ++i) {
        act(player,view,audio,inputs_[i]);
        player.hear();
    }
    inputCount_ = 0;
    showNotice(); // o aviso do blueprint vence as teclas deste quadro
    if (spareE_) {
        spareE_ = false;
        const std::string equipped(items().wielded());
        const auto bodies = room_.bodies.size();
        if (player.request(PlayerActions::idOf(SDL_SCANCODE_E,false),false)) {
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
    // Socorro em duas etapas: as consequências conduzem; soterrado, o jogador se liberta segurando E.
    const bool fieldBlocked = interview_ || gadgets().windowOpen() || cameras().monitorOpen() ||
        clinicOpen_ || page() == "guia" || page() == "relatorio" || story().notebook().editing();
    if (clinic_.buried()) {
        if (!fieldBlocked && holdingE_) clinic_.selfRescue(dt, true);
    } else if (!fieldBlocked && !inCab_ && holdingE_ && !player.focused() && player.trigger < 0 &&
        player.evidence < 0 && !(player.target >= 0 && player.target < room_.doors)) {
        const int casualty = casualtyAimed(view);
        if (casualty >= 0) consequences_.beginRescue(casualty, true, dt);
    }
    if (stopVoice_) {
        audio.voice(-1, {}, nullptr, 0.f);
        stopVoice_ = false;
    }
    gadgets().setMains(view.mains);
    if (watch_ && ((!inCab_ && !atWatchPoint(view,2.3f)) || alertTime_ > 0.f ||
        consequences_.caseBusy() || clinic_.busy())) {
        watch_ = false;
        speed_ = 0;
    }
    float passed = dt*pace();
    if (watch_) {
        const float clock = daySecond(startSeconds+state.elapsed*clockScale);
        float left = float(watchTarget_)-clock;
        if (left <= 0.f) left += day;
        if (passed*clockScale >= left) {
            passed = left/clockScale;
            watch_ = false;
            speed_ = 0;
            feedback_ = "Chegou o horário de encerramento da vigília.";
            feedbackHold_ = 6.f;
        }
    }
    state.elapsed += passed;
    scene();
    showNotice(); // O de uma recarga que acabou, por exemplo.
    for (const auto& one : systems_->sounds->noises()) {
        state.noise = std::max(state.noise,one.strength);
        noises_.push_back({one.at,one.strength});
    }
    state.noise = std::max(std::max(0.f,state.noise-1.4f*dt),.27f*player.effort);
    if (talkRemaining_ > 0) {
        talkRemaining_ = std::max(0.f,talkRemaining_-dt);
        if (talkRemaining_ <= 0.f || !state.actors[state.speaking].alive) {
            state.actors[state.speaking].talk = 0.f;
            state.speaking = -1;
            talkRemaining_ = 0.f;
            subtitle_.clear();
        }
    }
    // Estamina no lugar do fôlego: a clínica acumula esforço e recuperação do jogador.
    clinic_.setStamina(clinic_.stamina() + clinic_.staminaDelta(dt, items().braced() || player.effort > .5f));
    if (clinic_.stamina() <= 0.f) items().brace(false);
    if (player.effort > 0.f) clinic_.exert(dt, .4f*player.effort, player.effort, .35f*player.effort);
    advanceReception(player,view,dt);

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
    if (falling_) collapse(player,view,audio);
    if (spec_.venn()) feedConsequences(player, view);
    state.baneAway = !clinic_.canBeAttacked(inCab_);
    clinic_.setExternalBusy(gadgets().windowOpen() || cameras().monitorOpen() || interview_ || story().notebook().editing());
    clinic_.setFieldFocused(!player.focused());
    const auto tick = clinic_.advance(dt, passed*clockScale, clinic_.atHome(), false,
                                      player.effort > 0.f,
                                      !items().wielded().empty() || consequences_.caseBusy() ||
                                      consequences_.carrying());
    if (tick.symptom && feedbackHold_ <= 0.f) {
        feedback_ = tick.symptom;
        feedbackHold_ = 4.f;
    }
    if (spec_.venn()) consequences_.advance(state, room_, view, dt, passed*clockScale);
    if (consequences_.takeBurialEmerged()) {
        feedback_ = "A criatura escapou dos escombros; o colapso não confirmou o abate.";
        feedbackHold_ = 6.f;
    }
    if (consequences_.takeCreatureKill()) {
        feedback_ = "O vínculo cedeu com a morte do hospedeiro.";
        feedbackHold_ = 6.f;
    }
    audio.setEnclosed(inCab_ || clinic_.buried());
    advanceSound(player,view,audio,dt);
    state.feedback = std::max(state.feedback, gadgets().feedback());
    if (state.feedback > 0.f)
        gadgets().recordEvent(Devices::CueKind::Microphone, loudest_, state.feedback, "Microfonia");
    gadgets().recordEvent(Devices::CueKind::Breath, view.eye,
        clinic_.breathVolume(player.effort > 0.f, clinic_.busy(),
                             clinic_.atHome() || cameras().monitorOpen() || gadgets().windowOpen()),
        "Respiração");
    if (spec_.venn() && bug.alive) gadgets().recordEvent(Devices::CueKind::Parasite, bug.feet, bug.visible ? .8f : .55f, "Parasita");
    const bool visibleParasite = bug.visible && bug.alive &&
        aiming(view,center(bug,Parasite),8.f,.73f) && at(view,center(bug,Parasite),8.f);
    bool visibleThreat = visibleParasite;
    for (size_t i = 0; i < creatures.size() && !visibleThreat; ++i)
        visibleThreat = creatures.creature(i).alive() && sees(view,creatures.creature(i),8.f);
    alertTime_ = visibleThreat ? .6f : std::max(0.f,alertTime_-dt);
    if (watch_ && visibleThreat) {
        watch_ = false;
        speed_ = 0;
        feedback_ = "Movimento à vista. Vigília interrompida.";
        feedbackHold_ = 6.f;
    }
    sample(audio);
    // Desfecho e pagamento vêm das consequências; o tutorial observa o contexto do campo.
    if (const auto current = spec_.venn() ? consequences_.evaluateOutcome() : venn::Outcome{};
        current.result != P06Result::Open) {
        const auto mapped = current.result == P06Result::Success ? Outcome::Success :
                            current.result == P06Result::Partial ? Outcome::Partial : Outcome::Failure;
        if (outcome() != mapped) {
            watch_ = false;
            speed_ = 0;
            feedback_ = mapped == Outcome::Failure ? "Contrato encerrado sem sucesso. Consulte o Relatório. [F6]"
                     : mapped == Outcome::Partial ? "Daren sobreviveu, mas houve perdas. Consulte o Relatório. [F6]"
                                                  : "Daren está a salvo. Consulte o Relatório. [F6].";
            feedbackHold_ = 6.f;
            story().finish(outcomeNames[size_t(mapped)-1],{});
        }
    }
    if (spec_.venn()) settlePayment();
    if (feedbackHold_ <= 0.f && !consequences_.notice().empty()) {
        feedback_ = consequences_.notice();
        feedbackHold_ = 4.f;
    }
    consequences_.clearNotice();
    tutorial_.observe(tutorialContext(player), passed);
    if (clinicWasBuried_ && !clinic_.buried()) tutorial_.complete(Tutorial::Lesson::SelfRescue);
    clinicWasBuried_ = clinic_.buried();
    for (int i = 0; i < Parasite; ++i) {
        if (physicalWas_[i] == Physical::Critical && consequences_.physical(i) == Physical::Stabilized)
            tutorial_.complete(Tutorial::Lesson::Critical);
        physicalWas_[i] = consequences_.physical(i);
    }
    if (clinic_.atHome()) {
        if (player.effort <= 0.f) tutorial_.completeAction(Tutorial::Action::HomeRest);
        if (clinicOpen_) tutorial_.completeAction(Tutorial::Action::HomeClinic);
        if (items().bagOpen()) tutorial_.completeAction(Tutorial::Action::HomeKit);
    }
    advanceRoute();
    if (clinic_.takeDefeat()) {
        clinicOpen_ = false;
        state.elapsed += Clinic::defeatGameSeconds / clockScale;
        consequences_.advanceDefeat();
        tutorial_.setPending(Tutorial::Lesson::Defeat, true);
    }
    if (clinic_.takeStartRequest()) {
        unequip();
        tutorial_.complete(Tutorial::Lesson::Clinic);
        audio.ui("field_cloth", .4f);
    }
    if (clinic_.takeCloseRequest()) clinicOpen_ = false;
    if (feedbackHold_ <= 0.f && !clinic_.notice().empty()) {
        feedback_ = clinic_.notice();
        feedbackHold_ = 4.f;
    }
    clinic_.clearNotice();
    updatePrompt(player,view);
}
}
