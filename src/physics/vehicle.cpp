#include "vehicle.hpp"
#include "solids.hpp"
#include "../world/room.hpp"
#include "../render/view.hpp"

#include <Jolt/Jolt.h>
#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayerInterfaceTable.h>
#include <Jolt/Physics/Collision/BroadPhase/ObjectVsBroadPhaseLayerFilterTable.h>
#include <Jolt/Physics/Collision/ObjectLayerPairFilterTable.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/OffsetCenterOfMassShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Vehicle/VehicleCollisionTester.h>
#include <Jolt/Physics/Vehicle/VehicleConstraint.h>
#include <Jolt/Physics/Vehicle/WheeledVehicleController.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <stdexcept>
#include <utility>
#include <vector>

namespace venn {
namespace {
using glm::vec2;
using glm::vec3;

constexpr JPH::ObjectLayer fixedLayer = 0, chassisLayer = 1, movingLayer = 2;
constexpr float tick = 1.f/120.f;
constexpr int maxTicks = 12;
constexpr float reach = 24.f, drift = 8.f; // Meio lado da área com colisores e quanto se anda antes de refazê-la.
constexpr size_t maxMoving = 48;

JPH::Vec3 toJolt(vec3 v) { return {v.x,v.y,v.z}; }
vec3 fromJolt(JPH::Vec3Arg v) { return {v.GetX(),v.GetY(),v.GetZ()}; }
JPH::Quat toJolt(const glm::quat& q) { return {q.x,q.y,q.z,q.w}; }
glm::quat fromJolt(JPH::QuatArg q) { return {q.GetW(),q.GetX(),q.GetY(),q.GetZ()}; }

bool inside(vec2 p, vec2 low, vec2 high) { return p.x >= low.x && p.x <= high.x && p.y >= low.y && p.y <= high.y; }

// Atrito do piso seco e, molhado, pela chuva. Calçada e laje valem asfalto e concreto; o relevo usa a paleta dele.
struct SurfaceGrip { float grip, resistance; };
SurfaceGrip ground(const Room& room, vec3 at, float wetness) {
    const vec2 p{at.x,at.z};
    float dry = 1.f, wet = .72f;
    const bool slab = room.slabsAlong(p,p,0,[&](int i) { return inside(p,room.slabs[i].low,room.slabs[i].high); });
    if (slab) dry = .95f, wet = .65f;
    else if (!room.paved(p) && room.heightGrid) {
        const auto sample = room.heightGrid->sample(room.terrainXZ(p));
        if (sample && !room.heightGrid->palette.empty()) dry = sample->dry, wet = sample->wet;
        else dry = .85f, wet = .6f;
    }
    const float t = std::clamp(wetness,0.f,1.f);
    const float grip = (dry+(wet-dry)*t)*(1.f-.8f*std::clamp(room.slip(at,wetness),0.f,1.f));
    const float loose = std::clamp(1.f-dry,0.f,1.f);
    return {std::clamp(grip,.08f,1.2f),.012f+.18f*loose*loose};
}

// Chão já lido sob `at`: com relevo, a página residente e dentro da grade; sem ele, dentro do lote aberto.
bool ready(const Room& room, vec3 at) {
    if (!room.heightGrid) {
        const solids::Area lot = solids::openLot(room);
        return inside({at.x,at.z},{lot.low.x+1.f,lot.low.z+1.f},{lot.high.x-1.f,lot.high.z-1.f});
    }
    const auto xz = room.terrainXZ({at.x,at.z});
    room.heightGrid->prefetch(xz);
    return room.heightGrid->availability(xz) == HeightGrid::Availability::Ready && room.heightGrid->sample(xz).has_value();
}

// Chão pronto e sem água funda.
bool passable(const Room& room, vec3 at) {
    if (!ready(room,at)) return false;
    if (!room.heightGrid) return true;
    const auto xz = room.terrainXZ({at.x,at.z});
    return room.heightGrid->waterDepth(xz,room.heightGrid->sample(xz)->height) <= .7;
}
} // namespace

struct VehiclePhysics::Impl {
    std::shared_ptr<const solids::JoltRuntime> runtime = solids::joltRuntime();
    VehicleProfile profile;
    JPH::BroadPhaseLayerInterfaceTable layers{3,2};
    JPH::ObjectLayerPairFilterTable pairs{3};
    JPH::ObjectVsBroadPhaseLayerFilterTable broad{configure(),2,pairs,3};
    JPH::TempAllocatorImpl temp{16*1024*1024};
    JPH::JobSystemSingleThreaded jobs{JPH::cMaxPhysicsJobs};
    JPH::PhysicsSystem world;
    JPH::Body* chassis = nullptr;
    JPH::Ref<JPH::VehicleConstraint> constraint;
    std::vector<JPH::BodyID> fixed;
    std::map<uint64_t,JPH::BodyID> terrain;
    std::vector<uint64_t> cells;
    struct Moving { JPH::BodyID id; vec3 half; };
    std::vector<Moving> moving;
    // O que os colisores fixos refletem.
    const Room* built = nullptr;
    uint32_t shifted = 0;
    OriginFrame frame;
    vec3 center{};
    std::vector<glm::vec4> doors;
    Pose previous, current;
    float accumulator = 0;
    std::array<Wheel,4> wheels{};
    std::array<float,4> grip{1,1,1,1}, resistance{.012f,.012f,.012f,.012f};
    float rest = 0;      // Comprimento da suspensão com o veículo parado em piso plano.
    float impact = 0;
    bool blocked = false;

