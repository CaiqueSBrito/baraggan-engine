#include "driving.hpp"

#include "exploration.hpp"
#include "../animation/avatar.hpp"
#include "../blueprint/nodes/criaturas.hpp"
#include "../blueprint/nodes/som.hpp"
#include "../blueprint/nodes/tela.hpp"
#include "../blueprint/systems.hpp"
#include "../render/view.hpp"
#include "../world/room.hpp"
#include "../world/traffic.hpp"

#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/quaternion.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <stdexcept>

namespace venn {
namespace {
using glm::vec2;
using glm::vec3;
using Json = nlohmann::json;

constexpr vec3 up{0,1,0};
constexpr float doorTime = 1.1f, nearness = 1.3f, stoppedSpeed = .4f;

vec2 flat(vec3 v) { return {v.x,v.z}; }
vec2 across(vec2 axis) { return {-axis.y,axis.x}; }

// Eixos separadores de duas caixas orientadas no plano, com as alturas à parte.
bool overlaps(const Body& a, const Body& b) {
    if (a.bottom >= b.top || a.top <= b.bottom) return false;
    const auto gap = [&](vec2 axis) {
        const auto reach = [&](const Body& box) {
            return std::abs(glm::dot(box.axis,axis))*box.half.x + std::abs(glm::dot(across(box.axis),axis))*box.half.y;
        };
        return std::abs(glm::dot(b.center-a.center,axis)) >= reach(a)+reach(b);
    };
    return !gap(a.axis) && !gap(across(a.axis)) && !gap(b.axis) && !gap(across(b.axis));
}

vec3 readVec(const Json& value) {
    if (!value.is_array() || value.size() != 3) throw std::invalid_argument("o veículo salvo tem um ponto inválido");
    const vec3 out(value[0].get<float>(),value[1].get<float>(),value[2].get<float>());
    if (!std::isfinite(out.x) || !std::isfinite(out.y) || !std::isfinite(out.z))
        throw std::invalid_argument("o veículo salvo tem um número inválido");
    return out;
}
Json writeVec(vec3 v) { return {v.x,v.y,v.z}; }
} // namespace

Driving::Driving(const VehicleProfile& profile, const Room& room, Exploration& player, View& view, Systems& systems)
    : profile_(profile), room_(room), player_(player), view_(view), systems_(systems),
      physics_(std::make_unique<VehiclePhysics>(profile_)) {
    physics_->place({restOrigin(),glm::quat(1,0,0,0)});
}
Driving::~Driving() = default;

vec3 Driving::restOrigin() const {
    return vec3(room_.frame.toLocal(GlobalPoint{glm::dvec3(profile_.origin)}).value);
}
vec3 Driving::local(vec3 point) const {
    const auto pose = physics_->pose();
    return pose.position + pose.rotation*point;
}
vec3 Driving::position() const { return physics_->pose().position; }
float Driving::yaw() const {
    const vec3 forward = physics_->pose().rotation*vec3(1,0,0);
    return std::atan2(forward.z,forward.x);
}
float Driving::speed() const {
    const float along = glm::dot(physics_->velocity(),physics_->exact().rotation*vec3(1,0,0));
    return std::abs(along) < .03f ? 0.f : along; // Parado é zero, sem o tremor do repouso.
}
float Driving::rpm() const { return engine_ ? std::max(physics_->rpm(),profile_.idle) : 0.f; }
int Driving::gear() const { return profile_.automatic ? physics_->gear() : direction_ < 0 ? -1 : gear_; }
bool Driving::upright() const { return (physics_->exact().rotation*up).y > .45f; }
const std::array<VehiclePhysics::Wheel,4>& Driving::wheels() const { return physics_->wheels(); }

Body Driving::footprint() const {
    const vec3 center = local({profile_.center.x,0,profile_.center.y});
    const float angle = yaw(), base = position().y;
    return {flat(center),profile_.half,{std::cos(angle),std::sin(angle)},base+profile_.base,base+profile_.top};
}
std::array<Mover,3> Driving::movers() const {
    std::array<Mover,3> out;
    const vec2 velocity = flat(physics_->velocity());
    for (int i = 0; i < 3; ++i) {
        const vec3 at = local({profile_.center.x+profile_.half.x*.62f*float(i-1),0,profile_.center.y});
        out[size_t(i)] = {flat(at),velocity,profile_.half.y+.1f};
    }
    return out;
}
StreetVehicle Driving::streetVehicle() const {
    StreetVehicle out{.movers = movers(), .beam = std::nullopt, .hornSerial = hornSerial_, .hornSource = hornSource_};
    if (headlights_) {
        const auto pose = physics_->pose();
        out.beam = StreetVehicle::Beam{
            {pose.position + pose.rotation * profile_.headlights[0], pose.position + pose.rotation * profile_.headlights[1]},
            glm::normalize(pose.rotation * vec3(1,-.105f,0))};
    }
    return out;
}
bool Driving::attached(vec3 rest) const {
    const vec3 d = rest-restOrigin();
    return std::abs(d.x-profile_.center.x) <= profile_.half.x+.9f && std::abs(d.z-profile_.center.y) <= profile_.half.y+.9f &&
           d.y > -.5f && d.y < profile_.top+.5f;
}
vec3 Driving::carried(vec3 rest) const { return attached(rest) ? local(rest-restOrigin()) : rest; }

bool Driving::nearDoor(bool passenger) const {
    const float side = (passenger ? profile_.passenger.z : profile_.seat.z) >= 0 ? 1.f : -1.f;
    const float seatX = passenger ? profile_.passenger.x : profile_.seat.x;
    const vec3 feet = player_.feet();
    const auto beside = [&](vec3 at, float reach) {
        return glm::distance(flat(feet),flat(at)) < reach && std::abs(feet.y-at.y) < 1.2f;
    };
    // Junto da porta, ou no ponto de onde se desce.
    if (!beside(local({seatX,0,profile_.center.y+side*(profile_.half.y+.35f)}),nearness) &&
        !beside(local({profile_.exit.x,0,passenger ? -profile_.exit.z : profile_.exit.z}),1.f)) return false;
    const vec3 chest = feet+up, way = local({seatX,1.f,profile_.center.y+side*profile_.half.y})-chest;
    const float length = glm::length(way);
    return length < .05f || player_.sweep(chest,way/length,length).distance >= length-.05f; // Nunca através de parede.
}

void Driving::sit(bool passenger) {
    resting_ = false;
    restPose_ = 0.f;
    passage_.reset();
    seat_ = passenger ? VehicleSeat::Passenger : VehicleSeat::Driver;
    doorClock_[passenger] = doorTime;
    seatedYaw_ = yaw();
    player_.ride(view_,local(passenger ? profile_.passenger : profile_.seat),profile_.eye.y-profile_.seat.y);
    ++view_.cameraCut;
    follow(0);
}

std::string Driving::board(bool passenger) {
    if (riding()) return "Você já está no veículo.";
    if (!nearDoor(passenger)) return "Chegue perto da porta do veículo.";
    if (glm::length(physics_->velocity()) > .6f) return "O veículo está em movimento.";
    if (!upright()) return "O veículo está tombado. Recupere-o primeiro.";
    goal_.reset();
    latched_ = handbrake_ = true;
    passage_ = Passage{PassageKind::Board,0.f,player_.feet(),view_.eye};
    seat_ = passenger ? VehicleSeat::Passenger : VehicleSeat::Driver;
    seatedYaw_ = yaw();
    doorClock_[passenger] = 0;
    player_.ride(view_,passage_->foot,profile_.eye.y-profile_.seat.y);
    view_.eye = passage_->eye;
    return {};
}

bool Driving::exitClear(vec3 spot) const {
    const auto floor = player_.ground(spot+up*.5f);
    if (!floor || std::abs(*floor-spot.y) > .15f || !player_.canStand(spot)) return false;
    const float seatX = seat_ == VehicleSeat::Passenger ? profile_.passenger.x : profile_.seat.x;
    const vec3 inside = local({seatX,1.f,profile_.center.y});
    const vec3 way = spot+up-inside;
    const float length = glm::length(way);
    return length < .05f || player_.sweep(inside,way/length,length,.2f).distance >= length-.05f;
}

std::optional<vec3> Driving::exitSpot() const {
    const bool passenger = seat_ == VehicleSeat::Passenger;
    const float side = (passenger ? profile_.passenger.z : profile_.seat.z) >= 0 ? 1.f : -1.f;
    const float out = profile_.half.y+.55f, seatX = passenger ? profile_.passenger.x : profile_.seat.x;
    const std::array<vec3,6> candidates{
        vec3(profile_.exit.x,0,passenger ? -profile_.exit.z : profile_.exit.z),
        vec3(seatX,0,profile_.center.y+side*out),
        vec3(seatX-1.f,0,profile_.center.y+side*out),
        vec3(seatX,0,profile_.center.y-side*out),
        vec3(profile_.center.x-profile_.half.x-.6f,0,profile_.center.y),
        vec3(profile_.center.x+profile_.half.x+.6f,0,profile_.center.y)};
    for (const vec3 candidate : candidates) {
        vec3 spot = local(candidate);
        const auto floor = player_.ground(spot+up*1.5f);
        if (!floor || std::abs(*floor-position().y) > 2.f) continue;
        spot.y = *floor;
        if (!exitClear(spot)) continue;
        return spot;
    }
    return std::nullopt;
}

std::string Driving::leave() {
    if (transitioning()) return "Aguarde a porta fechar.";
    if (!riding()) return "Você não está no veículo.";
    if (glm::length(physics_->velocity()) > .6f) return "Pare o veículo antes de descer.";
    const auto spot = exitSpot();
    if (!spot) return "Não há espaço para descer aqui.";
    resting_ = false;
    latched_ = handbrake_ = true;
    horn_ = false;
    honk_ = 0;
    goal_.reset();
    doorClock_[seat_ == VehicleSeat::Passenger] = 0;
    passage_ = Passage{PassageKind::Leave,0.f,*spot,*spot+up*player_.who().eye};
    return {};
}

std::string Driving::ignition(bool on) {
    if (transitioning()) return "Aguarde a porta fechar.";
    if (seat_ != VehicleSeat::Driver && !goal_) return "Sente ao volante para ligar o motor.";
    if (on && !upright()) return "O veículo está tombado.";
    engine_ = on;
    if (on) resting_ = false;
    else direction_ = 1, gear_ = 1, goal_.reset();
    return {};
}

std::string Driving::shift(int delta) {
    if (transitioning()) return "Aguarde a porta fechar.";
    if (profile_.automatic) return "O câmbio é automático.";
    if (seat_ != VehicleSeat::Driver) return "Sente ao volante para trocar de marcha.";
    const int current = direction_ < 0 ? 0 : gear_;
    const int next = std::clamp(current+delta,0,int(profile_.gears.size()));
    if (next == current) return {};
    if ((next == 0 && speed() > stoppedSpeed) || (current == 0 && speed() < -stoppedSpeed))
        return "Pare o veículo para engatar.";
    direction_ = next == 0 ? -1 : 1;
    gear_ = std::max(next,1);
    shifting_ = 0;
    return {};
}

bool Driving::fits(const VehiclePhysics::Pose& pose) const {
    const vec3 center = pose.position+pose.rotation*vec3(profile_.center.x,0,profile_.center.y);
    const vec3 forward = pose.rotation*vec3(1,0,0);
    const Body chassis{flat(center),profile_.half,glm::normalize(flat(forward)),
                       pose.position.y+std::max(profile_.base,.3f),pose.position.y+profile_.top};
    std::vector<int> near;
    const float reach = glm::length(profile_.half);
    room_.bodiesIn(chassis.center-vec2(reach),chassis.center+vec2(reach),near);
    return std::ranges::none_of(near,[&](int i) { return room_.collides(i) && overlaps(chassis,player_.solid(i)); });
}

std::optional<VehiclePhysics::Pose> Driving::rest(vec3 at, float angle) const {
    const glm::quat level = glm::angleAxis(-angle,up);
    std::array<vec3,4> contacts; // Onde cada pneu encosta, no chassi: dianteiras +Z e -Z, traseiras +Z e -Z.
    std::array<float,4> floors;
    vec3 middle(0);
    float height = 0;
    for (size_t i = 0; i < 4; ++i) {
        contacts[i] = profile_.wheels[i]-vec3(0,profile_.radius,0);
        const auto floor = player_.ground(at+level*contacts[i]+up*.5f);
        if (!floor) return std::nullopt;
        floors[i] = *floor;
        middle += contacts[i]*.25f;
        height += floors[i]*.25f;
    }
    if (std::abs(height-at.y) > .5f) return std::nullopt;
    const float wheelbase = contacts[0].x-contacts[2].x, track = contacts[0].z-contacts[1].z;
    const float pitch = std::atan((floors[0]+floors[1]-floors[2]-floors[3])*.5f/wheelbase);
    const float roll = -std::atan((floors[0]+floors[2]-floors[1]-floors[3])*.5f/track);
    VehiclePhysics::Pose pose{at,level*glm::angleAxis(pitch,vec3(0,0,1))*glm::angleAxis(roll,vec3(1,0,0))};
    pose.position.y = height-(pose.rotation*middle).y;
    for (size_t i = 0; i < 4; ++i)
        if (std::abs((pose.position+pose.rotation*contacts[i]).y-floors[i]) > profile_.suspension) return std::nullopt;
    return pose;
}

std::string Driving::recover() {
    if (transitioning()) return "Aguarde a porta fechar.";
    if (!riding() && glm::distance(flat(player_.feet()),flat(position())) > 4.5f) return "Chegue perto do veículo.";
    if (glm::length(physics_->velocity()) > 1.f) return "Espere o veículo parar.";
    const float angle = yaw();
    const vec3 side = glm::angleAxis(-angle,up)*vec3(0,0,1);
    for (const float offset : {0.f,1.5f,-1.5f,3.f,-3.f}) {
        vec3 at = position()+side*offset;
        const auto floor = player_.ground(at+up*2.f);
        if (!floor) continue;
        at.y = *floor;
        auto pose = rest(at,angle);
        if (!pose || !fits(*pose)) continue;
        pose->position.y += .08f;
        physics_->place(*pose);
        latched_ = handbrake_ = true;
        if (riding()) sit(seat_ == VehicleSeat::Passenger);
        return {};
    }
    return "Não há espaço para recuperar o veículo.";
}

bool Driving::transportSupported() const {
    const auto pose = physics_->exact();
    if (room_.heightGrid) {
        const auto xz = room_.terrainXZ({pose.position.x,pose.position.z});
        if (room_.heightGrid->availability(xz) != HeightGrid::Availability::Ready) return false;
        const auto floor = room_.heightGrid->sample(xz);
        if (!floor || room_.heightGrid->waterDepth(xz,floor->height) > .5) return false;
    }
    const auto support = rest(pose.position,yaw());
    return support && fits(pose);
}

std::string Driving::park(glm::dvec3 global, float angle) {
    vec3 at = vec3(room_.frame.toLocal(GlobalPoint{global}).value);
    if (room_.heightGrid) {
        const glm::dvec2 xz{global.x,global.z};
        const auto ground = room_.heightGrid->sample(xz);
        if (!ground) return "Não há chão no lugar de estacionamento.";
        if (ground->normal.y < .85f) return "A rampa do estacionamento é íngreme demais.";
        if (room_.heightGrid->waterDepth(xz,ground->height) > .5) return "O lugar de estacionamento está alagado.";
    }
    const auto pose = rest(at,angle);
    if (!pose) return "As quatro rodas não têm apoio nessa altura.";
    if (!fits(*pose)) return "O lugar de estacionamento está ocupado.";
    const auto before = physics_->exact();
    const vec3 velocity = physics_->velocity(), angular = physics_->angular();
    physics_->place(*pose);
    if (!exitSpot()) {
        physics_->place(before,velocity,angular);
        return "O estacionamento não deixa espaço para descer.";
    }
    latched_ = handbrake_ = true;
    engine_ = false;
    resting_ = false;
    direction_ = 1;
    goal_.reset();
    ++parkings_;
    return {};
}

std::string Driving::loadCreature() {
    if (!systems_.beasts) return "Não há criaturas nesta cena.";
    const vec3 bed = local(profile_.cargo);
    if (cargo_.empty()) {
        std::string id;
        float mass = 0;
        if (auto why = systems_.beasts->stow(local(profile_.cargo-vec3(1,profile_.cargo.y,0)),2.2f,profile_.load,id,mass);
            !why.empty()) return why;
        cargo_ = std::move(id);
        cargoMass_ = mass;
    } else {
        bool landed = false;
        for (const float offset : {0.f,1.f,-1.f}) {
            vec3 at = local({profile_.center.x-profile_.half.x-.9f,0,profile_.center.y+offset});
            const auto floor = player_.ground(at+up*1.5f);
            if (!floor) continue;
            at.y = *floor;
            const vec3 way = at+up*.8f-bed;
            const float length = glm::length(way);
            if (!player_.canStand(at) || player_.sweep(bed,way/length,length).distance < length-.05f) continue;
            const auto result = systems_.beasts->unstow(cargo_,at);
            if (result == Beasts::Unstow::Missing) return "A criatura carregada não está nesta cena.";
            if ((landed = result == Beasts::Unstow::Landed)) break;
        }
        if (!landed) return "A descarga está obstruída.";
        cargo_.clear();
        cargoMass_ = 0;
    }
    tailgateHold_ = 2.f;
    return {};
}

std::string Driving::drive(vec3 destination, float speedLimit) {
    if (transitioning()) return "Aguarde a porta fechar.";
    if (seat_ == VehicleSeat::Driver) return "Você está ao volante.";
    if (!upright()) return "O veículo está tombado.";
    if (!(speedLimit > 0)) return "Informe uma velocidade maior que zero.";
    goal_ = destination;
    goalSpeed_ = std::min(speedLimit,22.f);
    resting_ = false;
    engine_ = true;
    latched_ = false;
    direction_ = 1;
    return {};
}

std::optional<std::string> Driving::press(std::string_view action) {
    if (action == "cab") {
        if (riding()) return leave();
        if (nearDoor(false)) return board(false);
        if (nearDoor(true)) return board(true);
        return std::nullopt;
    }
    if (transitioning() && std::ranges::find(actions,action) != actions.end())
        return "Aguarde a porta fechar.";
    if (action == "recover") {
        if (riding() ? upright() && std::abs(speed()) > stoppedSpeed
                     : upright() || glm::distance(flat(player_.feet()),flat(position())) > 4.5f) return std::nullopt;
        return recover();
    }
    if (action == "load-creature") {
        if (riding() || !systems_.beasts || glm::distance(flat(player_.feet()),flat(local(profile_.cargo))) > 2.2f)
            return std::nullopt;
        return loadCreature();
    }
    if (!riding()) return std::nullopt;
    if (action == "cabin-rest") {
        if (resting_) {
            resting_ = false;
            return "Descanso encerrado.";
        }
        if (engine_ || !latched_ || !upright() || glm::length(physics_->velocity()) >= stoppedSpeed)
            return "Para descansar, pare, acione o freio de mão e desligue o motor.";
        resting_ = true;
        return "Descansando na cabine. Acione Descansar novamente para encerrar.";
    }
    if (action == "ignition") return ignition(!engine_);
    if (action == "shift-up") return shift(1);
    if (action == "shift-down") return shift(-1);
    if (action == "headlights") headlights_ = !headlights_;
    else if (action == "wipers") wipers_ = !wipers_;
    else if (action == "hazard") hazard_ = !hazard_;
    else if (action == "radio") radio_ = !radio_;
    else if (action == "camera-view") {
        camera_ = VehicleCamera((int(camera_)+1)%3);
        ++view_.cameraCut;
    } else return std::nullopt;
    return std::string{};
}

void Driving::advanceTailgate(float dt, bool open) {
    tailgate_ = std::clamp(tailgate_+(open ? dt : -dt)*1.8f,0.f,1.f);
}

void Driving::advance(float dt, DriveControls controls, float wetness, std::span<const Body> moving,
                      VehicleFrameMeasure* measured) {
    if (!(dt > 0)) return;
    if (transitioning()) {
        controls = {};
        honk_ = 0;
        horn_ = false;
        latched_ = handbrake_ = true;
        goal_.reset();
    }
    clock_ = std::fmod(clock_+dt,3600.f);
    for (float& door : doorClock_) door = std::min(doorTime,door+dt);
    tailgateHold_ = std::max(0.f,tailgateHold_-dt);
    advanceTailgate(dt,tailgateHold_ > 0);
    shifting_ = std::min(1.f,shifting_+dt*2.5f);
    honk_ = std::max(0.f,honk_-dt);
    const bool pressed = (riding() && controls.horn) || honk_ > 0;
    if (pressed && !horn_) {
        ++hornSerial_;
        hornSource_ = room_.frame.toGlobal(LocalPoint{local({profile_.center.x,1.f,profile_.center.y})}).value;
    }
    horn_ = pressed;

    const bool manual = controls.throttle > .1f || controls.brake > .1f || std::abs(controls.steer) > .1f;
    if (seat_ != VehicleSeat::Driver) controls = {};
    else if (manual) goal_.reset();
    const float speed = this->speed();
    if (goal_) {
        const vec3 to = *goal_-position();
        const auto pose = physics_->exact();
        const vec3 forward = pose.rotation*vec3(1,0,0), right = pose.rotation*vec3(0,0,1);
        const float away = glm::length(flat(to));
        if (away < 3.f || !engine_) {
            goal_.reset();
            latched_ = true;
            ++parkings_;
        } else {
            const float angle = std::atan2(glm::dot(to,right),glm::dot(to,forward));
            controls.steer = std::clamp(angle*1.6f,-1.f,1.f);
            const float target = std::min({goalSpeed_,std::max(2.f,away*.4f),std::abs(angle) > .7f ? 3.f : goalSpeed_});
            controls.throttle = speed < target ? .55f : 0.f;
            controls.brake = speed > target+1.f ? .5f : 0.f;
            // Para diante do que está no caminho: parede, peça, gente ou carro.
            const vec3 nose = position()+forward*(profile_.center.x+profile_.half.x+.2f)+up*.7f;
            const float look = 2.f+std::abs(speed)*1.2f;
            bool blocked = player_.sweep(nose,forward,look,.5f).distance < look;
            for (const Body& other : moving) {
                const vec2 d = other.center-flat(nose);
                const float ahead = glm::dot(d,flat(forward));
                blocked |= ahead > 0 && ahead < look && std::abs(glm::dot(d,flat(right))) < profile_.half.y+.6f;
            }
            if (blocked) controls.throttle = 0, controls.brake = 1;
        }
    }

    const bool stopped = std::abs(speed) < stoppedSpeed;
    if (!engine_ && controls.handbrake && glm::length(physics_->velocity()) < stoppedSpeed)
        latched_ = true;
    if (resting_ && (!upright() || glm::length(physics_->velocity()) >= stoppedSpeed)) {
        resting_ = false;
        if (systems_.screen) systems_.screen->notice("O veículo se moveu. Descanso encerrado.",4.f);
    }
    // Frear até parar; a ré só entra com um novo aperto, parado.
    if (profile_.automatic && engine_ && !goal_) {
        if (controls.brake > .15f && !brakeHeld_ && stopped && direction_ == 1) direction_ = -1;
        if (controls.throttle > .15f && !throttleHeld_ && stopped && direction_ == -1) direction_ = 1;
    }
    brakeHeld_ = controls.brake > .15f;
    throttleHeld_ = controls.throttle > .15f;
    const bool swapped = profile_.automatic && direction_ < 0;
    const float pedal = swapped ? controls.brake : controls.throttle;

    const float steer = std::clamp(controls.steer,-1.f,1.f);
    steering_ += std::clamp(steer-steering_,-profile_.response*dt,profile_.response*dt);
    if (engine_ && pedal > .15f && !controls.handbrake) latched_ = false;
    handbrake_ = latched_ || controls.handbrake;

    DriveInput input;
    input.throttle = engine_ ? pedal : 0.f;
    input.brake = swapped ? controls.throttle : controls.brake;
    input.steer = steering_/(1.f+std::abs(speed)/14.f);
    input.handbrake = handbrake_;
    input.direction = direction_;
    input.gear = gear_;
    applied_ = controls;

    // Estacionado e quieto, o veículo longe de quem joga não gasta física nem pede relevo.
    const bool quiet = !riding() && !goal_ && glm::length(physics_->velocity()) < .05f;
    moved_ = quiet ? std::min(moved_+dt,10.f) : 0.f;
    if (moved_ < 2.f || glm::distance(flat(player_.feet()),flat(position())) < 30.f) {
        using Clock = std::chrono::steady_clock;
        const auto start = measured ? Clock::now() : Clock::time_point{};
        physics_->load(cargoMass_);
        physics_->surroundings(room_,&view_,moving);
        physics_->advance(room_,dt,input,wetness,measured);
        if (measured) measured->vehicleMs = std::chrono::duration<double,std::milli>(Clock::now()-start).count();
        if (const float hit = physics_->takeImpact(); hit > 2.f) lastImpact_ = hit, ++impacts_;
    }

    noiseClock_ -= dt;
    if (systems_.sounds && noiseClock_ <= 0 && (engine_ || horn_)) {
        noiseClock_ = horn_ ? .3f : .6f;
        Target at;
        at.kind = Target::Kind::Point;
        at.point = position()+up;
        systems_.sounds->noise(at,horn_ ? 1.f : .25f+.35f*pedal);
    }
}

void Driving::migrateSeat() {
    if (player_.riding()) return;
    seat_ = VehicleSeat::None;
    if (player_.seated() && glm::distance(player_.feet(),local(profile_.seat)) < 1.5f) sit(false);
}

float Driving::seating() const {
    if (!passage_) return 1.f;
    const float phase = std::clamp((passage_->elapsed/doorTime-.18f)/.64f,0.f,1.f);
    return passage_->kind == PassageKind::Leave ? 1.f-phase : phase;
}

void Driving::follow(float dt) {
    if (!player_.riding()) {
        resting_ = false;
        restPose_ = 0.f;
        passage_.reset();
        seat_ = VehicleSeat::None;
        latched_ = handbrake_ = true;
        return;
    }
    if (!riding()) return;
    const bool passenger = seat_ == VehicleSeat::Passenger;
    if (passage_ && passage_->kind == PassageKind::Leave && !exitClear(passage_->foot)) {
        passage_->kind = PassageKind::Return;
        passage_->elapsed = doorTime-passage_->elapsed;
        doorClock_[passenger] = doorTime-doorClock_[passenger];
        if (systems_.screen) systems_.screen->notice("A saída ficou obstruída.",4.f);
    }
    if (passage_) {
        passage_->elapsed = std::min(doorTime,passage_->elapsed+dt);
        if (passage_->elapsed >= doorTime) {
            const Passage completed = *passage_;
            passage_.reset();
            if (completed.kind == PassageKind::Board) ++boardings_;
            else if (completed.kind == PassageKind::Leave) {
                view_.zoom = 1;
                const auto cut = view_.cameraCut;
                player_.put(view_,completed.foot);
                view_.cameraCut = cut;
                seat_ = VehicleSeat::None;
                direction_ = 1;
                ++exits_;
                ++parkings_;
                return;
            }
        }
    }
    restPose_ += std::clamp(float(resting_)-restPose_,-dt*2.f,dt*2.f);
    const vec3 seat = passenger ? profile_.passenger : profile_.seat;
    const float turn = std::remainder(yaw()-seatedYaw_,glm::two_pi<float>());
    seatedYaw_ += turn;
    // O olhar livre gira junto com o veículo.
    const vec3 forward = glm::angleAxis(-turn,up)*view_.forward;
    player_.ride(view_,passage_ ? passage_->foot : local(seat),profile_.eye.y-profile_.seat.y);
    view_.forward = glm::normalize(forward);
    const vec3 eye = local(vec3(profile_.eye.x,profile_.eye.y,passenger ? profile_.passenger.z : profile_.eye.z) +
                           restPose_*vec3(-.08f,-.06f,0.f));
    const auto clearCamera = [&](vec3 start, vec3 wanted) {
        const vec3 way = wanted-start;
        const float length = glm::length(way);
        if (length <= 0.f) return start;
        const float free = player_.sweep(start,way/length,length,.2f).distance;
        return free < length ? start+way/length*std::max(0.f,free-.15f) : wanted;
    };
    if (camera_ == VehicleCamera::Cabin) {
        // Olhos firmes: sem a arfagem e a rolagem do chassi, e com a altura filtrada.
        vec3 level = position()+glm::angleAxis(-yaw(),up)*(glm::inverse(physics_->pose().rotation)*(eye-position()));
        if (dt <= 0 || std::abs(steadyHeight_-level.y) > 1.f) steadyHeight_ = level.y;
        steadyHeight_ += (level.y-steadyHeight_)*std::min(1.f,dt*3.f);
        level.y = steadyHeight_;
        view_.eye = glm::mix(level,eye,sway_);
    } else if (camera_ == VehicleCamera::Shoulder) {
        view_.eye = clearCamera(eye,local({profile_.shoulder.x,profile_.shoulder.y,
                                         passenger ? -profile_.shoulder.z : profile_.shoulder.z}));
    } else {
        const vec3 pivot = local({0,1.6f,0});
        vec3 wanted = pivot-view_.forward*std::abs(profile_.chase.x)+up*(profile_.chase.y-1.6f);
        if (const auto floor = player_.ground(wanted+up*.5f)) wanted.y = std::max(wanted.y,*floor+.3f);
        view_.eye = clearCamera(pivot,wanted);
    }
    if (passage_) view_.eye = glm::mix(passage_->eye,view_.eye,glm::smoothstep(0.f,1.f,seating()));
}

float Driving::doorOpening(bool passenger) const {
    const float clock = doorClock_[passenger];
    return clock < doorTime ? std::sin(glm::pi<float>()*clock/doorTime) : 0.f;
}

void Driving::present(View& view) const {
    const auto pose = physics_->pose();
    VehicleView out;
    out.present = true;
    out.position = room_.frame.toGlobal(LocalPoint{pose.position}).value;
    out.rotation = pose.rotation;
    const auto& wheels = physics_->wheels();
    for (size_t i = 0; i < wheels.size(); ++i) out.spin[i] = wheels[i].spin, out.travel[i] = wheels[i].travel;
    out.steer = (wheels[0].steer+wheels[1].steer)*.5f;
    out.steeringWheel = steering_;
    for (size_t i = 0; i < 2; ++i)
        out.doors[i] = doorOpening(i != 0);
    out.tailgate = tailgate_;
    out.wiper = wipers_ ? .5f-.5f*std::cos(clock_*glm::two_pi<float>()*.8f) : 0.f;
    out.speed = speed();
    out.rpm = rpm();
    const bool blink = hazard_ && std::fmod(clock_,1.f) < .5f;
    out.power = engine_ || riding() || radio_;
    out.headlights = headlights_;
    out.hazardFlash = blink;
    out.brake = blink || (riding() && (direction_ < 0 && profile_.automatic ? applied_.throttle : applied_.brake) > .1f);
    out.reverse = engine_ && direction_ < 0;
    view.vehicle = out;
}

void Driving::stance(Stance& pose) const {
    if (!riding()) return;
    pose.firstPerson = true;
    pose.hidden = false;
    pose.armed = false;
    pose.aiming = false;
    pose.tool = {};
    pose.riding = Stance::Riding{&profile_,glm::smoothstep(0.f,1.f,seating()),seat_ == VehicleSeat::Passenger,
                                 shifting_ < 1 ? std::sin(glm::pi<float>()*shifting_) : 0.f,restPose_};
}

VehicleSound Driving::sound() const {
    VehicleSound out;
    out.position = local({profile_.center.x,1.f,profile_.center.y});
    out.motorHz = profile_.motor_hz*std::max(rpm(),profile_.idle)/std::max(profile_.idle,1.f);
    out.hornHz = profile_.horn_hz;
    out.motor = engine_ ? .3f+.5f*std::max(applied_.throttle,applied_.brake*(direction_ < 0)) : 0.f;
    float slip = 0;
    for (const auto& wheel : physics_->wheels()) slip = std::max(slip,wheel.contact ? wheel.slip : 0.f);
    out.skid = std::abs(speed()) > 3.f ? std::clamp((slip-.3f)*1.4f,0.f,1.f) : 0.f;
    out.radio = radio_ ? .35f : 0.f;
    out.horn = horn_;
    out.cabin = riding() && camera_ != VehicleCamera::Chase && seating() >= .5f;
    if (out.cabin) out.opening = doorOpening(seat_ == VehicleSeat::Passenger);
    else if (doorClock_[0] < doorTime || doorClock_[1] < doorTime) {
        const auto doorDistance = [&](vec3 seat) {
            const float side = seat.z >= profile_.center.y ? 1.f : -1.f;
            const vec3 delta = local({seat.x,1.f,profile_.center.y+side*profile_.half.y})-view_.eye;
            return glm::dot(delta,delta);
        };
        out.opening = doorOpening(doorDistance(profile_.passenger) < doorDistance(profile_.seat));
    }
    return out;
}

Json Driving::save() const {
    const auto pose = physics_->exact();
    const glm::dvec3 global = room_.frame.toGlobal(LocalPoint{pose.position}).value;
    Json out{
        {"id",profile_.id},
        {"posicao",{global.x,global.y,global.z}},
        {"rotacao",{pose.rotation.x,pose.rotation.y,pose.rotation.z,pose.rotation.w}},
        {"velocidade",writeVec(physics_->velocity())}, {"giro",writeVec(physics_->angular())},
        {"motor",engine_}, {"freio_de_mao",latched_}, {"farois",headlights_}, {"limpadores",wipers_},
        {"alerta",hazard_}, {"radio",radio_}, {"direcao",direction_}, {"marcha",gear_},
        {"camera",int(camera_)},
        {"contadores",{boardings_,exits_,parkings_,impacts_}}, {"impacto",lastImpact_}};
    if (riding()) out["assento"] = seat_ == VehicleSeat::Passenger ? "passageiro" : "motorista";
    if (!cargo_.empty()) out["carga"] = {{"id",cargo_},{"peso",cargoMass_}};
    if (goal_) {
        const glm::dvec3 to = room_.frame.toGlobal(LocalPoint{*goal_}).value;
        out["destino"] = {{"posicao",{to.x,to.y,to.z}},{"velocidade",goalSpeed_}};
    }
    return out;
}

void Driving::check(const Json& in) const {
    const auto fail = [] { throw std::invalid_argument("o veículo salvo é inválido"); };
    if (!in.is_object()) fail();
    if (in.at("id").get_ref<const std::string&>() != profile_.id) throw std::invalid_argument("o veículo salvo é de outro modelo");
    const Json& at = in.at("posicao");
    if (!at.is_array() || at.size() != 3) fail();
    for (const Json& value : at) if (!std::isfinite(value.get<double>())) fail();
    const Json& turn = in.at("rotacao");
    if (!turn.is_array() || turn.size() != 4) fail();
    float length = 0;
    for (const Json& value : turn) length += value.get<float>()*value.get<float>();
    if (!(length > .5f && length < 1.5f)) fail();
    readVec(in.at("velocidade"));
    readVec(in.at("giro"));
    for (const char* name : {"motor","freio_de_mao","farois","limpadores","alerta","radio"}) (void)in.at(name).get<bool>();
    const int direction = in.at("direcao").get<int>(), camera = in.at("camera").get<int>();
    (void)in.at("marcha").get<int>();
    if ((direction != 1 && direction != -1) || camera < 0 || camera > 2) fail();
    const Json& counts = in.at("contadores");
    if (!counts.is_array() || counts.size() != 4) fail();
    for (const Json& value : counts) (void)value.get<unsigned>();
    (void)in.at("impacto").get<float>();
    if (in.contains("assento")) {
        const auto& seat = in.at("assento").get_ref<const std::string&>();
        if (seat != "motorista" && seat != "passageiro") fail();
    }
    if (in.contains("carga")) {
        (void)in.at("carga").at("id").get<std::string>();
        if (!(in.at("carga").at("peso").get<float>() >= 0)) fail();
    }
    if (in.contains("destino")) {
        const Json& to = in.at("destino").at("posicao");
        if (!to.is_array() || to.size() != 3) fail();
        for (const Json& value : to) (void)value.get<double>();
        (void)in.at("destino").at("velocidade").get<float>();
    }
}

void Driving::load(const Json& in) {
    check(in);
    const auto point = [&](const Json& at) {
        return vec3(room_.frame.toLocal(GlobalPoint{{at[0].get<double>(),at[1].get<double>(),at[2].get<double>()}}).value);
    };
    const Json& turn = in.at("rotacao");
    const glm::quat rotation(turn[3].get<float>(),turn[0].get<float>(),turn[1].get<float>(),turn[2].get<float>());
    physics_->place({point(in.at("posicao")),rotation},readVec(in.at("velocidade")),readVec(in.at("giro")));
    engine_ = in.at("motor").get<bool>();
    latched_ = handbrake_ = in.at("freio_de_mao").get<bool>();
    headlights_ = in.at("farois").get<bool>();
    wipers_ = in.at("limpadores").get<bool>();
    hazard_ = in.at("alerta").get<bool>();
    radio_ = in.at("radio").get<bool>();
    direction_ = in.at("direcao").get<int>();
    gear_ = std::clamp(in.at("marcha").get<int>(),1,std::max(1,int(profile_.gears.size())));
    camera_ = VehicleCamera(in.at("camera").get<int>());
    const Json& counts = in.at("contadores");
    boardings_ = counts[0], exits_ = counts[1], parkings_ = counts[2], impacts_ = counts[3];
    lastImpact_ = in.at("impacto").get<float>();
    cargo_.clear();
    cargoMass_ = 0;
    if (in.contains("carga")) cargo_ = in.at("carga").at("id"), cargoMass_ = in.at("carga").at("peso");
    goal_.reset();
    if (in.contains("destino")) goal_ = point(in.at("destino").at("posicao")), goalSpeed_ = in.at("destino").at("velocidade");
    steering_ = 0;
    moved_ = 0;
    brakeHeld_ = throttleHeld_ = false;
    applied_ = {};
    doorClock_ = {doorTime,doorTime};
    tailgate_ = tailgateHold_ = 0;
    resting_ = false;
    restPose_ = 0.f;
    passage_.reset();
    seat_ = VehicleSeat::None;
    if (player_.riding()) player_.rise(); // A chegada embarcada não vale sobre o que foi guardado.
    if (in.contains("assento")) sit(in.at("assento") == "passageiro");
}

void Driving::translate(vec3 d) {
    physics_->translate(d);
    if (goal_) *goal_ += d;
    if (passage_) passage_->foot += d, passage_->eye += d;
}

} // namespace venn
