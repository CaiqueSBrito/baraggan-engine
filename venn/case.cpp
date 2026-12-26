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
constexpr int magazine = 4;
constexpr float reloadTime = 1.6f;
constexpr float trapSeconds = 4.8f;
constexpr float shellHarm = 1.f; // Vida que uma carga inteira tira de uma criatura do manifesto.
constexpr float aimCone = .92f; // Cone de mira (~23°) para TV, amplificador e gravador.

float lengthSquared(glm::vec3 v) { return glm::dot(v,v); }
glm::vec3 normal(glm::vec3 v, glm::vec3 fallback = glm::vec3(0,0,1)) {
    const float squared = lengthSquared(v);
    return squared > 1e-8f ? v/std::sqrt(squared) : fallback;
}
// Normal de quem toca de frente: aponta do ponto para o olho; `flat` zera a altura.
glm::vec3 towardEye(const View& view, glm::vec3 point, bool flat = false) {
    glm::vec3 v = view.eye-point;
    if (flat) v.y = 0.f;
    return normal(v);
}
// Ponto de pega de um aparelho: o da instância, ou o centro dele.
Grip deviceGrip(const Room& room, const Devices& devices, std::string_view id, const View& view) {
    const auto grip = room.grips.find(id);
    const glm::vec3 point = grip != room.grips.end() ? grip->second : devices.center(id);
    return {point, towardEye(view,point)};
}
// Contato no que o olho vê: o choque até o ponto declarado vale; além dele, o que está ali não tem colisor e vale o próprio ponto, com a normal de quem olha.
Grip contactGrip(const Exploration& player, const View& view, glm::vec3 point) {
    const float distance = glm::distance(view.eye, point);
    const glm::vec3 direction = normal(point-view.eye);
    const RayHit hit = player.sweep(view.eye, direction, distance+.05f);
    if (hit.distance < distance+.05f && hit.distance >= distance-.35f) return {view.eye+direction*hit.distance, hit.normal};
    return {point, towardEye(view,point)};
}
// Maçaneta da porta do lado de quem olha, subida `lift` metros.
std::optional<Grip> doorGrip(const Exploration& player, int door, const View& view, float lift) {
    auto grip = player.knob(door,view.eye);
    if (grip) grip->point += up*lift;
    return grip;
}
float daySecond(float clock) { return std::fmod(clock,day); }
glm::vec3 midpoint(const Body& b) { return {b.center.x,(b.bottom+b.top)*.5f,b.center.y}; }
glm::vec3 center(const Actor& a, int i) { return a.feet + up*(.59f*heights[i]); }

bool aiming(const View& view, glm::vec3 point, float maxDistance, float cosine) {
    const auto delta = point-view.eye;
    const float range = lengthSquared(delta);
    return range <= maxDistance*maxDistance && range > 1e-6f &&
           glm::dot(view.forward,delta) >= std::sqrt(range)*cosine;
}
}

namespace {
std::string_view aimedDevice(const Devices& devices, const View& view, venn::DeviceKind kind, float reach) {
    return devices.find(kind,[&](glm::vec3 point) { return aiming(view,point,reach,aimCone); });
}
}

bool toolHasFunction(Tool tool) {
    // Contato, UV, térmica, kit de amostras e martelo não têm uso no caso ainda.
    switch (tool) {
    case Tool::ContactMic:
    case Tool::Ultraviolet:
    case Tool::Thermal:
    case Tool::SampleKit:
    case Tool::Hammer:
        return false;
    default:
        return true;
    }
}

Playable Case::playerIn(const Room& room, std::string_view id) {
    if (auto who = playableFrom(room.players, id)) return *who;
    throw std::runtime_error("Personagem jogável \"" + std::string(id) + "\" não existe neste lugar.");
}

// Carga de quem joga: a da VIG-001, sem o que ele não carrega; o que começa na mão sai da caçamba.
Loadout Case::loadoutOf(const Playable& who) {
    Loadout load;
    load.traps = who.can(Gear::Trap) ? startingLoadout.traps : 0;
    load.hammer = who.can(Gear::Hammer);
    load.shotgun = who.can(Gear::Shotgun);
    for (std::size_t tool = 0; tool < kStockableCount; ++tool) {
        const Gear gear = *gearNamed(toolSpec(Tool(tool)).id);
        if (!who.can(gear)) continue;
        load.depot[tool] = startingLoadout.depot[tool] + startingLoadout.hand[tool];
        if (who.starts[std::size_t(gear)]) {
            load.depot[tool] -= 1;
            load.hand[tool] = 1;
        }
    }
    return load;
}

Case::Case(const Room& room, const OccurrenceSpec& spec, Playable who)
    : creatures(spec.creatures), room_(room), spec_(spec), traceCollected_(spec.traces.size()),
      occurrenceId_(newOccurrenceId()),
      startSeconds(float(spec.clock)), agreedPayment(spec.payment),
      tailgate_(spec.deposit ? spec.deposit->position : glm::vec3{}),
      breaker_(spec.breaker ? *spec.breaker : glm::vec3{}),
      bed_{5.22f,3.48f,10.94f}, pipe_{5.31f,2.87f,11.32f},
      weakWall_{5.25f,1.45f,8.70f}, locked_(room.doors), sealed_(room.doors),
      who_(std::move(who)), inventory_(loadoutOf(who_)) {
    if (!spec_.venn()) {
        for (int i = 0; i < Parasite; ++i) {
            state.actors[i].visible = false;
            state.actors[i].alive = true;
        }
        state.actors[Parasite].visible = false;
        state.actors[Parasite].alive = true;
        inCab_ = spec_.cab;
    }
    electronics_.setDevices(room.devices, true);
    settleRecorder(); // o gravador começa na caçamba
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
    for (int i : {frontDoor_,backDoor_}) if (i >= 0) locked_[i] = 1;
    rebuild();
    devices_.reserve(5);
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

void Case::beings(std::vector<Being>& out) const {
    using Kind = Target::Kind;
    if (vennCast()) for (int i = 0; i < ActorCount; ++i) {
        const auto& actor = state.actors[i];
        const float height = (lying(i) || !actor.alive ? lyingHeight : 1.f)*heights[i];
        Being one{.id = bodyId(i),.name = speakers[size_t(i)],.kind = Kind::Creature,.index = uint32_t(creatures.size()),
                  .feet = actor.feet,.yaw = actor.yaw,.height = height,.radius = actorRadius[i],.visible = actor.visible};
        if (i == Parasite) {
            out.push_back(one);
            break;
        }
        one.kind = Kind::Npc;
        for (const auto& placed : room_.things)
            if (placed.kind == Kind::Npc && spec_.embodies(placed.id) && placed.id.ends_with(residentIds[size_t(i)])) {
                one.id = placed.id;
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
                       .yaw = std::atan2(front.x,front.z),.height = model.height,.radius = model.radius,.visible = c.manifested()});
    }
}