    const JPH::BroadPhaseLayerInterface& configure() {
        layers.MapObjectToBroadPhaseLayer(fixedLayer,JPH::BroadPhaseLayer(0));
        layers.MapObjectToBroadPhaseLayer(chassisLayer,JPH::BroadPhaseLayer(1));
        layers.MapObjectToBroadPhaseLayer(movingLayer,JPH::BroadPhaseLayer(1));
        pairs.EnableCollision(chassisLayer,fixedLayer);
        pairs.EnableCollision(chassisLayer,movingLayer);
        return layers;
    }

    JPH::BodyInterface& bodies() { return world.GetBodyInterfaceNoLock(); }

    explicit Impl(const VehicleProfile& value) : profile(value) {
        world.Init(solids::maxFixed+512,1,16384,8192,layers,broad,pairs);
        world.SetGravity({0.f,-9.81f,0.f});
        build();
    }

    ~Impl() {
        if (constraint) {
            world.RemoveStepListener(constraint);
            world.RemoveConstraint(constraint);
        }
        constraint = nullptr;
        clear();
        for (const Moving& one : moving) destroy(one.id);
        if (chassis) destroy(chassis->GetID());
    }

    void destroy(JPH::BodyID id) {
        bodies().RemoveBody(id);
        bodies().DestroyBody(id);
    }

    void clear() {
        for (const JPH::BodyID id : fixed) destroy(id);
        fixed.clear();
        for (const auto& [cell,id] : terrain) destroy(id);
        terrain.clear();
        built = nullptr;
    }

