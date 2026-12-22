#include "case.hpp"
#include "devices.hpp"
#include "audio.hpp"
#include "behavior.hpp"
#include "dialogue.hpp"
#include "exploration.hpp"
#include "incident.hpp"
#include "renderer.hpp"

#include <algorithm>
#include <cmath>
#include <string_view>

namespace venn {
namespace dialogue {
#include <dialogue.inc>
}

namespace {
constexpr float day = 86400.f;
constexpr float hour = 3600.f;
constexpr float flightTime = .42f;
constexpr float speeds[]{1.f, 12.f, 60.f, 240.f};
constexpr glm::vec3 up{0, 1, 0};
constexpr glm::vec3 sofa{.65f,1.10f,.89f}; // Ponto de alcance acima do assento para não bloquear a linha de visão.
constexpr glm::vec3 money{1.4f, 1.0f, 1.7f};
constexpr float heights[]{1.62f, 1.76f, 1.63f, 1.23f, .43f};
constexpr float actorRadius[]{.28f, .31f, .26f, .24f, .33f};
constexpr int magazine = 4;
constexpr glm::vec3 cabEye{1.25f,1.48f,-5.19f}, cabStep{2.95f,0,-4.15f};
constexpr float aimCone = .92f; // Cone de mira (~23°) para TV, amplificador e gravador.

float lengthSquared(glm::vec3 v) { return glm::dot(v,v); }
glm::vec2 xz(glm::vec3 v) { return {v.x,v.z}; }
glm::vec3 normal(glm::vec3 v, glm::vec3 fallback = {0,0,1}) {
    const float squared = lengthSquared(v);
    return squared > 1e-8f ? v/std::sqrt(squared) : fallback;
}
float daySecond(float clock) { return std::fmod(clock,day); }
glm::vec3 midpoint(const Body& b) { return {b.center.x,(b.bottom+b.top)*.5f,b.center.y}; }
glm::vec3 center(const Actor& a, int i) { return a.feet + up*(.59f*heights[i]); }

struct BoxHit { float distance; glm::vec3 normal{}; };
BoxHit rayBox(glm::vec3 from, glm::vec3 direction, glm::vec3 low, glm::vec3 high, float limit) {
    float enter = 0, leave = limit;
    glm::vec3 face{};
    for (int axis = 0; axis != 3; ++axis) {
        if (std::abs(direction[axis]) < 1e-7f) {
            if (from[axis] < low[axis] || from[axis] > high[axis]) return {limit};
            continue;
        }
        const auto a = (low[axis]-from[axis])/direction[axis];
        const auto b = (high[axis]-from[axis])/direction[axis];
        if (std::min(a,b) > enter) {
            enter = std::min(a,b);
            face = glm::vec3(0);
            face[axis] = a < b ? -1.f : 1.f;
        }
        leave = std::min(leave,std::max(a,b));
        if (enter > leave) return {limit};
    }
    return {enter,face};
}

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

Case::Case(const Room& room, const OccurrenceSpec& spec)
    : startSeconds(float(spec.clock) / 3600.f), criticalSeconds(24.f * 3600.f / clockScale),
      agreedPayment(spec.payment),
      room_(room), spec_(spec), traceCollected_(spec.traces.size()),
      occurrenceId_(newOccurrenceId()),
      tailgate_(spec.deposit ? spec.deposit->position : glm::vec3{}),
      breaker_(spec.breaker ? *spec.breaker : glm::vec3{}),
      bed_{5.22f,3.48f,10.94f}, pipe_{5.31f,2.87f,11.32f},
      weakWall_{5.25f,1.45f,8.70f}, locked_(room.doors), sealed_(room.doors),
      // Carga da VIG-001: caçamba {câmera 3, sensor 2, gravador 1, microfone 1, UV 1, térmica 1, kit 0}; na mão, o kit; 1 armadilha; martelo.
      inventory_(startingLoadout) {
    if (!spec_.venn()) {
        for (int i = 0; i < Parasite; ++i) {
            state.actors[i].visible = false;
            state.actors[i].alive = true;
        }
        state.actors[Parasite].visible = false;
        state.actors[Parasite].alive = true;
        inCab_ = spec_.cab;
        medical_ = spec_.medical;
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
    frontDoor_ = nearestDoor({4.03f,1,-.73f});
    backDoor_ = nearestDoor({3.65f,1,13.25f});
    for (int i : {frontDoor_,backDoor_}) if (i >= 0) locked_[i] = 1;
    rebuild();
    devices_.reserve(5);
    samples_.reserve(maximumSamples);
    feedback_ = spec_.notice;
}

void Case::rebuild() {
    const auto& room = room_;
    weakBody_ = -1;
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

Case::RayHit Case::solidHit(const Exploration& player, glm::vec3 origin, glm::vec3 direction, float limit) const {
    RayHit nearest{limit};
    for (int i = 0; i < int(room_.bodies.size()); ++i) {
        if (!room_.collides(i)) continue;
        const auto& b = player.body(i);
        const auto delta = xz(origin)-b.center;
        const glm::vec2 side{-b.axis.y,b.axis.x};
        const auto move = xz(direction);
        const auto hit = rayBox({glm::dot(delta,b.axis),origin.y,glm::dot(delta,side)},
                                {glm::dot(move,b.axis),direction.y,glm::dot(move,side)},
                                {-b.half.x,b.bottom,-b.half.y},{b.half.x,b.top,b.half.y},nearest.distance);
        if (hit.distance < nearest.distance) {
            const auto face = b.axis*hit.normal.x+side*hit.normal.z;
            nearest = {hit.distance,{face.x,hit.normal.y,face.y},i};
        }
    }
    for (const auto& slab : room_.slabs) {
        const auto hit = rayBox(origin,direction,{slab.low.x,slab.bottom,slab.low.y},
                                {slab.high.x,slab.top,slab.high.y},nearest.distance);
        if (hit.distance < nearest.distance) nearest = {hit.distance,hit.normal,-2};
    }
    if (direction.y < -1e-6f && origin.y > 0) {
        const float ground = -origin.y/direction.y;
        if (ground < nearest.distance) nearest = {ground,up,-3};
    }
    return nearest;
}

bool Case::at(const View& view, glm::vec3 point, float range) const {
    return lengthSquared(point-view.eye) <= range*range && lineOfSight(room_,view,view.eye,point);
}

bool Case::nearCargo(const View& view) const {
    return at(view,tailgate_,cargoRange);
}

int Case::nearbyResident(const View& view, float range) const {
    int nearest = -1;
    float best = range*range;
    for (int i = 0; i < Parasite; ++i) {
        const auto& a = state.actors[i];
        const auto point = center(a,i);
        const auto distance = lengthSquared(view.eye-point);
        if (distance < best && a.alive && a.visible &&
            lineOfSight(room_,view,view.eye,point)) {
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
        const auto& care = trauma_[i];
        if (!body.alive || care.deadline <= 0.f || care.stabilized) continue;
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
    return interview_ || electronics_.pointerOpen() || cameras_.monitorOpen();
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
    cameras_.capture(renderer, view, state, clock, !notebook_);
}

void Case::updateCameraPlacement(const Exploration& player, const View& view) {
    std::vector<CameraSurveillance::Placement> installed;
    installed.reserve(devices_.size());
    for (const Device& device : devices_) {
        if (device.kind == DeviceKind::Camera)
            installed.push_back({device.position, device.forward});
    }
    cameras_.reconcile(installed);

    const bool canPreview = !inCab_ && !notebook_ && !help_ && !finished() &&
                            inventory_.equipped() == Tool::Camera && inventory_.inHand(Tool::Camera) > 0;
    if (!canPreview) {
        cameras_.setPreview(false, {});
        return;
    }
    const glm::vec3 direction = normal(view.forward);
    const RayHit hit = solidHit(player, view.eye, direction, 2.6f);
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
        notebook_ = !notebook_;
        inventoryOpen_ = false;
        inputCount_ = 0;
        if (notebook_) {
            electronics_.closePanel();
            cameras_.closeMonitor();
        }
        return;
    case SDL_SCANCODE_TAB:
        // Inventário e caderno não ficam abertos juntos: abrir um fecha o outro.
        inventoryOpen_ = !inventoryOpen_;
        notebook_ = false;
        inputCount_ = 0;
        if (inventoryOpen_) {
            electronics_.closePanel();
            cameras_.closeMonitor();
        }
        return;
    case SDL_SCANCODE_F2: help_ = !help_; return;
    case SDL_SCANCODE_F5: request_ = Request::Save; return;
    case SDL_SCANCODE_F9: request_ = Request::Load; return;
    default: break;
    }
    // Com o inventário aberto, as teclas do mundo ficam paradas (Tab e N já foram tratados).
    if (inventoryOpen_) return;
    if (!notebook_) {
        if (cameras_.monitorOpen() && cameras_.key(int(key))) return;
        if (electronics_.key(int(key))) return;
        if (electronics_.windowOpen()) return;
        if (cameras_.key(int(key))) return;
    }
    if (cameras_.monitorOpen()) return;
    if (!notebook_) {
        switch (key) {
        case SDL_SCANCODE_I: case SDL_SCANCODE_J: case SDL_SCANCODE_O:
        case SDL_SCANCODE_0: case SDL_SCANCODE_P:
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
        return;
    }
    const int count = int(Evidence::Count);
    switch (key) {
    case SDL_SCANCODE_PAGEUP:
    case SDL_SCANCODE_PAGEDOWN:
        notebookPage_ = uint8_t((notebookPage_+(key == SDL_SCANCODE_PAGEUP ? 4 : 1))%5);
        break;
    case SDL_SCANCODE_UP:
    case SDL_SCANCODE_DOWN: {
        notebookPage_ = 1;
        const int step = key == SDL_SCANCODE_UP ? -1 : 1;
        int index = focusedEvidence_ >= 0 ? focusedEvidence_ : step > 0 ? count-1 : 0;
        for (int n = 0; n < count; ++n) {
            index = (index+count+step)%count;
            if (evidence_ & (1u<<index)) { focusedEvidence_ = index; break; }
        }
        break;
    }
    case SDL_SCANCODE_LEFT:
    case SDL_SCANCODE_RIGHT:
        notebookPage_ = 2;
        if (!samples_.empty()) sampleCursor_ = std::clamp(sampleCursor_ + (key == SDL_SCANCODE_LEFT ? -1 : 1),
                                                           0,int(samples_.size())-1);
        break;
    case SDL_SCANCODE_RETURN:
    case SDL_SCANCODE_KP_ENTER: {
        notebookPage_ = 1;
        if (focusedEvidence_ < 0 || focusedEvidence_ >= count || !(evidence_ & (1u<<focusedEvidence_))) break;
        const int other = selectedEvidence_;
        selectedEvidence_ = -1;
        if (other < 0) { selectedEvidence_ = focusedEvidence_; break; }
        if (other == focusedEvidence_) break;
        const auto first = Evidence(std::min(other,focusedEvidence_));
        const auto second = Evidence(std::max(other,focusedEvidence_));
        if (std::ranges::none_of(links_,[&](const Link& link) { return link.first == first && link.second == second; }))
            links_.push_back({first,second});
        break;
    }
    case SDL_SCANCODE_BACKSPACE:
        notebookPage_ = 1;
        if (selectedEvidence_ >= 0) selectedEvidence_ = -1;
        else if (!links_.empty()) links_.pop_back();
        break;
    case SDL_SCANCODE_H:
        notebookPage_ = 2;
        feedbackHold_ = 6.f;
        if (sampleCursor_ >= 0 && sampleCursor_ < int(samples_.size())) {
            const auto& s = samples_[sampleCursor_];
            if (s.kind != DeviceKind::Camera) feedback_ = "Só registros de câmera podem ser arquivados no Álbum.";
            else if (album_.size() == maximumSamples) feedback_ = "Álbum cheio.";
            else if (std::ranges::none_of(album_,[&](const Sample& other) {
                return s.elapsed == other.elapsed && s.origin == other.origin && s.actor == other.actor;
            })) {
                album_.push_back(s);
                feedback_ = "Registro de enquadramento arquivado no Álbum.";
            } else feedback_ = "Registro já arquivado.";
        }
        break;
    default: break;
    }
}

void Case::placeTrap(const Exploration& player, const View& view) {
    const auto existing = std::ranges::find_if(devices_,[&](const Device& d) {
        return d.kind == DeviceKind::Trap && aiming(view,d.position,2.f,.89f) && at(view,d.position,2.f);
    });
    if (existing != devices_.end()) {
        devices_.erase(existing);
        inventory_.returnTrap();
        feedback_ = "Armadilha recolhida; volta ao estoque.";
        return;
    }
    const auto direction = normal(view.forward);
    const auto hit = solidHit(player,view.eye,direction,2.6f);
    if (hit.distance >= 2.6f || hit.distance < .15f || std::abs(hit.normal.y) >= .5f) {
        feedback_ = "Mire numa parede próxima para armar a armadilha.";
        return;
    }
    // Consome antes de pôr a armadilha: sem estoque, nada é criado.
    const Refusal refusal = inventory_.consumeTrap();
    if (refusal != Refusal::None) { feedback_ = std::string(refusalText(refusal)); return; }
    glm::vec3 facing = hit.normal;
    facing.y = 0.f;
    devices_.push_back({DeviceKind::Trap,view.eye+direction*hit.distance+hit.normal*.08f,normal(facing),0.f,false});
    feedback_ = "Armadilha armada. Só dispara se a criatura passar pelo dispositivo.";
}

void Case::release(SDL_Scancode scancode) {
    if (scancode == SDL_SCANCODE_E) holdingE_ = false;
}

bool Case::escape() {
    if (inCab_) return false;
    // Uma coisa por toque: painel, inventário, caderno, monitor, foto; só depois a ferramenta.
    if (electronics_.windowOpen()) { electronics_.closePanel(); return true; }
    if (inventoryOpen_) { inventoryOpen_ = false; return true; }
    if (notebook_) { notebook_ = false; return true; }
    if (cameras_.monitorOpen()) { cameras_.closeMonitor(); return true; }
    if (cameras_.photoMode() && cameras_.key(int(SDL_SCANCODE_ESCAPE))) return true;
    if (inventory_.equipped()) { stowTool(); return true; }
    return false;
}

void Case::settleRecorder() {
    constexpr auto slot = std::size_t(Tool::Recorder);
    const bool out = inventory_.inHand(Tool::Recorder) + inventory_.inDepot(Tool::Recorder) <
                     startingLoadout.hand[slot] + startingLoadout.depot[slot];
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
    evidence_ |= 1u << index;
    if (focusedEvidence_ < 0) focusedEvidence_ = index;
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

bool Case::interviewTermsMatch(const char* title) const {
    if (!title) return false;
    // Tabela tópico->termos copiada de Unity OccurrenceCastAuthoring.evidenceTopics.
    struct Rule { const char* topic; std::array<const char*, 4> terms; int count; };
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
    for (const auto& rule : rules) {
        if (std::string_view(rule.topic) != title) continue;
        const auto matches = [&](std::string_view text) {
            for (int i = 0; i < rule.count; ++i)
                if (text.find(rule.terms[std::size_t(i)]) != std::string_view::npos) return true;
            return false;
        };
        for (int i = 0; i < int(Evidence::Count); ++i) {
            if (!(evidence_ & (1u << i))) continue;
            if (matches(evidenceTitles[i]) || matches(evidenceNotes[i])) return true;
        }
        const auto sampleMatches = [&](const Sample& frame) {
            if (matches(deviceNames[int(frame.kind)])) return true;
            if (frame.actor >= 0 && frame.actor < ActorCount && matches(speakers[frame.actor])) return true;
            return false;
        };
        if (std::ranges::any_of(samples_, sampleMatches) || std::ranges::any_of(album_, sampleMatches)) return true;
        return matches("Sem movimento identificado nesta leitura.") || matches("Movimento sem identificação");
    }
    return false;
}

bool Case::interviewTopicVisible(int resident, const dialogue::Topic& topic) const {
    if (!topic.line || int(topic.line->actor) != resident) return false;
    const std::string_view section(topic.section ? topic.section : "");
    if (section == interviewSectionName(int(Section::Photo))) return !album_.empty();
    if (section == interviewSectionName(int(Section::After))) return interviewAfterUnlocked();
    if (section == interviewSectionName(int(Section::Evidence))) return interviewTermsMatch(topic.title);
    return true;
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

bool Case::openInterview(int resident) {
    feedbackHold_ = 6.f;
    if (resident < 0 || resident >= Parasite) return false;
    if (inCab_) {
        feedback_ = "Desembarque para entrevistar os moradores. [E]";
        return false;
    }
    if (!state.actors[resident].alive) {
        feedback_ = "Sem sinais de vida.";
        return false;
    }
    const auto& care = trauma_[resident];
    if (care.buried || (care.deadline > 0.f && !care.stabilized)) {
        feedback_ = "Esse morador precisa de socorro, não de perguntas. Segure [E].";
        return false;
    }
    if (talkRemaining_ > 0.f) {
        feedback_ = "Aguarde a pessoa terminar de falar.";
        return false;
    }
    if (resident == Daren && state.critical && !state.rescued) {
        feedback_ = "Daren mal responde. O estado crítico não é um óbito.";
        return false;
    }
    stopTalking();
    interview_ = true;
    interviewResident_ = uint8_t(resident);
    if (interviews_[resident] < 255) ++interviews_[resident];
    interviewAnswer_.clear();
    inputCount_ = 0;
    // Falas exclusivas nativas preservam os casos antigos na abertura.
    const bool maraWorkPending = resident == Mara && !state.actors[Daren].alive &&
                                 !(evidence_ & (1u << int(Evidence::Work)));
    const bool darenRecovering = resident == Daren && state.rescued && state.elapsed < recoveredAt_;
    const bool after = interviewAfterUnlocked() &&
                       interviewHasSection(resident, interviewSectionName(int(Section::After)));
    const int section = after ? int(Section::After) : int(Section::Report);
    interviewSection_ = uint8_t(section);
    interviewFocus_ = maraWorkPending || darenRecovering ? -1 :
                      interviewTopicCount(resident, section) > 0 ? 0 : -1;
    if (maraWorkPending) sayLine(dialogue::maraWork, "Obra de Daren");
    else if (darenRecovering) sayLine(dialogue::darenWork, "O turno na obra");
    else if (const dialogue::Topic* first = interviewTopicAt(resident, section, 0))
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

void Case::updatePrompt(const Exploration& player, const View& view) {
    prompt_ = nullptr;
    if (!spec_.venn()) {
        for (std::size_t i = 0; i < spec_.traces.size(); ++i)
            if (!traceCollected_[i] && aiming(view, spec_.traces[i].position, 2.85f, .82f) &&
                at(view, spec_.traces[i].position, 2.85f)) {
                prompt_ = "[O] Registrar vestígio";
                break;
            }
        return;
    }
    if (collapseGrace_ > 0) prompt_ = "Estrutura cedendo; recue do vão!";
    else if (inCab_) prompt_ = "[E] Desembarcar   [X] Vigiar";
    else if (lengthSquared(view.eye-(cabStep+up)) < 2.2f) prompt_ = "[E] Reembarcar";
    else if (aid_ >= 0) prompt_ = "Socorro em andamento; segure [E] e permaneça junto ao morador.";
    else if (!supplied_ && nearCargo(view)) prompt_ = "[J] Retirar equipamento na caçamba";
    else if (frontDoor_ >= 0 && visit_ == DoorVisit::Waiting && player.target == frontDoor_)
        prompt_ = "[I] Bater à porta";
    else if (!aimedDevice(electronics_,view,venn::DeviceKind::Television,2.4f).empty())
        prompt_ = "[E] Televisão   [F4] Aparelhos";
    else if (!amplifierNear(view,2.15f).empty())
        prompt_ = "[T] Painel do amplificador   [Q] Microfonia";
    else if (!aimedDevice(electronics_,view,venn::DeviceKind::Recorder,2.f).empty())
        prompt_ = "[E] Gravador de fita";
    else if (at(view,breaker_,1.8f)) prompt_ = "[B] Disjuntor";
    else if (nearbyResident(view,1.8f) >= 0) prompt_ = "[I] Conversar   [E] Segurar para socorrer";
    else if (!electronics_.carried(venn::DeviceKind::Amplifier).empty() && !player.focused() && player.trigger < 0 && player.evidence < 0 &&
             (player.target < 0 || player.target >= room_.doors))
        prompt_ = "[E] Apoiar a caixa onde mirar";
    else if (player.target == weakBody_ && weakBody_ >= 0 && !structureFailed_)
        prompt_ = "Apoio trincado entre o jantar e a lavanderia. Um impacto pode fazê-lo ceder.";
    if (!prompt_ && electronics_.windowOpen()) prompt_ = electronics_.prompt();
}

void Case::act(Exploration& player, View& view, Audio& audio, SDL_Scancode key) {
    feedbackHold_ = 6.f;
    const bool byCab = lengthSquared(view.eye-(cabStep+up)) < 2.2f;
    const bool atWatch = inCab_ || at(view,sofa,2.15f);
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
        view.eye = inCab_ ? cabEye : cabStep+up*player.standing;
        view.zoom = 1.f;
        player.aim(view);
        feedback_ = inCab_ ? "Na cabine, continue a vigília ou ajuste o horário. [X]"
                           : "Na calçada, contorne o canteiro. A caçamba fica na outra ponta da F-1000.";
        return;
    }
    if (inCab_ && key != SDL_SCANCODE_X && key != SDL_SCANCODE_V &&
        key != SDL_SCANCODE_LEFTBRACKET && key != SDL_SCANCODE_RIGHTBRACKET) {
        feedback_ = "Desembarque para usar o equipamento ou abordar a família. [E]";
        return;
    }
    switch (key) {
    case SDL_SCANCODE_I: {
        if (!spec_.venn()) {
            if (finished() && payout_ && !received_) collectPayment(false);
            else if (finished() && received_) feedback_ = "O contrato não será pago novamente.";
            else feedback_ = "Feche o caderno e registre os vestígios para receber o pagamento.";
            break;
        }
        if (frontDoor_ >= 0 && player.target == frontDoor_ && visit_ == DoorVisit::Waiting &&
            state.actors[Mara].alive) {
            visit_ = DoorVisit::Knocked;
            doorWait_ = 1.35f;
            audio.effect(0,midpoint(room_.bodies[frontDoor_]));
            feedback_ = "Você bateu. Aguarde Mara abrir a porta.";
            break;
        }
        const int person = nearbyResident(view,2.25f);
        const auto& maraCare = trauma_[Mara];
        const bool canPay = person == Mara && !maraCare.buried &&
            (maraCare.deadline <= 0.f || maraCare.stabilized);
        const bool transfer = !state.actors[Mara].alive && structureFailed_;
        if (finished() && payout_ && !received_ &&
            (transfer || canPay || (!state.actors[Mara].alive && at(view,money,2.f)))) {
            collectPayment(transfer);
            break;
        }
        if (person < 0) { feedback_ = "Aproxime-se da porta da frente ou de quem quer ouvir."; break; }
        if (talkRemaining_ > 0.f) { feedback_ = "Aguarde a pessoa terminar de falar."; break; }
        if (trauma_[person].buried || (trauma_[person].deadline > 0.f && !trauma_[person].stabilized)) {
            feedback_ = "Esse morador precisa de socorro, não de perguntas. Segure [E].";
            break;
        }
        openInterview(person);
        break;
    }
    case SDL_SCANCODE_J:
        if (supplied_) feedback_ = "O equipamento do contrato já foi retirado.";
        else if (!nearCargo(view)) feedback_ = "O equipamento está na caçamba, do outro lado da rua.";
        else {
            supplied_ = true;
            reserve_ = 12;
            medical_ += 2;
            // Câmeras e sensores da caçamba vão para a mão até o limite; a armadilha fica na caçamba.
            for (const Tool tool : {Tool::Camera, Tool::Sensor})
                while (inventory_.inDepot(tool) > 0 && inventory_.withdraw(tool) == Refusal::None) {}
            settleRecorder();
            feedback_ = "Espingarda descarregada, cartuchos, material de socorro, câmeras e sensores na mão. A armadilha segue na caçamba.";
        }
        break;
case SDL_SCANCODE_0: {
    if (!supplied_) { feedback_ = "Retire o equipamento junto à caçamba. [J]"; break; }
    const Refusal refusal = inventory_.equip(Tool::Shotgun);
    if (refusal != Refusal::None) { feedback_ = std::string(refusalText(refusal)); break; }
    feedback_ = std::string(toolSpec(Tool::Shotgun).name);
    break;
}
    case SDL_SCANCODE_O: {
        if (!spec_.venn()) {
            for (std::size_t i = 0; i < spec_.traces.size(); ++i) {
                if (traceCollected_[i]) continue;
                const auto& trace = spec_.traces[i];
                if (aiming(view, trace.position, 2.85f, .82f) && at(view, trace.position, 2.85f)) {
                    traceCollected_[i] = 1;
                    feedback_ = trace.title + " — " + trace.note;
                    feedbackHold_ = 6.f;
                    break;
                }
            }
            break;
        }
        struct Site { glm::vec3 point; Evidence evidence; };
        const auto& creature = state.actors[Parasite];
        const Site sites[]{
            {{1.84f,1.87f,-.60f},Evidence::Clock}, {pipe_,Evidence::Laundry}, {bed_,Evidence::Bed}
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
        if (observed == Evidence::Count && creature.visible && aiming(view,trace,2.85f,.82f) &&
            at(view,trace,2.85f)) {
            if (!creature.alive) observed = Evidence::Body;
            else if (state.expelled || clock >= 23*hour || clock < 6*hour) observed = Evidence::Trail;
        }
        for (const Site& site : sites) {
            if (observed != Evidence::Count) break;
            if (site.evidence == Evidence::Laundry && structureFailed_) continue;
            if (aiming(view,site.point,2.85f,.82f) && at(view,site.point,2.85f)) observed = site.evidence;
        }
        if (observed != Evidence::Count) {
            addEvidence(observed);
            feedback_ = evidenceTitles[int(observed)];
            feedback_ += " — ";
            feedback_ += evidenceNotes[int(observed)];
        } else feedback_ = "Aproxime-se e mire no vestígio: relógio da sala, teto da lavanderia ou junto à cama do casal.";
        break;
    }
    case SDL_SCANCODE_P: {
        // P instala ou recolhe a câmera ou o sensor equipado; a armadilha fica com Y.
        const std::optional<Tool> equipped = inventory_.equipped();
        if (equipped != Tool::Camera && equipped != Tool::Sensor) { feedback_ = "Equipe uma câmera ou um sensor antes de instalar."; break; }
        const Tool tool = *equipped;
        const DeviceKind kind = tool == Tool::Camera ? DeviceKind::Camera : DeviceKind::Sensor;
        const auto existing = std::ranges::find_if(devices_,[&](const Device& d) {
            return d.kind == kind && aiming(view,d.position,2.f,.89f) && at(view,d.position,2.f);
        });
        if (existing != devices_.end()) {
            devices_.erase(existing);
            inventory_.recover(tool);
            settleRecorder();
            feedback_ = "Dispositivo recolhido; os registros existentes foram mantidos.";
            break;
        }
        const auto direction = normal(view.forward);
        const auto hit = solidHit(player,view.eye,direction,2.6f);
        if (hit.distance >= 2.6f || hit.distance < .15f) { feedback_ = "Mire numa superfície próxima para fixar o equipamento."; break; }
        // Consome antes de pôr o aparelho: sem unidade na mão, nada é criado.
        const Refusal refusal = inventory_.consume(tool);
        if (refusal != Refusal::None) { feedback_ = std::string(refusalText(refusal)); break; }
        settleRecorder();
        glm::vec3 facing = std::abs(hit.normal.y) < .5f ? hit.normal : direction;
        facing.y = 0.f;
        devices_.push_back({kind,view.eye+direction*hit.distance+hit.normal*.08f,normal(facing),0.f,false});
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
        feedback_ = sealed_[door] ? "Fresta vedada. A fita sai quando a porta abrir." : "Vedação removida.";
        break;
    }
    case SDL_SCANCODE_B:
        if (!at(view,breaker_,1.85f)) feedback_ = "O disjuntor fica na entrada da lavanderia, à direita de quem entra.";
        else {
            breakerOn_ = !breakerOn_;
            feedback_ = breakerOn_ ? "Rede da casa religada." : "Disjuntor desligado. A lanterna continua disponível.";
        }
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
        // O que está na mira tem prioridade; aparelho e item na mão só respondem sem alvo.
        if (inCab_ || player.focused() || player.trigger >= 0 || player.evidence >= 0 ||
            (player.target >= 0 && player.target < room_.doors)) break;
        if (casualtyAimed(view) >= 0) break; // o socorro lê holdingE_ no advance
        auto device = aimedDevice(electronics_,view,venn::DeviceKind::Television,2.4f);
        if (device.empty()) device = aimedDevice(electronics_,view,venn::DeviceKind::Recorder,2.f);
        if (device.empty()) device = electronics_.carried(venn::DeviceKind::Recorder);
        if (!device.empty()) electronics_.openPanelFor(device);
        else if (const auto box = electronics_.carried(venn::DeviceKind::Amplifier); !box.empty()) {
            const auto direction = normal(view.forward);
            const auto hit = solidHit(player,view.eye,direction,2.4f);
            auto base = view.eye+direction*hit.distance;
            bool found = hit.distance >= .15f && hit.distance < 2.4f;
            if (found && hit.normal.y < .5f) { // numa parede, a caixa desce até o piso em frente a ela
                base += hit.normal*.24f;
                const float drop = solidHit(player,base,-up,3.f).distance;
                found = drop < 3.f;
                base -= up*drop;
            }
            if (!found) feedback_ = "Mire numa superfície próxima para apoiar a caixa.";
            else {
                electronics_.placeAmplifier(box,base);
                feedback_ = "Caixa e microfone apoiados. [Q] arma ou interrompe a microfonia.";
            }
        } else rubbleRequest_ = true; // sem outro uso, E pede a retirada do escombro em repouso
        break;
    }
    case SDL_SCANCODE_T:
        if (!inCab_)
            if (const auto box = amplifierNear(view,2.15f); !box.empty()) electronics_.openPanelFor(box);
        break;
    case SDL_SCANCODE_L: {
        const int door = player.target;
        if (door < 0 || door >= room_.doors) break;
        if (player.doors[door].angle > .03f || player.doors[door].open) {
            feedback_ = "Mire numa porta encostada para preparar o acesso.";
            break;
        }
        locked_[door] ^= 1u;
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
        if (finished() || inventory_.equipped() != Tool::Shotgun || aid_ >= 0) break;
        if (reserve_ <= 0) feedback_ = "Não restam cartuchos de reserva.";
        else if (loaded_ == magazine) feedback_ = "Espingarda carregada.";
        else if (reloading_ <= 0.f) {
            reloading_ = 1.6f;
            braced_ = false;
            feedback_ = "Recarregando; aguarde.";
        }
        break;
    case SDL_SCANCODE_Z:
        if (inventory_.equipped() == Tool::Shotgun && reloading_ <= 0 && aid_ < 0) {
            braced_ = !braced_ && breath_ > .10f;
            feedback_ = braced_ ? "Mira firme por pouco tempo; solte para recuperar o fôlego." : "Respiração livre.";
        }
        break;
    case SDL_SCANCODE_RETURN:
    case SDL_SCANCODE_KP_ENTER:
        if (!finished() && inventory_.equipped() == Tool::Shotgun && aid_ < 0) strike(player,view,audio);
        break;
    case SDL_SCANCODE_LEFTBRACKET:
    case SDL_SCANCODE_RIGHTBRACKET: {
        const int adjustment = key == SDL_SCANCODE_LEFTBRACKET ? -3600 : 3600;
        watchTarget_ = (watchTarget_+86400+adjustment)%86400;
        break;
    }
    case SDL_SCANCODE_X:
        if (watch_) { watch_ = false; speed_ = 0; feedback_ = "Vigília encerrada; tempo normal."; }
        else if (atWatch && aid_ < 0) { watch_ = true; feedback_ = "Vigília em curso. [V] muda a velocidade; [ ] mudam o horário alvo."; }
        else feedback_ = "Para vigiar, pare junto ao sofá da sala ou volte à F-1000.";
        break;
    case SDL_SCANCODE_V:
        if (watch_) speed_ = (speed_+1)%4;
        else feedback_ = "Comece uma vigília junto ao sofá ou à F-1000. [X]";
        break;
    default: break;
    }
}

void Case::sample(const View& view) {
    const float clock = daySecond(startSeconds+state.elapsed*clockScale);
    const bool night = clock >= 21.f*hour || clock < 6.f*hour;
    if (!night) return;
    for (auto& device : devices_) {
        if (device.spent || state.elapsed < device.nextSample) continue;
        device.nextSample = state.elapsed+.24f;
        for (int n = 0; n < ActorCount; ++n) {
            const int i = n == 0 ? int(Parasite) : n-1;
            auto& actor = state.actors[i];
            if (!actor.alive || !actor.visible) continue;
            const bool camera = device.kind == DeviceKind::Camera;
            const bool trap = device.kind == DeviceKind::Trap;
            const auto point = center(actor,i);
            const auto offset = point-device.position;
            const float d2 = lengthSquared(offset);
            const float range = camera ? 10.f : trap ? .65f : 3.4f;
            if (d2 > range*range || (camera && glm::dot(offset,device.forward) < .60f*std::sqrt(d2)) ||
                (!camera && actor.speed < .08f) || (trap && (i != Parasite || vulnerable_ != 0.f)) ||
                !lineOfSight(room_,view,device.position,point)) continue;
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
                trapHold_ = actor.feet;
                trapped_ = 4.8f;
                actor.hurt = 1.f;
                feedback_ = "Uma armadilha disparou. A criatura está presa por alguns segundos.";
                feedbackHold_ = 6.f;
            }
            if (i == Parasite && watch_) {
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
    if (!spec_.venn()) {
        state.feedback = 0.f;
        audio.feedback({},0.f);
        return;
    }
    state.feedback = 0.f;
    auto& bug = state.actors[Parasite];
    auto& host = state.actors[Daren];
    electronics_.liveAmplifiers(speakers_);
    if (!speakers_.empty()) {
        loudest_ = speakers_.front();
        if (bug.alive && burial_ <= 0.f) {
            const bool roaming = bug.visible || state.expelled;
            const bool inStructure = !roaming && lengthSquared(bug.feet-host.feet) > .5f*.5f;
            const auto hostEars = host.feet+up*.70f;
            const auto source = roaming || inStructure ? bug.feet+up*.19f : hostEars;
            const auto receivedSound = [&](glm::vec3 speaker, glm::vec3 point, bool embedded) {
                const float distance = glm::length(point-speaker);
                if (distance >= 8.f) return 0.f;
                const auto* zone = room_.zone(point);
                const bool exposed = lineOfSight(room_,view,speaker,point);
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
                    const glm::vec3 upper{5.31f,3.18f,10.85f};
                    const glm::vec3 lower{pipe_.x,.18f,pipe_.z};
                    start = lengthSquared(source-upper) <= lengthSquared(source-lower) ? upper : lower;
                }
                const auto offset = start-loudest_;
                const auto dir = normal({offset.x,0.f,offset.z},normal({view.forward.x,0.f,view.forward.z}));
                const auto available = solidHit(player,start,dir,2.05f).distance;
                const auto perch = start + dir*std::max(0.f,available-.32f);
                const auto floor = solidHit(player,perch,-up,3.f);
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
    audio.effect(1,view.eye);
    state.noise = 1.f;
    const auto forward = normal(view.forward);
    const auto right = normal(glm::cross(forward,up),{1,0,0});
    const auto above = glm::cross(right,forward);
    const float amplitude = braced_ ? .0015f : (.009f+.017f*(1.f-breath_)+.022f*player.effort);
    const float phase = 10.f*float(view.time);
    const auto aim = forward+amplitude*(right*std::sin(phase)+above*std::cos(.79f*phase));
    constexpr glm::vec2 spread[]{{0,0},{1,0},{.707f,.707f},{0,1},{-.707f,.707f},
                                 {-1,0},{-.707f,-.707f},{0,-1},{.707f,-.707f}};
    std::array<float,ActorCount> highest;
    highest.fill(-1.f);
    RayHit wall{};
    glm::vec3 direction{}, point{};
    bool nodule = false;
    for (int pellet = 0; pellet < int(std::size(spread)); ++pellet) {
        const auto offset = spread[pellet];
        const auto ray = normal(aim+.026f*(right*offset.x+above*offset.y));
        const auto solid = solidHit(player,view.eye,ray,36.f);
        float distance = solid.distance;
        int hitActor = -1;
        for (int i = 0; i < ActorCount; ++i) {
            const auto& actor = state.actors[i];
            if (!actor.visible) continue;
            const float half = actorRadius[i], height = actor.alive ? heights[i] : .28f*heights[i];
            const auto hit = rayBox(view.eye,ray,actor.feet-glm::vec3(half,0.f,half),
                                    actor.feet+glm::vec3(half,height,half),distance);
            if (hit.distance < distance) { distance = hit.distance; hitActor = i; }
        }
        if (hitActor >= 0) {
            const auto& actor = state.actors[hitActor];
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
            bug.alive = false;
            bug.speed = 0;
            feedback_ = "VIG-001 abatido. Confira a condição dos moradores.";
        } else {
            bug.hurt = std::max(bug.hurt,.88f);
            feedback_ = "A criatura foi atingida, mas ainda se move.";
        }
    }
    bool fatal = false, wounded = false;
    for (int i = 0; i < Parasite; ++i) {
        auto& victim = state.actors[i];
        if (highest[i] < 0.f || !victim.alive) continue;
        auto& trauma = trauma_[i];
        victim.hurt = 1.f;
        if ((trauma.deadline > 0.f && !trauma.stabilized) || highest[i] >= .80f*heights[i]) {
            victim.alive = false;
            victim.speed = 0;
            playerFatal_ = fatal = true;
        } else {
            trauma = {state.elapsed+hour/clockScale,0.f,false,false};
            wounded = true;
        }
    }
    if (fatal || wounded) {
        feedback_ = fatal ? "Disparo fatal em um morador. O contrato não será pago."
                          : "Disparo atingiu um morador. Aproxime-se e segure [E] para socorrer.";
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
        const bool onHouseWall = wall.body >= room_.radiogram()+1 &&
            std::ranges::any_of(room_.zones,[&](const Zone& zone) {
                const auto& b = player.body(wall.body);
                if (b.top-b.bottom < .65f || std::min(b.half.x,b.half.y) > .30f ||
                    contact.y < zone.floor || contact.y >= zone.floor+3.f) return false;
                const auto offset = xz(contact)-glm::clamp(xz(contact),zone.low,zone.high);
                return glm::dot(offset,offset) <= .25f*.25f;
            });
        if (wall.body == -2 || onHouseWall) {
            impacts.push_back(contact);
            wallImpacts.push_back({contact,-direction,true,false});
            state.damaged = true;
            feedback_ = "A carga atingiu a estrutura da casa.";
        } else feedback_ = "O disparo não atingiu a criatura.";
    }
}

void Case::advanceStructure(Exploration& player, const View& view, Audio& audio, float dt) {
    if (collapseGrace_ <= 0.f) return;
    collapseGrace_ = std::max(0.f,collapseGrace_-dt);
    if (collapseGrace_ > 0.f) return;
    impacts.push_back(collapsePoint_);
    wallImpacts.push_back({collapsePoint_,glm::vec3(0.f),false,true});
    audio.effect(2,collapsePoint_);
    state.noise = 1.f;
    state.damaged = true;
    structureFailed_ = true;
    feedback_ = "O apoio cedeu. Verifique se há alguém nos escombros; segure [E] para socorrer.";
    feedbackHold_ = 6.f;
    for (int i = 0; i < ActorCount; ++i) {
        auto& actor = state.actors[i];
        if (!actor.alive || !actor.visible) continue;
        const auto d = xz(actor.feet-collapsePoint_);
        if (glm::dot(d,d) > 2.2f*2.2f || std::abs(actor.feet.y-collapsePoint_.y) > 1.8f) continue;
        if (i == Parasite) {
            burial_ = 30.f;
            trapped_ = vulnerable_ = 0.f;
            actor.visible = false;
        } else {
            trauma_[i] = {state.elapsed+hour/clockScale,0.f,true,false};
            actor.hurt = 1.f;
        }
        actor.speed = 0;
    }
    if (lengthSquared(view.eye-collapsePoint_) < 3.1f) {
        breath_ = 0.f;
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

void Case::advanceHealth(const View& view, float dt) {
    if (!spec_.venn()) return;
    auto& bug = state.actors[Parasite];
    auto& host = state.actors[Daren];
    if (burial_ > 0.f) {
        burial_ = std::max(0.f,burial_-dt);
        bug.visible = burial_ <= 0.f;
        if (bug.visible && bug.alive) {
            feedback_ = "A criatura escapou dos escombros; o colapso não confirmou o abate.";
            feedbackHold_ = 6.f;
        }
    }
    for (int i = 0; i < Parasite; ++i) {
        auto& actor = state.actors[i];
        auto& trauma = trauma_[i];
        if (!actor.alive || trauma.deadline <= 0.f || trauma.stabilized) continue;
        if (state.elapsed >= trauma.deadline) {
            actor.alive = false;
            actor.speed = 0;
            playerFatal_ = true;
            if (aid_ == i) aid_ = -1;
            feedback_ = "Um morador morreu devido ao ferimento causado por Bane.";
            feedbackHold_ = 6.f;
        }
    }
    if (aid_ >= 0) {
        auto& trauma = trauma_[aid_];
        const auto& actor = state.actors[aid_];
        const auto point = actor.feet+up*.55f;
        if (!actor.alive || lengthSquared(view.eye-point) > 2.15f*2.15f ||
            (!trauma.buried && !at(view,point,2.15f))) {
            trauma.treatment = 0;
            aid_ = -1;
            feedback_ = "Você se afastou. O atendimento foi interrompido.";
            feedbackHold_ = 6.f;
        } else {
            trauma.treatment += dt;
            if (trauma.treatment >= (trauma.buried ? 30.f : 4.f)) {
                trauma.treatment = 0;
                if (trauma.buried) {
                    trauma.buried = false;
                    feedback_ = "Morador retirado, ainda crítico. Segure [E] para estabilizar.";
                } else {
                    --medical_;
                    trauma.stabilized = true;
                    state.actors[aid_].hurt = (aid_ == Daren && state.critical && !state.rescued) ? .84f : .55f;
                    feedback_ = "Morador estabilizado e fora de perigo imediato.";
                }
                aid_ = -1;
                feedbackHold_ = 6.f;
            }
        }
    }
    if (!host.alive) {
        bug.alive = false;
        bug.speed = 0.f;
    } else if (!bug.alive && !state.rescued) {
        state.rescued = true;
        state.critical = false;
        if (host.hurt < 1.f) host.hurt = std::min(host.hurt,.55f);
        recoveredAt_ = state.elapsed+criticalSeconds;
    } else if (bug.alive && !state.critical && state.elapsed >= criticalSeconds) {
        state.critical = true;
        host.hurt = std::max(host.hurt,.84f);
        watch_ = false;
        speed_ = 0;
        feedback_ = "Passaram-se 24 horas. Daren está crítico, mas vivo; ainda pode ser salvo pelo abate.";
        feedbackHold_ = 6.f;
    }
}

void Case::collectPayment(bool transfer) {
    if (transfer) paymentAutoAttempted_ = true;
    if (recordPayment(payout_)) {
        received_ = payout_;
        feedback_ = transfer ? "O valor reservado ficou inacessível. Recompensa transferida."
                             : "Recompensa do contrato recebida. Não há novo pagamento.";
    } else feedback_ = "Não foi possível registrar o pagamento. Pressione I para tentar novamente.";
    feedbackHold_ = 6.f;
}

void Case::finishOutcome() {
    if (!spec_.venn()) {
        const bool done = std::ranges::all_of(traceCollected_, [](uint8_t v) { return v != 0; });
        if (!done && !playerFatal_ && state.actors[Parasite].alive) return;
        const auto result = playerFatal_ || !state.actors[Parasite].alive ? Outcome::Failure : Outcome::Success;
        if (outcome_ != result) {
            feedback_ = result == Outcome::Failure ? "Contrato encerrado sem sucesso. Consulte o Balanço. [N]"
                                                   : "Todos os vestígios foram registrados. Consulte o Balanço. [N]";
            feedbackHold_ = 6.f;
        }
        outcome_ = result;
        payout_ = result == Outcome::Failure ? 0 : spec_.payout(state.damaged);
        return;
    }
    if (state.actors[Parasite].alive && state.actors[Daren].alive) return;
    const auto living = std::count_if(state.actors.begin(),state.actors.begin()+Parasite,
                                     [](const Actor& actor) { return actor.alive; });
    const auto result = !state.actors[Daren].alive || living <= 1 ? Outcome::Failure :
                         living == Parasite ? Outcome::Success : Outcome::Partial;
    // Não liquide um contrato enquanto ferimentos ou um colapso ainda podem alterar o resultado.
    if (result != Outcome::Failure) {
        if (collapseGrace_ > 0.f) return;
        for (int i = 0; i < Parasite; ++i) {
            const auto& trauma = trauma_[i];
            if (state.actors[i].alive && trauma.deadline > 0.f && !trauma.stabilized) return;
        }
    }
    if (outcome_ != result) {
        watch_ = false;
        speed_ = 0;
        feedback_ = result == Outcome::Failure ? "Contrato encerrado sem sucesso. Consulte o Balanço. [N]"
                   : result == Outcome::Partial ? "Daren sobreviveu, mas houve perdas. Consulte o Balanço. [N]"
                                               : "Daren está a salvo. Consulte o Balanço. [N]";
        feedbackHold_ = 6.f;
    }
    outcome_ = result;
    payout_ = result == Outcome::Failure || playerFatal_ ? 0 : agreedPayment*(state.damaged ? 9 : 10)/10;
    if (payout_ && !received_ && !state.actors[Mara].alive && structureFailed_ && !paymentAutoAttempted_) {
        collectPayment(true);
    }
}

void Case::advance(Exploration& player, View& view, Audio& audio, Incident& incident, float dt) {
    dt = std::clamp(dt,0.f,.1f);
    feedbackHold_ = std::max(0.f,feedbackHold_-dt);
    electronics_.setContext(inCab_, notebook_, help_ && notebook_);
    electronics_.setMains(breakerOn_);
    if (request_ == Request::Save) save(player,view,incident.rubble.get());
    else if (request_ == Request::Load) {
        const auto revision = loadRevision;
        electronics_.stopAudio(audio);
        load(player,view,incident);
        if (loadRevision != revision) paymentAutoAttempted_ = false;
        interview_ = false;
        interviewResident_ = 0;
        interviewSection_ = 0;
        interviewFocus_ = -1;
        interviewAnswer_.clear();
        stopVoice_ = false;
        inputCount_ = 0;
        view.mains = breakerOn_;
        electronics_.closePanel();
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
    const bool aidBlocked = paused() || electronics_.windowOpen() || cameras_.monitorOpen();
    if (aid_ >= 0 && (!holdingE_ || aidBlocked)) {
        trauma_[aid_].treatment = 0.f;
        aid_ = -1;
        feedback_ = "Socorro interrompido.";
        feedbackHold_ = 6.f;
    }
    if (paused()) {
        audio.feedback({},0.f);
        updateCameraPlacement(player,view);
        return;
    }
    for (std::size_t i = 0; i < inputCount_; ++i) act(player,view,audio,inputs_[i]);
    inputCount_ = 0;
    if (!aidBlocked && !inCab_ && holdingE_ && aid_ < 0 && !player.focused() && player.trigger < 0 &&
        player.evidence < 0 && !(player.target >= 0 && player.target < room_.doors)) {
        const int casualty = casualtyAimed(view);
        if (casualty >= 0) {
            if (!trauma_[casualty].buried && medical_ <= 0) {
                feedback_ = "Não há mais material de socorro no kit.";
                feedbackHold_ = 6.f;
            } else {
                aid_ = casualty;
                reloading_ = 0;
                braced_ = false;
                feedback_ = trauma_[casualty].buried ? "Retirando os escombros. Não se afaste por 30 segundos reais."
                                                      : "Estabilizando o morador com o material do kit.";
            }
        }
    }
    if (rubbleRequest_) {
        rubbleRequest_ = false;
        const auto equipped = inventory_.equipped();
        if (!incident.clear(view) && equipped && !toolHasFunction(*equipped)) {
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
    if (watch_ && ((!inCab_ && !at(view,sofa,2.3f)) || alertTime_ > 0.f || aid_ >= 0)) {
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
    breath_ = std::clamp(breath_+dt*(braced_ ? -.30f : .29f-.5f*player.effort),0.f,1.f);
    if (breath_ <= 0.f) braced_ = false;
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
    advanceHealth(view,dt);
    advanceSound(player,view,audio,dt);
    electronics_.advance(room_, view, state, audio, dt, breakerOn_);
    if (state.feedback > 0.f)
        electronics_.recordEvent(Devices::CueKind::Microphone, loudest_, state.feedback, "Microfonia");
    electronics_.recordEvent(Devices::CueKind::Breath, view.eye, .45f + .35f * breath_, "Respiração");
    if (bug.alive) electronics_.recordEvent(Devices::CueKind::Parasite, bug.feet, bug.visible ? .8f : .55f, "Parasita");
    const bool visibleThreat = bug.visible && bug.alive &&
        aiming(view,center(bug,Parasite),8.f,.73f) && at(view,center(bug,Parasite),8.f);
    alertTime_ = visibleThreat ? .6f : std::max(0.f,alertTime_-dt);
    if (watch_ && visibleThreat) {
        watch_ = false;
        speed_ = 0;
        feedback_ = "Movimento à vista. Vigília interrompida.";
        feedbackHold_ = 6.f;
    }
    const bool armedTrap = trapped_ > 0.f;
    sample(view);
    if (!armedTrap && trapped_ > 0.f) audio.effect(3,trapHold_);
    finishOutcome();
    updatePrompt(player,view);
    updateCameraPlacement(player,view);
}
} // namespace venn