Stance Case::stance(const View& view) const {
    Stance s;
    s.firstPerson = inCab_ || interview_ || photoMode() || monitorOpen() || clinic_.buried();
    s.hidden = inCab_ || clinic_.atHome();
    if (interview_) s.speaker = residentIds[interviewResident_];
    s.aiming = braced_ && inventory_.equipped() == Tool::Shotgun;
    s.placing = placingCamera();
    s.pointing = inventory_.equipped() == Tool::Hammer;
    if (const auto equipped = inventory_.equipped()) s.tool = toolSpec(*equipped).id;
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
    if (reloading_ > 0.f) s.reload = 1.f-reloading_/(reloadTime*clinic_.reloadDivisor());
    s.shots = shots_;
    const auto ahead = normal(view.forward);
    s.figure = creatures.aim(view.eye,ahead,figure(view.eye,ahead,s.figure).second).distance;
    return s;
}

bool Case::at(const View& view, glm::vec3 point, float range) const {
    return lengthSquared(point-view.eye) <= range*range && visible(room_,view,view.eye,point);
}

bool Case::nearCargo(const View& view) const {
    return spec_.deposit && at(view,tailgate_,cargoRange);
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
           index >= room_.doors || !locked_[index];
}

bool Case::pointerOpen() const {
    return interview_ || clinicOpen_ || reportOpen_ || guideOpen_ || notebook_.visible() ||
           electronics_.pointerOpen() || cameras_.monitorOpen();
}

bool Case::placingCamera() const {
    return !inCab_ && !notebook_.visible() && !finished() &&
           inventory_.equipped() == Tool::Camera && inventory_.inHand(Tool::Camera) > 0;
}

bool Case::photoMode() const {
    return cameras_.photoMode();
}

bool Case::monitorOpen() const {
    return cameras_.monitorOpen();
}

void Case::captureDevices(Renderer& renderer, View& view) {
    electronics_.televisionScreens(view.televisions);
    electronics_.placed([&](const DevicePlacement& device, bool carried) {
        renderer.placeModel(device.id, device.position, device.yaw, carried ? 0.f : device.scale.x);
    });
    const double clock = double(startSeconds) + double(state.elapsed) * double(clockScale);
    cameras_.capture(renderer, view, state, clock, !notebook_.visible());
}

void Case::updateCameraPlacement(const Exploration& player, const View& view) {
    std::vector<CameraSurveillance::Placement> installed;
    installed.reserve(devices_.size());
    for (const Device& device : devices_) {
        if (device.kind == DeviceKind::Camera)
            installed.push_back({device.position, device.forward});
    }
    cameras_.reconcile(installed);

    if (!placingCamera()) {
        cameras_.setPreview(false, {});
        return;
    }
    const glm::vec3 direction = normal(view.forward);
    const RayHit hit = player.sweep(view.eye, direction, 2.6f);
    if (hit.distance >= 2.6f || hit.distance < .15f) {
        cameras_.setPreview(false, {});
        return;
    }
    const glm::vec3 facing = std::abs(hit.normal.y) < .5f ? hit.normal : direction;
    const glm::vec3 horizontal = normal({facing.x, 0.f, facing.z},
                                        normal({direction.x, 0.f, direction.z}));
    const glm::vec3 position = view.eye + direction * hit.distance + hit.normal * .08f;
    cameras_.setPreview(true, {position, horizontal});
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
        case SDL_SCANCODE_F5: request_ = Request::Save; return;
        case SDL_SCANCODE_F9: request_ = Request::Load; return;
        default:
            return;
        }
    }
    switch (key) {
    case SDL_SCANCODE_N:
        // Caderno e inventário não ficam abertos juntos: abrir um fecha o outro.
        if (notebook_.visible()) notebook_.close(); else notebook_.open();
        inventoryOpen_ = false;
        inputCount_ = 0;
        if (notebook_.visible()) {
            electronics_.closePanel();
            cameras_.closeMonitor();
        }
        return;
    case SDL_SCANCODE_TAB:
        // Inventário e caderno não ficam abertos juntos: abrir um fecha o outro.
        inventoryOpen_ = !inventoryOpen_;
        notebook_.close();
        inputCount_ = 0;
        if (inventoryOpen_) {
            electronics_.closePanel();
            cameras_.closeMonitor();
        }
        return;
    case SDL_SCANCODE_F2: tutorial_.key(key); return;
    case SDL_SCANCODE_I:
        // Clínica em campo: diagnóstico, procedimentos e reposição de estoque.
        clinicOpen_ = !clinicOpen_;
        if (clinicOpen_) reportOpen_ = guideOpen_ = false;
        inputCount_ = 0;
        return;
    case SDL_SCANCODE_F1:
        guideOpen_ = !guideOpen_;
        if (guideOpen_) clinicOpen_ = reportOpen_ = false;
        return;
    case SDL_SCANCODE_F6:
        reportOpen_ = !reportOpen_;
        if (reportOpen_) clinicOpen_ = guideOpen_ = false;
        return;
    case SDL_SCANCODE_F7:
        if (clinic_.atHome()) clinic_.returnProperty();
        else if (clinic_.leaveProperty(finished()) && finished()) tutorial_.complete(Tutorial::Lesson::Departure);
        if (!clinic_.notice().empty()) feedbackHold_ = 0.f; // a resposta à tecla substitui a legenda na tela
        return;
    case SDL_SCANCODE_F5: request_ = Request::Save; return;
    case SDL_SCANCODE_F9: request_ = Request::Load; return;
    case SDL_SCANCODE_C: if (!pointerOpen() && !inventoryOpen_ && !inCab_) cameras_.togglePhoto(); return;
    default: break;
    }
    if (notebook_.visible()) { notebook_.key(key); return; }
    if (clinicOpen_) { clinic_.key(key); return; }
    // Com o inventário aberto, as teclas do mundo ficam paradas (Tab e N já foram tratados).
    if (inventoryOpen_) return;
    if (guideOpen_ || reportOpen_) {
        if (key == SDL_SCANCODE_ESCAPE) { guideOpen_ = reportOpen_ = false; return; }
        if (guideOpen_ && key == SDL_SCANCODE_LEFT) {
            tutorial_.cycleMode(-1);
            if (audio_) audio_->ui("ui_move",.35f);
            return;
        }
        if (guideOpen_ && key == SDL_SCANCODE_RIGHT) {
            tutorial_.cycleMode(1);
            if (audio_) audio_->ui("ui_move",.35f);
            return;
        }
        return;
    }
    if (cameras_.monitorOpen() && cameras_.key(int(key))) return;
    if (electronics_.key(int(key))) return;
    if (electronics_.windowOpen()) return;
    if (cameras_.key(int(key))) return;
    if (cameras_.monitorOpen()) return;
    switch (key) {
    case SDL_SCANCODE_J: case SDL_SCANCODE_O: case SDL_SCANCODE_0:
    case SDL_SCANCODE_P: case SDL_SCANCODE_G:
    case SDL_SCANCODE_Y: case SDL_SCANCODE_B:
    case SDL_SCANCODE_H: case SDL_SCANCODE_Q: case SDL_SCANCODE_K:
    case SDL_SCANCODE_T: case SDL_SCANCODE_L:
    case SDL_SCANCODE_R: case SDL_SCANCODE_Z: case SDL_SCANCODE_E:
    case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: case SDL_SCANCODE_X:
    case SDL_SCANCODE_V: case SDL_SCANCODE_LEFTBRACKET: case SDL_SCANCODE_RIGHTBRACKET:
        break;
    default:
        return;
    }
    if (key == SDL_SCANCODE_E) holdingE_ = true;
    if (inputCount_ < inputs_.size()) inputs_[inputCount_++] = key;
}