    void build() {
        const float low = std::max(profile.base,profile.radius*1.15f), top = std::max(profile.top,low+.4f);
        const float middle = low+(top-low)*.45f;
        JPH::StaticCompoundShapeSettings shape;
        const auto add = [&](vec3 at, vec3 half) {
            shape.AddShape(toJolt(at),JPH::Quat::sIdentity(),solids::boxShape(half));
        };
        add({profile.center.x,(low+middle)*.5f,profile.center.y},
            {profile.half.x*.98f,(middle-low)*.5f,profile.half.y*.95f});
        add({profile.center.x+profile.half.x*.08f,(middle+top)*.5f,profile.center.y},
            {profile.half.x*.38f,(top-middle)*.5f,profile.half.y*.88f});
        const auto compound = shape.Create();
        if (compound.HasError()) throw std::runtime_error("Não foi possível criar o chassi do veículo");
        const JPH::ShapeRefC boxes = compound.Get();
        JPH::OffsetCenterOfMassShapeSettings weighted(toJolt(profile.com)-boxes->GetCenterOfMass(),boxes);
        const auto offset = weighted.Create();
        if (offset.HasError()) throw std::runtime_error("Não foi possível criar o centro de massa do veículo");

        JPH::BodyCreationSettings settings(offset.Get(),JPH::RVec3::sZero(),JPH::Quat::sIdentity(),
                                           JPH::EMotionType::Dynamic,chassisLayer);
        settings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
        settings.mMassPropertiesOverride.mMass = profile.mass;
        settings.mMotionQuality = JPH::EMotionQuality::LinearCast; // Obstáculos finos são varridos.
        settings.mLinearDamping = 0.f;
        settings.mAngularDamping = .08f;
        settings.mFriction = .35f;
        settings.mRestitution = .05f;
        chassis = bodies().CreateBody(settings);
        if (!chassis) throw std::runtime_error("Não foi possível criar o veículo no Jolt");
        bodies().AddBody(chassis->GetID(),JPH::EActivation::Activate);

        // Sob o peso, a mola cede `sag` a partir da roda solta: em repouso as rodas ficam onde o modelo as tem.
        const float sag = std::min(profile.mass*9.81f/(4.f*profile.spring),profile.suspension*.8f);
        const float shortest = .1f, longest = shortest+profile.suspension;
        rest = longest-sag;
        JPH::VehicleConstraintSettings vehicle;
        vehicle.mUp = JPH::Vec3::sAxisY();
        vehicle.mForward = JPH::Vec3::sAxisX();
        const float torque = profile.brake*profile.radius;
        for (size_t i = 0; i < 4; ++i) {
            auto* wheel = new JPH::WheelSettingsWV;
            const bool front = i < 2;
            wheel->mPosition = toJolt(profile.wheels[i]+vec3(0,rest,0));
            wheel->mSuspensionDirection = -JPH::Vec3::sAxisY();
            wheel->mSteeringAxis = JPH::Vec3::sAxisY();
            wheel->mWheelUp = JPH::Vec3::sAxisY();
            wheel->mWheelForward = JPH::Vec3::sAxisX();
            wheel->mSuspensionMinLength = shortest;
            wheel->mSuspensionMaxLength = longest;
            wheel->mSuspensionSpring = JPH::SpringSettings(JPH::ESpringMode::StiffnessAndDamping,profile.spring,profile.damping);
            wheel->mRadius = profile.radius;
            wheel->mWidth = .25f;
            wheel->mMaxSteerAngle = front ? profile.steer : 0.f;
            wheel->mMaxBrakeTorque = torque*(front ? .3f : .2f);
            wheel->mMaxHandBrakeTorque = front ? 0.f : torque*.6f;
            vehicle.mWheels.push_back(wheel);
        }
        auto* controller = new JPH::WheeledVehicleControllerSettings;
        controller->mEngine.mMaxTorque = profile.torque;
        controller->mEngine.mMinRPM = profile.idle;
        controller->mEngine.mMaxRPM = profile.redline;
        auto& transmission = controller->mTransmission;
        transmission.mMode = profile.automatic ? JPH::ETransmissionMode::Auto : JPH::ETransmissionMode::Manual;
        transmission.mGearRatios.clear();
        for (const float ratio : profile.gears) transmission.mGearRatios.push_back(ratio);
        transmission.mReverseGearRatios = {-profile.reverse};
        transmission.mShiftUpRPM = profile.idle+.72f*(profile.redline-profile.idle);
        transmission.mShiftDownRPM = profile.idle+.25f*(profile.redline-profile.idle);
        // Roda 0 e 2 ficam em +Z, a direita de quem dirige; 1 e 3, à esquerda.
        const auto axle = [&](int left, int right, float share) {
            JPH::VehicleDifferentialSettings differential;
            differential.mLeftWheel = left;
            differential.mRightWheel = right;
            differential.mDifferentialRatio = profile.final_drive;
            differential.mEngineTorqueRatio = share;
            controller->mDifferentials.push_back(differential);
        };
        if (profile.drive == VehicleDrive::Front) axle(1,0,1);
        else if (profile.drive == VehicleDrive::Rear) axle(3,2,1);
        else axle(1,0,.5f), axle(3,2,.5f);
        vehicle.mController = controller;
        for (const auto& [left,right] : {std::pair{1,0},std::pair{3,2}}) {
            JPH::VehicleAntiRollBar bar;
            bar.mLeftWheel = left;
            bar.mRightWheel = right;
            bar.mStiffness = profile.spring*.4f;
            vehicle.mAntiRollBars.push_back(bar);
        }
        constraint = new JPH::VehicleConstraint(*chassis,vehicle);
        constraint->SetVehicleCollisionTester(new JPH::VehicleCollisionTesterCastCylinder(chassisLayer));
        constraint->SetCombineFriction([this](JPH::uint wheel, float& longitudinal, float& lateral, const JPH::Body&,
                                              const JPH::SubShapeID&) {
            longitudinal *= grip[wheel];
            lateral *= grip[wheel];
        });
        world.AddConstraint(constraint);
        world.AddStepListener(constraint);
    }

    JPH::BodyID add(const JPH::ShapeRefC& shape, vec3 at, const JPH::Quat& rotation, JPH::EMotionType type,
                    JPH::ObjectLayer layer) {
        JPH::BodyCreationSettings settings(shape,toJolt(at),rotation,type,layer);
        settings.mFriction = .6f;
        auto* body = bodies().CreateBody(settings);
        if (!body) throw std::runtime_error("Não foi possível criar colisor em volta do veículo");
        bodies().AddBody(body->GetID(),JPH::EActivation::DontActivate);
        return body->GetID();
    }

    bool doorsMoved(const Room& room, const View* view) const {
        if (!view) return false;
        size_t at = 0;
        for (int i = 0; i < std::min(room.doors,int(view->motion.size())); ++i) {
            const vec2 door = room.bodies[size_t(i)].center;
            if (std::abs(door.x-center.x) > reach || std::abs(door.y-center.z) > reach) continue;
            if (at >= doors.size() || doors[at++] != view->motion[size_t(i)]) return true;
        }
        return at != doors.size();
    }

    void surroundings(const Room& room, const View* view, std::span<const Body> others) {
        const bool stale = built != &room || shifted != room.shifted ||
            frame.global() != room.frame.global() ||
            glm::distance(vec2(current.position.x,current.position.z),vec2(center.x,center.z)) > drift ||
            std::abs(current.position.y-center.y) > drift || doorsMoved(room,view);
        if (stale) rebuild(room,view);
        obstacles(others);
    }

    void rebuild(const Room& room, const View* view) {
        if (built != &room || frame.global() != room.frame.global()) {
            for (const auto& [cell,id] : terrain) destroy(id);
            terrain.clear();
        }
        for (const JPH::BodyID id : fixed) destroy(id);
        fixed.clear();
        built = &room;
        shifted = room.shifted;
        frame = room.frame;
        center = current.position;
        const solids::Area area{center-vec3(reach,30.f,reach),center+vec3(reach,30.f,reach)};
        for (const auto& box : solids::fixedBoxes(room,view,&area))
            fixed.push_back(add(solids::boxShape(box.half),box.center,JPH::Quat::sRotation(JPH::Vec3::sAxisY(),box.yaw),
                                JPH::EMotionType::Static,fixedLayer));
        doors.clear();
        if (view) for (int i = 0; i < std::min(room.doors,int(view->motion.size())); ++i) {
            const vec2 door = room.bodies[size_t(i)].center;
            if (std::abs(door.x-center.x) <= reach && std::abs(door.y-center.z) <= reach)
                doors.push_back(view->motion[size_t(i)]);
        }
        if (!room.heightGrid) return;
        cells.clear();
        solids::terrainCells(*room.heightGrid,room.frame,area,cells);
        std::erase_if(terrain,[&](const auto& entry) {
            if (std::ranges::find(cells,entry.first) != cells.end()) return false;
            destroy(entry.second);
            return true;
        });
        for (const uint64_t cell : cells)
            if (!terrain.contains(cell))
                terrain.emplace(cell,add(solids::terrainShape(*room.heightGrid,room.frame,cell),vec3(0),JPH::Quat::sIdentity(),
                                         JPH::EMotionType::Static,fixedLayer));
    }

    void obstacles(std::span<const Body> others) {
        size_t used = 0;
        for (const Body& body : others) {
            if (used == maxMoving) break;
            if (std::abs(body.center.x-current.position.x) > reach || std::abs(body.center.y-current.position.z) > reach) continue;
            const vec3 half{body.half.x,(body.top-body.bottom)*.5f,body.half.y};
            if (std::min({half.x,half.y,half.z}) <= 0.f) continue;
            const vec3 at{body.center.x,(body.top+body.bottom)*.5f,body.center.y};
            const auto turn = JPH::Quat::sRotation(JPH::Vec3::sAxisY(),-std::atan2(body.axis.y,body.axis.x));
            if (used < moving.size() && glm::distance(moving[used].half,half) < .01f)
                bodies().SetPositionAndRotation(moving[used].id,toJolt(at),turn,JPH::EActivation::DontActivate);
            else {
                const Moving made{add(solids::boxShape(half),at,turn,JPH::EMotionType::Kinematic,movingLayer),half};
                if (used < moving.size()) destroy(moving[used].id), moving[used] = made;
                else moving.push_back(made);
            }
            ++used;
        }
        while (moving.size() > used) destroy(moving.back().id), moving.pop_back();
    }