void Case::placeTrap(Exploration& player, const View& view) {
    const auto existing = std::ranges::find_if(devices_,[&](const Device& d) {
        return d.kind == DeviceKind::Trap && aiming(view,d.position,2.f,.89f) && at(view,d.position,2.f);
    });
    if (existing != devices_.end()) {
        const glm::vec3 spot = existing->position;
        devices_.erase(existing);
        inventory_.returnTrap();
        player.used(Handling::Take,{spot,up});
        feedback_ = "Armadilha recolhida; volta ao estoque.";
        return;
    }
    const auto direction = normal(view.forward);
    const auto hit = player.sweep(view.eye,direction,2.6f);
    if (hit.distance >= 2.6f || hit.distance < .15f || std::abs(hit.normal.y) >= .5f) {
        feedback_ = "Mire numa parede próxima para armar a armadilha.";
        return;
    }
    // Consome antes de pôr a armadilha: sem estoque, nada é criado.
    const Refusal refusal = inventory_.consumeTrap();
    if (refusal != Refusal::None) { feedback_ = std::string(refusalText(refusal)); return; }
    glm::vec3 facing = hit.normal;
    facing.y = 0.f;
    const glm::vec3 spot = view.eye+direction*hit.distance+hit.normal*.08f;
    devices_.push_back({DeviceKind::Trap,spot,normal(facing),0.f,false});
    player.used(Handling::Press,{spot,hit.normal});
    feedback_ = "Armadilha armada. Só dispara se a criatura passar pelo dispositivo.";
    tutorial_.completeCut(Tutorial::Lesson::Net, false);
}

void Case::release(SDL_Scancode scancode) {
    if (scancode == SDL_SCANCODE_E) holdingE_ = false;
}

bool Case::escape() {
    if (inCab_) return false;
    // Uma coisa por toque: clínica, guia e relatório; depois painel, inventário, caderno,
    // monitor e foto; por fim a ferramenta.
    if (clinicOpen_) { clinicOpen_ = false; clinic_.interrupt(); return true; }
    if (guideOpen_ || reportOpen_) { guideOpen_ = reportOpen_ = false; return true; }
    if (electronics_.windowOpen()) { electronics_.closePanel(); return true; }
    if (inventoryOpen_) { inventoryOpen_ = false; return true; }
    if (notebook_.visible()) { notebook_.close(); return true; }
    if (cameras_.monitorOpen()) { cameras_.closeMonitor(); return true; }
    if (cameras_.photoMode()) { cameras_.cancelPhoto(); return true; }
    if (inventory_.equipped()) { stowTool(); return true; }
    return false;
}

void Case::settleRecorder() {
    const bool out = inventory_.inHand(Tool::Recorder) + inventory_.inDepot(Tool::Recorder) <
                     inventory_.total(Tool::Recorder);
    if (electronics_.recorderPlaced()) {
        if (out || inventory_.consume(Tool::Recorder) == Refusal::None) return;
    } else if (out) inventory_.recover(Tool::Recorder);
    electronics_.setRecorderCarried(inventory_.inHand(Tool::Recorder) > 0);
}

void Case::stowTool() {
    inventory_.unequip();  // a unidade continua na mão
    feedback_ = "Ferramenta desequipada.";
    feedbackHold_ = 6.f;
}

// Retirar, guardar e equipar: mesmas funções para o painel e para o piloto.
// Retirar e guardar exigem estar junto à caçamba (mesma distância do J); equipar vale em qualquer lugar.
Refusal Case::withdrawItem(Tool tool) {
    const Refusal refusal = !cargoReach_ ? Refusal::NotNearCargo : inventory_.withdraw(tool);
    settleRecorder();
    feedback_ = refusal == Refusal::None ? std::string(toolSpec(tool).name) + ": retirado da caçamba." : std::string(refusalText(refusal));
    feedbackHold_ = 6.f;
    return refusal;
}

Refusal Case::storeItem(Tool tool) {
    const Refusal refusal = !cargoReach_ ? Refusal::NotNearCargo : inventory_.store(tool);
    settleRecorder();
    feedback_ = refusal == Refusal::None ? std::string(toolSpec(tool).name) + ": posto na caçamba." : std::string(refusalText(refusal));
    feedbackHold_ = 6.f;
    return refusal;
}

Refusal Case::equipItem(Tool tool) {
    const Refusal refusal = tool == Tool::Shotgun && !supplied_ ? Refusal::NoKit : inventory_.equip(tool);
    settleRecorder();
    feedback_ = refusal == Refusal::None ? std::string(toolSpec(tool).name) + ": na mão." : std::string(refusalText(refusal));
    feedbackHold_ = 6.f;
    return refusal;
}

void Case::addEvidence(Evidence evidence) {
    const int index = int(evidence);
    if (evidence == Evidence::Count) return;
    if (evidence_ & (1u << index)) return;
    evidence_ |= 1u << index;
    notebook_.record(Notebook::Kind::Evidence, evidenceTitles[std::size_t(index)]);
}