    Pose read() const { return {fromJolt(chassis->GetPosition()),fromJolt(chassis->GetRotation())}; }

    void place(const Pose& pose, vec3 velocity, vec3 angular) {
        bodies().SetPositionAndRotation(chassis->GetID(),toJolt(pose.position),toJolt(glm::normalize(pose.rotation)),
                                        JPH::EActivation::Activate);
        bodies().SetLinearAndAngularVelocity(chassis->GetID(),toJolt(velocity),toJolt(angular));
        for (auto* wheel : constraint->GetWheels()) wheel->SetAngularVelocity(glm::dot(velocity,pose.rotation*vec3(1,0,0))/profile.radius);
        previous = current = pose;
        accumulator = 0;
        impact = 0;
    }

    // Chão pronto na largura do veículo e no sentido em que ele vai: na distância que leva para parar, com o atrito de
    // agora e o tempo de preparo, freia; na borda, tira só a velocidade que leva para fora. O outro sentido fica livre.
    void guard(const Room& room, vec3 velocity, DriveInput& use) {
        const vec3 forward = current.rotation*vec3(1,0,0);
        const float along = glm::dot(velocity,forward);
        const float sense = std::abs(along) > .4f ? (along > 0 ? 1.f : -1.f) : float(use.direction);
        vec3 travel(velocity.x,0,velocity.z);
        const float pace = glm::length(travel);
        travel = pace > .4f ? travel/pace : glm::normalize(vec3(forward.x,0,forward.z))*sense;
        const vec3 across = glm::cross(travel,vec3(0,1,0));
        const float holding = std::max(std::min({grip[0],grip[1],grip[2],grip[3]}),.15f);
        const float distance = pace*.6f + pace*pace/(2.f*9.81f*holding*.7f) + .8f;
        const vec3 front = current.position+travel*(profile.half.x+.2f);
        const auto clear = [&](float ahead) {
            const float half = profile.half.y+ahead*.08f; // Folga para quem vira.
            for (const float side : {-half,0.f,half})
                if (!passable(room,front+travel*ahead+across*side)) return false;
            return true;
        };
        if (room.heightGrid) {
            const vec3 far = front+travel*(distance+pace*3.f);
            room.heightGrid->prefetch(room.terrainXZ({far.x,far.z}));
        }
        const bool edge = !clear(0.f);
        blocked = edge || !clear(distance*.5f) || !clear(distance);
        if (!blocked) return;
        const bool toward = sense == float(use.direction);
        if (toward) use.throttle = 0;
        if (pace > .1f) use.brake = 1;
        if (!edge) return;
        const float out = glm::dot(velocity,travel);
        if (out > 0) bodies().SetLinearVelocity(chassis->GetID(),toJolt(velocity-travel*out));
        if (toward) use.brake = 1;
    }

    void step(const Room& room, const DriveInput& input, float wetness) {
        const vec3 velocity = fromJolt(chassis->GetLinearVelocity());
        const vec3 forward = current.rotation*vec3(1,0,0);
        const float speed = glm::length(velocity);
        DriveInput use = input;
        guard(room,velocity,use);
        // Parado e sem acelerador, os freios seguram na rampa sem tremer.
        if (use.throttle <= 0 && speed < .3f) use.brake = std::max(use.brake,.7f), use.handbrake = true;
        auto* controller = static_cast<JPH::WheeledVehicleController*>(constraint->GetController());
        float drive = float(use.direction)*use.throttle;
        if (!profile.automatic) {
            controller->GetTransmission().Set(use.direction < 0 ? -1 : std::clamp(use.gear,1,int(profile.gears.size())),1.f);
            drive = use.throttle;
        }
        controller->SetDriverInput(drive,use.steer,use.brake,use.handbrake ? 1.f : 0.f);
        if (use.throttle > 0 || use.brake < .5f || std::abs(use.steer) > 0) bodies().ActivateBody(chassis->GetID());

        int touching = 0;
        float drag = 0;
        for (size_t i = 0; i < 4; ++i) if (constraint->GetWheel(JPH::uint(i))->HasContact()) ++touching, drag += resistance[i];
        if (speed > .15f && chassis->IsActive()) {
            vec3 force = -velocity*speed*.55f; // Arrasto do ar.
            if (touching) force -= glm::normalize(velocity)*(drag*.25f*profile.mass*9.81f);
            bodies().AddForce(chassis->GetID(),toJolt(force));
        }
        if (world.Update(tick,1,&temp,&jobs) != JPH::EPhysicsUpdateError::None)
            throw std::runtime_error("A física do veículo excedeu um limite do Jolt");
        const vec3 after = fromJolt(chassis->GetLinearVelocity());
        const float change = glm::length(after-velocity-vec3(0,-9.81f*tick,0));
        if (change > 1.2f) impact = std::max(impact,change);
        previous = current;
        current = read();
        for (size_t i = 0; i < 4; ++i) {
            const auto* wheel = static_cast<const JPH::WheelWV*>(constraint->GetWheel(JPH::uint(i)));
            Wheel& out = wheels[i];
            out.contact = wheel->HasContact();
            out.travel = rest-wheel->GetSuspensionLength();
            out.spin = wheel->GetRotationAngle();
            out.steer = -wheel->GetSteerAngle();
            out.slip = out.contact ? std::min(1.f,std::abs(wheel->mLongitudinalSlip)+std::abs(wheel->mLateralSlip)) : 0.f;
            if (!out.contact) continue;
            const SurfaceGrip under = ground(room,fromJolt(wheel->GetContactPosition()),wetness);
            grip[i] = out.grip = under.grip;
            resistance[i] = under.resistance;
        }
    }