void Case::talk(const dialogue::Line& line, Evidence evidence) {
    state.speaking = line.actor;
    state.actors[line.actor].talk = 1.f;
    talkRemaining_ = line.seconds;
    subtitle_ = line.text;
    electronics_.recordEvent(Devices::CueKind::Voice, state.actors[line.actor].feet, .65f, speakers[line.actor]);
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
        return matches(deviceNames[int(frame.kind)]) ||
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
            locked_[frontDoor_] = 0;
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
    if (electronics_.windowOpen()) prompt_ = electronics_.prompt();
    else if (!spec_.venn()) {
        if (uncollectedTrace(view) >= 0) prompt_ = "[O] Registrar vestígio";
        else if (finished() && !received_ && !focusedOnHouse(player))
            prompt_ = "[E] Receber pagamento   [F6] Relatório";
    } else {
        int victim = occupant >= 0 ? occupant : casualtyAimed(view);
        if (victim < 0 && !electronics_.carried(venn::DeviceKind::Amplifier).empty()) {
            prompt_ = "[E] Apoiar a caixa";
            return;
        }
        if (victim < 0) victim = nearbyResident(view,2.25f,false);
        prompt_ = consequences_.casePrompt(victim, clinic_.bandages() > 0, clinic_.antiseptic() > 0,
                                           consequences_.canCollectPayment() && at(view,money,2.15f));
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

int Case::uncollectedTrace(const View& view) const {
    for (std::size_t i = 0; i < spec_.traces.size(); ++i) {
        const auto& trace = spec_.traces[i];
        if (traceCollected_[i] || !aiming(view,trace.position,trace.reach,.82f)) continue;
        // A caixa de colisão cobre reentrâncias do móvel (tampo sob a tampa
        // aberta, prateleira): um vestígio pousado ali é visto por cima dela.
        auto seen = trace.position;
        for (int b = room_.doors; b < int(room_.bodies.size()); ++b) {
            if (!active(room_,b)) continue;
            const auto body = posed(room_,view,b);
            const auto offset = glm::abs(local(body,seen));
            if (offset.x <= body.half.x && offset.y <= body.half.y && body.bottom <= seen.y &&
                body.top > seen.y && body.top < trace.position.y+.6f) seen.y = body.top+.01f;
        }
        if (visible(room_,view,view.eye,seen)) return int(i);
    }
    return -1;
}

std::size_t Case::tracesCollected() const {
    return std::size_t(std::ranges::count(traceCollected_,uint8_t{1}));
}

void Case::collectTrace(Exploration& player, const View& view) {
    const int index = uncollectedTrace(view);
    if (index < 0) {
        feedback_ = finished() ? "Todos os vestígios já foram registrados."
                               : "Aproxime-se e mire no vestígio.";
        return;
    }
    traceCollected_[std::size_t(index)] = 1;
    const auto& trace = spec_.traces[std::size_t(index)];
    player.used(Handling::Take,contactGrip(player,view,trace.position));
    feedback_ = trace.title + " - " + trace.note;
    notebook_.record(Notebook::Kind::Evidence, feedback_);
    if (tracesCollected() == spec_.traces.size()) {
        outcome_ = Outcome::Success;
        feedback_ += " Todos os vestígios foram registrados. Consulte o Relatório. [F6]";
    }
}

void Case::collectContract() {
    const int amount = spec_.payout(state.damaged);
    if (recordPayment(amount)) {
        received_ = amount;
        feedback_ = "Recompensa do contrato registrada: R$ " + std::to_string(amount) + ",00.";
    } else feedback_ = "O recebimento não pôde ser gravado no arquivo. Pressione E para tentar de novo.";
}

bool Case::atWatchPoint(const View& view, float reach) const {
    return std::ranges::any_of(spec_.watch,[&](glm::vec3 point) { return at(view,point,reach); });
}

Case::Gates Case::actionGates(SDL_Scancode key, const View& view) const {
    Gates gates;
    if (key != SDL_SCANCODE_E && key != SDL_SCANCODE_X && key != SDL_SCANCODE_V &&
        key != SDL_SCANCODE_LEFTBRACKET && key != SDL_SCANCODE_RIGHTBRACKET)
        gates.add({"on-foot", !inCab_, "Desembarque para usar o equipamento ou abordar a família. [E]"});
    switch (key) {
    case SDL_SCANCODE_J:
        gates.add({"has-cargo", spec_.deposit.has_value(), "Esta ocorrência não tem depósito."});
        gates.add({"available", !supplied_, "O equipamento do contrato já foi retirado."});
        gates.add({"near-cargo", nearCargo(view), "O equipamento está na caçamba, do outro lado da rua."});
        break;
    case SDL_SCANCODE_0:
        gates.add({"has-cargo", supplied_ || spec_.deposit.has_value(), "Esta ocorrência não tem depósito de equipamento."});
        gates.add({"supplied", supplied_, "Retire o equipamento junto à caçamba. [J]"});
        break;
    case SDL_SCANCODE_P: {
        const auto equipped = inventory_.equipped();
        gates.add({"equipped", equipped == Tool::Camera || equipped == Tool::Sensor,
                   "Equipe uma câmera ou um sensor antes de instalar."});
        break;
    }
    case SDL_SCANCODE_B:
        gates.add({"has-breaker", spec_.breaker.has_value(), "Esta ocorrência não tem quadro de luz."});
        gates.add({"near-breaker", at(view,breaker_,1.85f),
                   "O disjuntor fica na entrada da lavanderia, à direita de quem entra."});
        break;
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
        braced_ = false;
        reloading_ = 0;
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
    if (const auto gates = actionGates(key,view); const Gate* gate = gates.blocked()) {
        feedback_ = gate->fix;
        return;
    }
    switch (key) {
    case SDL_SCANCODE_J:
        supplied_ = true;
        reserve_ = 12;
        // Borda da caçamba mais perto de quem retira, se o depósito está junto dela; senão, o ponto declarado.
        {
            const glm::vec2 low{rimMinX, rimMinZ}, high{rimMaxX, rimMaxZ};
            if (glm::distance(xz(tailgate_), glm::clamp(xz(tailgate_), low, high)) < 1.f) {
                const glm::vec2 near = glm::clamp(player.position, low, high);
                player.used(Handling::Take,{{near.x,rimTop,near.y},up});
            } else player.used(Handling::Take,contactGrip(player,view,tailgate_));
        }
        // Câmeras e sensores da caçamba vão para a mão até o limite; a armadilha fica na caçamba.
        for (const Tool tool : {Tool::Camera, Tool::Sensor})
            while (inventory_.inDepot(tool) > 0 && inventory_.withdraw(tool) == Refusal::None) {}
        settleRecorder();
        feedback_ = who_.can(Gear::Shotgun) ? "Espingarda descarregada, cartuchos, material de socorro, câmeras e sensores na mão."
                                            : "Material de socorro, câmeras e sensores na mão.";
        if (who_.can(Gear::Trap)) feedback_ += " A armadilha segue na caçamba.";
        break;
    case SDL_SCANCODE_0: {
        const Refusal refusal = inventory_.equip(Tool::Shotgun);
        if (refusal != Refusal::None) { feedback_ = std::string(refusalText(refusal)); break; }
        feedback_ = std::string(toolSpec(Tool::Shotgun).name);
        break;
    }
    case SDL_SCANCODE_O: {
        if (!spec_.venn()) { collectTrace(player,view); break; }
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
                if (const auto grip = doorGrip(player,player.target,view,0.f)) player.used(Handling::Press,*grip,player.target);
            } else player.used(Handling::Take,contactGrip(player,view,seenAt));
            addEvidence(observed);
            feedback_ = evidenceTitles[int(observed)];
            feedback_ += " · ";
            feedback_ += evidenceNotes[int(observed)];
        } else feedback_ = "Aproxime-se e mire no vestígio: relógio da sala, vasilha da cozinha, teto da lavanderia ou junto à cama do casal.";
        break;
    }
    case SDL_SCANCODE_P: {
        // P instala ou recolhe a câmera ou o sensor equipado; a armadilha fica com Y.
        const Tool tool = *inventory_.equipped();
        const DeviceKind kind = tool == Tool::Camera ? DeviceKind::Camera : DeviceKind::Sensor;
        const auto existing = std::ranges::find_if(devices_,[&](const Device& d) {
            return d.kind == kind && aiming(view,d.position,2.f,.89f) && at(view,d.position,2.f);
        });
        if (existing != devices_.end()) {
            const glm::vec3 spot = existing->position;
            devices_.erase(existing);
            inventory_.recover(tool);
            player.used(Handling::Take,{spot,up});
            settleRecorder();
            feedback_ = "Dispositivo recolhido; os registros existentes foram mantidos.";
            break;
        }
        const auto direction = normal(view.forward);
        const auto hit = player.sweep(view.eye,direction,2.6f);
        if (hit.distance >= 2.6f || hit.distance < .15f) { feedback_ = "Mire numa superfície próxima para fixar o equipamento."; break; }
        // Consome antes de pôr o aparelho: sem unidade na mão, nada é criado.
        const Refusal refusal = inventory_.consume(tool);
        if (refusal != Refusal::None) { feedback_ = std::string(refusalText(refusal)); break; }
        settleRecorder();
        glm::vec3 facing = std::abs(hit.normal.y) < .5f ? hit.normal : direction;
        facing.y = 0.f;
        devices_.push_back({kind,view.eye+direction*hit.distance+hit.normal*.08f,normal(facing),0.f,false});
        player.used(Handling::Press,{view.eye+direction*hit.distance,hit.normal});
        feedback_ = kind == DeviceKind::Camera ? "Câmera instalada. O Caderno recebe os registros com linha de visão."
            : "Sensor instalado. Registra movimento local desobstruído à noite.";
        break;
    }
    case SDL_SCANCODE_Y: {
        // Y, sem porta na mira, arma a armadilha na parede (ou recolhe a que estiver na mira).
        const int door = player.target;
        const bool doorAimed = door >= 0 && door < room_.doors;
        if (!doorAimed) { placeTrap(player,view); break; }
        if (player.doors[door].angle > .03f || player.doors[door].open) {
            feedback_ = "Mire numa porta encostada para preparar o acesso.";
            break;
        }
        sealed_[door] ^= 1u;
        if (const auto grip = doorGrip(player,door,view,.35f)) player.used(Handling::Press,*grip,door);
        feedback_ = sealed_[door] ? "Fresta vedada. A fita sai quando a porta abrir." : "Vedação removida.";
        tutorial_.completeCut(Tutorial::Lesson::Seal, false);
        break;
    }
    case SDL_SCANCODE_B:
        breakerOn_ = !breakerOn_;
        if (spec_.breaker) player.used(Handling::Press,contactGrip(player,view,breaker_));
        feedback_ = breakerOn_ ? "Rede da casa religada." : who_.can(Gear::Flashlight) ? "Disjuntor desligado. A lanterna continua disponível." : "Disjuntor desligado.";
        break;
    case SDL_SCANCODE_H: {
        // H equipa o martelo em campo; ainda não há ação de uso para ele.
        const Refusal refusal = equipItem(Tool::Hammer);
        if (refusal == Refusal::None && !toolHasFunction(Tool::Hammer)) {
            feedback_ = std::string(toolSpec(Tool::Hammer).name) + ": ainda não funciona nesta versão.";
            feedbackHold_ = 6.f;
        }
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
        if (!spec_.venn() && finished() && !received_) { collectContract(); break; }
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
        const bool holdsBox = !electronics_.carried(venn::DeviceKind::Amplifier).empty();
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
        auto device = aimedDevice(electronics_,view,venn::DeviceKind::Television,2.4f);
        if (device.empty()) device = aimedDevice(electronics_,view,venn::DeviceKind::Recorder,2.f);
        if (device.empty()) device = electronics_.carried(venn::DeviceKind::Recorder);
        if (!device.empty()) {
            electronics_.openPanelFor(device);
            player.used(Handling::Press,deviceGrip(room_,electronics_,device,view));
        }
        else if (const auto box = electronics_.carried(venn::DeviceKind::Amplifier); !box.empty()) {
            const auto direction = normal(view.forward);
            const auto hit = player.sweep(view.eye,direction,2.4f);
            auto base = view.eye+direction*hit.distance;
            bool found = hit.distance >= .15f && hit.distance < 2.4f;
            if (found && hit.normal.y < .5f) { // numa parede, a caixa desce até o piso em frente a ela
                base += hit.normal*.24f;
                const float drop = player.sweep(base,-up,3.f).distance;
                found = drop < 3.f;
                base -= up*drop;
            }
            if (!found) feedback_ = "Mire numa superfície próxima para apoiar a caixa.";
            else {
                electronics_.placeAmplifier(box,base);
                player.used(Handling::Press,{base,up});
                feedback_ = "Caixa e microfone apoiados. [Q] arma ou interrompe a microfonia.";
            }
        } else rubbleRequest_ = true; // sem outro uso, E pede a retirada do escombro em repouso
        break;
    }
    case SDL_SCANCODE_T:
        if (!inCab_)
            if (const auto box = amplifierNear(view,2.15f); !box.empty()) {
                electronics_.openPanelFor(box);
                player.used(Handling::Press,deviceGrip(room_,electronics_,box,view));
            }
        break;
    case SDL_SCANCODE_L: {
        const int door = player.target;
        if (door < 0 || door >= room_.doors) break;
        if (player.doors[door].angle > .03f || player.doors[door].open) {
            feedback_ = "Mire numa porta encostada para preparar o acesso.";
            break;
        }
        locked_[door] ^= 1u;
        if (const auto grip = doorGrip(player,door,view,0.f)) player.used(Handling::Grasp,*grip,door);
        feedback_ = locked_[door] ? "Trinco fechado." : "Trinco liberado.";
        break;
    }
    case SDL_SCANCODE_Q: {
        const auto box = amplifierNear(view,2.25f);
        if (box.empty() && !electronics_.carried(venn::DeviceKind::Amplifier).empty())
            feedback_ = "Apoie a caixa antes de ligar. [E]";
        else if (box.empty() || !at(view,electronics_.center(box),2.25f))
            feedback_ = "Aproxime-se do amplificador para operar o microfone.";
        else if (!electronics_.ampPlugged(box)) feedback_ = "A caixa está fora da tomada.";
        else if (!breakerOn_) feedback_ = "A casa está sem energia. Religue o disjuntor.";
        else {
            const bool on = !electronics_.ampOn(box);
            electronics_.setAmpOn(box,on);
            player.used(Handling::Press,deviceGrip(room_,electronics_,box,view));
            feedback_ = on ? "Microfone aberto junto à caixa. O apito se propaga a partir daqui."
                           : "Microfone fechado; o apito cessou.";
        }
        break;
    }
    case SDL_SCANCODE_K: {
        const int person = nearbyResident(view,2.5f);
        if (person < 0) feedback_ = "Avise um morador de perto para reunir a família no exterior.";
        else {
            state.evacuated = !state.evacuated;
            if (state.evacuated) for (int i : {frontDoor_,backDoor_}) if (i >= 0) {
                locked_[i] = 0;
                player.doors[i].open = true;
            }
            feedback_ = state.evacuated ? "Família orientada a procurar abrigo fora da casa." : "Pedido de evacuação cancelado.";
        }
        break;
    }
    case SDL_SCANCODE_R:
        if (finished() || inventory_.equipped() != Tool::Shotgun ||
            consequences_.caseBusy() || clinic_.busy()) break;
        if (reserve_ <= 0) feedback_ = "Não restam cartuchos de reserva.";
        else if (loaded_ == magazine) feedback_ = "Espingarda carregada.";
        else if (reloading_ <= 0.f) {
            reloading_ = reloadTime*clinic_.reloadDivisor();
            braced_ = false;
            feedback_ = "Recarregando; aguarde.";
        }
        break;
    case SDL_SCANCODE_Z:
        if (inventory_.equipped() == Tool::Shotgun && reloading_ <= 0 &&
            !consequences_.caseBusy() && !clinic_.busy()) {
            braced_ = !braced_ && clinic_.stamina() > .10f;
            feedback_ = braced_ ? "Mira firme por pouco tempo; solte para recuperar o fôlego." : "Respiração livre.";
        }
        break;
    case SDL_SCANCODE_RETURN:
    case SDL_SCANCODE_KP_ENTER:
        if (!finished() && inventory_.equipped() == Tool::Shotgun &&
            !consequences_.caseBusy() && !clinic_.busy() && clinic_.canUseShotgun())
            strike(player,view,audio);
        break;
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
    default: break;
    }
}

float Case::hours() const { return daySecond(startSeconds+state.elapsed*clockScale)/3600.f; }

void Case::sample(const View& view, Audio& audio) {
    const float clock = daySecond(startSeconds+state.elapsed*clockScale);
    const bool night = clock >= 21.f*hour || clock < 6.f*hour;
    if (!night) return;
    for (auto& device : devices_) {
        if (device.spent || state.elapsed < device.nextSample) continue;
        device.nextSample = state.elapsed+.24f;
        for (int n = 0; n < ActorCount+int(creatures.size()); ++n) {
            const int i = n == 0 ? int(Parasite) : n < ActorCount ? n-1 : n;
            Creature* const wild = i < ActorCount ? nullptr : &creatures.creature(size_t(i-ActorCount));
            if (wild ? !wild->alive() || !wild->manifested() : !state.actors[i].alive || !state.actors[i].visible) continue;
            const bool camera = device.kind == DeviceKind::Camera;
            const bool trap = device.kind == DeviceKind::Trap;
            const auto point = wild ? wild->center() : center(state.actors[i],i);
            const float speed = wild ? wild->speed() : state.actors[i].speed;
            const bool caught = wild ? !wild->species().bodiless : i == Parasite && vulnerable_ == 0.f;
            const auto offset = point-device.position;
            const float d2 = lengthSquared(offset);
            const float range = camera ? 10.f : trap ? .65f : 3.4f;
            if (d2 > range*range || (camera && glm::dot(offset,device.forward) < .60f*std::sqrt(d2)) ||
                (!camera && speed < .08f) || (trap && !caught) ||
                !visible(room_,view,device.position,point)) continue;
            if (samples_.size() == maximumSamples) {
                samples_.erase(samples_.begin());
                sampleCursor_ = std::max(0,sampleCursor_-1);
            }
            const bool latest = samples_.empty() || sampleCursor_ == int(samples_.size())-1;
            samples_.push_back({device.kind,device.position,point,state.elapsed,i});
            if (latest) sampleCursor_ = int(samples_.size())-1;
            device.nextSample = state.elapsed+(camera ? 2.f : 1.2f);
            if (trap) {
                device.spent = true;
                if (wild) {
                    wild->hold(trapSeconds);
                    audio.effect(3,wild->feet());
                } else {
                    trapHold_ = state.actors[i].feet;
                    trapped_ = trapSeconds;
                    state.actors[i].hurt = 1.f;
                }
                feedback_ = "Uma armadilha disparou. A criatura está presa por alguns segundos.";
                feedbackHold_ = 6.f;
            }
            if ((wild || i == Parasite) && watch_) {
                watch_ = false;
                speed_ = 0;
                feedback_ = trap ? "A armadilha disparou; vigília interrompida." :
                                   "Dispositivo registrou a criatura; vigília interrompida. [N]";
                feedbackHold_ = 6.f;
            }
            break;
        }
    }
}

std::string_view Case::amplifierNear(const View& view, float reach) const {
    const auto aimed = aimedDevice(electronics_,view,venn::DeviceKind::Amplifier,reach);
    if (!aimed.empty()) return aimed;
    return electronics_.find(venn::DeviceKind::Amplifier,[&](glm::vec3 point) { return at(view,point,reach); });
}

void Case::advanceSound(const Exploration& player, const View& view, Audio& audio, float dt) {
    state.feedback = 0.f;
    electronics_.liveAmplifiers(speakers_);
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
        for (int i = 0; i < room_.doors; ++i) {
            if (!sealed_[i] || !room_.collides(i)) continue;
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

void Case::strike(const Exploration& player, const View& view, Audio& audio) {
    if (reloading_ > 0.f) { feedback_ = "Aguarde o fim da recarga."; return; }
    if (loaded_ <= 0) { feedback_ = "Câmara vazia. [R] Recarregar"; return; }
    --loaded_;
    ++shots_;
    audio.effect(1,view.eye);
    state.noise = 1.f;
    noises_.push_back({view.eye,1.f});
    const auto forward = normal(view.forward);
    const auto right = normal(glm::cross(forward,up),{1,0,0});
    const auto above = glm::cross(right,forward);
    const float amplitude = braced_ ? .0015f : (.0025f+.019f*clinic_.aimShake(true)+.022f*player.effort);
    const float phase = 10.f*float(view.time);
    const auto aim = forward+amplitude*(right*std::sin(phase)+above*std::cos(.79f*phase));
    constexpr glm::vec2 spread[]{{0,0},{1,0},{.707f,.707f},{0,1},{-.707f,.707f},
                                 {-1,0},{-.707f,-.707f},{0,-1},{.707f,-.707f}};
    std::array<float,ActorCount> highest;
    highest.fill(-1.f);
    RayHit wall{};
    glm::vec3 direction{}, point{};
    bool nodule = false;
    int wild = -1;
    float wildLife = 0;
    for (int pellet = 0; pellet < int(std::size(spread)); ++pellet) {
        const auto offset = spread[pellet];
        const auto ray = normal(aim+.026f*(right*offset.x+above*offset.y));
        const auto solid = player.sweep(view.eye,ray,36.f);
        const auto [hitActor,distance] = figure(view.eye,ray,solid.distance);
        if (const auto hit = creatures.aim(view.eye,ray,distance); hit.creature >= 0) {
            auto& target = creatures.creature(size_t(hit.creature));
            if (wild < 0) {
                wild = hit.creature;
                wildLife = target.wounds().life();
                blow(creatures.id(size_t(wild)),view.eye+ray*hit.distance,ray,shotForce);
            }
            target.hit(hit.part,shellHarm/float(std::size(spread)),Agent::Shot);
        } else if (hitActor >= 0) {
            const auto& actor = state.actors[hitActor];
            if (highest[hitActor] < 0.f) blow(bodyId(hitActor),view.eye+ray*distance,ray,shotForce);
            highest[hitActor] = std::max(highest[hitActor],view.eye.y+ray.y*distance-actor.feet.y);
            if (hitActor == Parasite && !nodule && vulnerable_ > 0.f) {
                const auto aimAt = actor.feet+up*.28f;
                const float range = glm::dot(aimAt-view.eye,ray);
                nodule = range > 0.f && range < solid.distance &&
                         lengthSquared(view.eye+ray*range-aimAt) <= .19f*.19f;
            }
        } else if (pellet == 0) {
            // Só o centro de uma carga sem contato com figuras causa dano estrutural.
            wall = solid;
            direction = ray;
            point = view.eye+ray*distance;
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
    if (wall.body == weakBody_ && weakBody_ >= 0 && !structureFailed_) {
        if (collapseGrace_ <= 0) {
            collapsePoint_ = point+direction*.025f;
            collapseGrace_ = 2.4f;
            weakWarned_ = true;
            watch_ = false;
            speed_ = 0;
            audio.effect(2,point);
            wallImpacts.push_back({point,-direction,false,false});
        }
        feedback_ = "O apoio estalou! Afaste-se da passagem entre o jantar e a lavanderia.";
    } else {
        const auto contact = point+direction*.015f;
        if (structural(player,wall.body,contact)) {
            impacts.push_back({contact});
            wallImpacts.push_back({contact,-direction,true,false});
            state.damaged = true;
            consequences_.markSiteImpact();
            if (lengthSquared(contact-money) < 1.f) consequences_.applyDamageSource(kP06ReserveSite, 4);
            feedback_ = "A carga atingiu a estrutura da casa.";
        }
    }
}

bool Case::structural(const Exploration& player, int body, glm::vec3 contact) const {
    if (body == -2) return true;
    if (body < room_.radiogram()+1) return false;
    const auto& b = player.body(body);
    if (b.top-b.bottom < .65f || std::min(b.half.x,b.half.y) > .30f) return false;
    return std::ranges::any_of(room_.zones,[&](const Zone& zone) {
        if (contact.y < zone.floor || contact.y >= zone.floor+3.f) return false;
        const auto offset = xz(contact)-glm::clamp(xz(contact),zone.low,zone.high);
        return glm::dot(offset,offset) <= .25f*.25f;
    });
}

void Case::breached(const Impact& impact, const View& view) {
    wallImpacts.push_back({impact.point,impact.normal,true,false});
    if (audio_) audio_->effect(2,impact.point);
    state.noise = 1.f;
    noises_.push_back({impact.point,1.f});
    state.breached = true;
    consequences_.markSiteImpact();
    if (lengthSquared(impact.point-money) < 1.f) consequences_.applyDamageSource(kP06ReserveSite,int(impact.destruction));
    if (lengthSquared(impact.point-view.eye) > 12.f*12.f) return;
    feedback_ = "Um golpe atingiu a estrutura da casa.";
    feedbackHold_ = 4.f;
}

void Case::advanceStructure(Exploration& player, const View& view, Audio& audio, float dt) {
    if (collapseGrace_ <= 0.f) return;
    collapseGrace_ = std::max(0.f,collapseGrace_-dt);
    if (collapseGrace_ > 0.f) return;
    impacts.push_back({collapsePoint_});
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
        braced_ = false;
        reloading_ = 0;
        feedback_ = "O impacto tirou seu fôlego. Saia do vão e procure vítimas.";
    }
    state.evacuated = true;
    for (int i : {frontDoor_,backDoor_}) if (i >= 0 && room_.collides(i)) {
        locked_[i] = 0;
        player.doors[i].open = true;
    }
}

void Case::notice(std::string_view text, float seconds) {
    notice_ = text;
    noticeHold_ = seconds;
}

void Case::advance(Exploration& player, View& view, Audio& audio, Incident& incident, float dt) {
    dt = std::clamp(dt,0.f,.1f);
    feedbackHold_ = std::max(0.f,feedbackHold_-dt);
    state.difficulty = tutorial_.difficulty;
    if (tutorial_.takeSkip()) {
        routePending_ = false;
        feedback_ = "Rota guiada encerrada. F5 grava o progresso.";
        feedbackHold_ = 6.f;
    }
    electronics_.setContext(inCab_, notebook_.visible(), clinicOpen_ || reportOpen_ || guideOpen_);
    electronics_.setMains(breakerOn_);
    if (request_ == Request::Save) {
        consumeHits(player,view); // Os golpes do quadro anterior entram no salvamento.
        save(player,view,incident.rubble.get());
        if (feedback_ == "Sessão salva.") ++saveRevision_;
    }
    else if (request_ == Request::Load) {
        electronics_.stopAudio(audio);
        load(player,view,incident);
        interview_ = false;
        interviewResident_ = 0;
        interviewSection_ = 0;
        interviewFocus_ = -1;
        interviewAnswer_.clear();
        stopVoice_ = false;
        inputCount_ = 0;
        view.mains = breakerOn_;
        electronics_.closePanel();
        noticeHold_ = 0.f; // aviso de blueprint não atravessa uma sessão carregada
        audio.feedback({},0.f);
        updatePrompt(player,view);
        cargoReach_ = nearCargo(view); // o carregamento muda a posição: o painel lê o valor novo
        updateCameraPlacement(player,view);
        request_ = Request::None;
        return;
    }
    request_ = Request::None;
    if (stopVoice_) {
        audio.voice(-1, {}, nullptr, 0.f);
        stopVoice_ = false;
    }
    view.mains = breakerOn_;
    cargoReach_ = nearCargo(view); // atualizado antes da pausa: o painel de inventário também lê este valor
    if (paused()) {
        audio.feedback({},0.f);
        updateCameraPlacement(player,view);
        return;
    }
    consumeHits(player, view);
    for (std::size_t i = 0; i < inputCount_; ++i) act(player,view,audio,inputs_[i]);
    inputCount_ = 0;
    if (noticeHold_ > 0.f) { // o aviso do blueprint vence as teclas deste quadro
        feedback_ = std::move(notice_);
        feedbackHold_ = std::exchange(noticeHold_,0.f);
    }
    // Socorro em duas etapas: as consequências conduzem; soterrado, o jogador se liberta segurando E.
    const bool fieldBlocked = interview_ || electronics_.windowOpen() || cameras_.monitorOpen() ||
        clinicOpen_ || reportOpen_ || guideOpen_ || notebook_.editing();
    if (clinic_.buried()) {
        if (!fieldBlocked && holdingE_) clinic_.selfRescue(dt, true);
    } else if (!fieldBlocked && !inCab_ && holdingE_ && !player.focused() && player.trigger < 0 &&
        player.evidence < 0 && !(player.target >= 0 && player.target < room_.doors)) {
        const int casualty = casualtyAimed(view);
        if (casualty >= 0) consequences_.beginRescue(casualty, true, dt);
    }
    if (rubbleRequest_) {
        rubbleRequest_ = false;
        const auto equipped = inventory_.equipped();
        if (incident.clear(view)) {
            tutorial_.complete(Tutorial::Lesson::Rubble);
            const auto ahead = normal(view.forward);
            player.used(Handling::Take,{view.eye+ahead*std::min(player.gaze(view,2.4f),2.4f),-ahead});
        }
        else if (equipped && !toolHasFunction(*equipped)) {
            feedback_ = std::string(toolSpec(*equipped).name) + ": ainda não funciona nesta versão.";
            feedbackHold_ = 6.f;
        }
    }
    if (stopVoice_) {
        audio.voice(-1, {}, nullptr, 0.f);
        stopVoice_ = false;
    }
    view.mains = breakerOn_;
    electronics_.setMains(breakerOn_);
    if (watch_ && ((!inCab_ && !atWatchPoint(view,2.3f)) || alertTime_ > 0.f ||
        consequences_.caseBusy() || clinic_.busy())) {
        watch_ = false;
        speed_ = 0;
    }
    float passed = dt*(watch_ ? speeds[speed_] : 1.f);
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
    if (reloading_ > 0.f) {
        reloading_ -= dt;
        if (reloading_ <= 0.f) {
            reloading_ = 0.f;
            const int count = std::min(magazine-loaded_,reserve_);
            loaded_ += count;
            reserve_ -= count;
            feedback_ = "Espingarda carregada.";
            feedbackHold_ = 6.f;
        }
    }
    // Estamina no lugar do fôlego: a clínica acumula esforço e recuperação do jogador.
    clinic_.setStamina(clinic_.stamina() + clinic_.staminaDelta(dt, braced_ || player.effort > .5f));
    if (clinic_.stamina() <= 0.f) braced_ = false;
    if (player.effort > 0.f) clinic_.exert(dt, .4f*player.effort, player.effort, .35f*player.effort);
    advanceReception(player,view,dt);
    for (int i = 0; i < room_.doors; ++i)
        if (player.doors[i].angle > .05f) sealed_[i] = 0;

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
    advanceStructure(player,view,audio,dt);
    if (spec_.venn()) feedConsequences(player, view);
    state.baneAway = !clinic_.canBeAttacked(inCab_);
    clinic_.setExternalBusy(electronics_.windowOpen() || cameras_.monitorOpen() || interview_ || notebook_.editing());
    clinic_.setFieldFocused(!player.focused());
    const auto tick = clinic_.advance(dt, passed*clockScale, clinic_.atHome(), false,
                                      player.effort > 0.f,
                                      inventory_.equipped().has_value() || consequences_.caseBusy() ||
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
    electronics_.advance(incident.acoustics, view, state, audio, dt, breakerOn_);
    if (state.feedback > 0.f)
        electronics_.recordEvent(Devices::CueKind::Microphone, loudest_, state.feedback, "Microfonia");
    electronics_.recordEvent(Devices::CueKind::Breath, view.eye,
        clinic_.breathVolume(player.effort > 0.f, clinic_.busy(),
                             clinic_.atHome() || cameras_.monitorOpen() || electronics_.windowOpen()),
        "Respiração");
    if (spec_.venn() && bug.alive) electronics_.recordEvent(Devices::CueKind::Parasite, bug.feet, bug.visible ? .8f : .55f, "Parasita");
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
    const bool armedTrap = trapped_ > 0.f;
    sample(view,audio);
    if (!armedTrap && trapped_ > 0.f) audio.effect(3,trapHold_);
    // Desfecho e pagamento vêm das consequências; o tutorial observa o contexto do campo.
    if (const auto current = spec_.venn() ? consequences_.evaluateOutcome() : venn::Outcome{};
        current.result != P06Result::Open) {
        const auto mapped = current.result == P06Result::Success ? Outcome::Success :
                            current.result == P06Result::Partial ? Outcome::Partial : Outcome::Failure;
        if (outcome_ != mapped) {
            watch_ = false;
            speed_ = 0;
            feedback_ = mapped == Outcome::Failure ? "Contrato encerrado sem sucesso. Consulte o Relatório. [F6]"
                     : mapped == Outcome::Partial ? "Daren sobreviveu, mas houve perdas. Consulte o Relatório. [F6]"
                                                  : "Daren está a salvo. Consulte o Relatório. [F6].";
            feedbackHold_ = 6.f;
            outcome_ = mapped;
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
        if (inventoryOpen_) tutorial_.completeAction(Tutorial::Action::HomeKit);
    }
    advanceRoute();
    if (clinic_.takeDefeat()) {
        clinicOpen_ = false;
        state.elapsed += Clinic::defeatGameSeconds / clockScale;
        consequences_.advanceDefeat();
        tutorial_.setPending(Tutorial::Lesson::Defeat, true);
    }
    if (clinic_.takeStartRequest()) {
        stowTool();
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
    updateCameraPlacement(player,view);
}
}