    void advance(const Room& room, float dt, const DriveInput& input, float wetness) {
        accumulator = std::min(accumulator+std::max(dt,0.f),tick*maxTicks);
        while (accumulator >= tick) {
            // Sem chão lido onde está, o veículo espera em vez de cair.
            if (!ready(room,current.position)) {
                accumulator = 0;
                break;
            }
            step(room,input,wetness);
            accumulator -= tick;
        }
    }
};

VehiclePhysics::VehiclePhysics(const VehicleProfile& profile) : impl(std::make_unique<Impl>(profile)) {}
VehiclePhysics::~VehiclePhysics() = default;
void VehiclePhysics::place(const Pose& pose, vec3 velocity, vec3 angular) { impl->place(pose,velocity,angular); }
void VehiclePhysics::surroundings(const Room& room, const View* view, std::span<const Body> moving) {
    impl->surroundings(room,view,moving);
}
void VehiclePhysics::load(float kg) {
    const float mass = impl->profile.mass+std::max(kg,0.f);
    JPH::MotionProperties* motion = impl->chassis->GetMotionProperties();
    if (std::abs(1.f/motion->GetInverseMass()-mass) < .5f) return;
    motion->ScaleToMass(mass);
    impl->bodies().ActivateBody(impl->chassis->GetID());
}
void VehiclePhysics::advance(const Room& room, float dt, const DriveInput& input, float wetness) {
    impl->advance(room,dt,input,wetness);
}
VehiclePhysics::Pose VehiclePhysics::pose() const {
    const float alpha = std::clamp(impl->accumulator/tick,0.f,1.f);
    return {glm::mix(impl->previous.position,impl->current.position,alpha),
            glm::slerp(impl->previous.rotation,impl->current.rotation,alpha)};
}
VehiclePhysics::Pose VehiclePhysics::exact() const { return impl->current; }
glm::vec3 VehiclePhysics::velocity() const { return fromJolt(impl->chassis->GetLinearVelocity()); }
glm::vec3 VehiclePhysics::angular() const { return fromJolt(impl->chassis->GetAngularVelocity()); }
const std::array<VehiclePhysics::Wheel,4>& VehiclePhysics::wheels() const { return impl->wheels; }
float VehiclePhysics::rpm() const {
    return static_cast<const JPH::WheeledVehicleController*>(impl->constraint->GetController())->GetEngine().GetCurrentRPM();
}
int VehiclePhysics::gear() const {
    return static_cast<const JPH::WheeledVehicleController*>(impl->constraint->GetController())->GetTransmission().GetCurrentGear();
}
bool VehiclePhysics::held() const { return impl->blocked; }
float VehiclePhysics::takeImpact() { return std::exchange(impl->impact,0.f); }
void VehiclePhysics::translate(vec3 d) {
    impl->bodies().SetPosition(impl->chassis->GetID(),impl->chassis->GetPosition()+toJolt(d),JPH::EActivation::DontActivate);
    impl->previous.position += d;
    impl->current.position += d;
    impl->center += d;
    impl->clear();
}
} // namespace venn
