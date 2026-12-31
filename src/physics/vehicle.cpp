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
#include <bit>
#include <chrono>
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
    std::optional<GroundSample> sample;
    bool slab = false, sheltered = room.zone(at+vec3(0,.1f,0)) != nullptr;
    room.slabsAlong(p,p,0,[&](int i) {
        const auto& one = room.slabs[i];
        if (inside(p,one.low,one.high)) {
            slab |= std::abs(one.top-at.y) <= .08f;
            sheltered |= one.bottom > at.y+1.5f;
        }
        return false;
    });
    if (slab) dry = .95f, wet = .65f;
    else if (!room.paved(p) && room.heightGrid) {
        sample = room.heightGrid->sampleResident(room.terrainXZ(p));
        if (sample && !room.heightGrid->palette.empty()) dry = sample->dry, wet = sample->wet;
        else dry = .85f, wet = .6f;
    }
    const float t = sheltered ? 0.f : std::clamp(wetness,0.f,1.f);
    const float baseGrip = std::lerp(dry,wet,t);
    const float grip = baseGrip*(1.f-.8f*std::clamp(room.slip(at,0.f),0.f,1.f));
    const float loose = std::clamp(1.f-baseGrip,0.f,1.f);
    const float legacy = .012f+.18f*loose*loose;
    // Cada canal pintado com resistência própria substitui sua parcela do cálculo antigo.
    double adjustment = 0.;
    if (sample) for (size_t k = 0; k < sample->count; ++k) {
        const auto& material = room.heightGrid->palette[sample->channels[k]];
        if (material.rolling)
            adjustment += sample->weights[k]*(std::lerp(material.rolling->x,material.rolling->y,t)-legacy);
    }
    return {std::clamp(grip,.08f,1.2f),std::clamp(float(legacy+adjustment),0.f,1.f)};
}

enum class SupportState : uint8_t { Ready, Outside, Page, Collider, Water };
using Measure = VehicleFrameMeasure;
using Clock = std::chrono::steady_clock;

double milliseconds(Clock::duration time) { return std::chrono::duration<double,std::milli>(time).count(); }

void countGuard(Measure& m, SupportState ground, bool ahead) {
    using R = Measure::Reason;
    const R reason = ground == SupportState::Page ? (ahead ? R::AheadPage : R::CurrentPage) :
        ground == SupportState::Collider ? (ahead ? R::AheadCollider : R::CurrentCollider) :
        ground == SupportState::Water ? R::Water : ground == SupportState::Outside ? R::Outside : R::Free;
    if (reason != R::Free) m.reason = reason, m.heldSeconds += tick;
    ++m.reasons[reason];
}

std::optional<uint64_t> terrainCell(const HeightGrid& grid, glm::dvec2 xz) {
    constexpr uint32_t side = 128; // Mesma divisão de solids::terrainCells.
    const auto x = detail::cellCoord(xz.x,grid.origin.x,grid.spacing,grid.nx);
    const auto z = detail::cellCoord(xz.y,grid.origin.y,grid.spacing,grid.nz);
    if (!x || !z) return {};
    const auto cellX = std::min(uint32_t(*x),grid.nx-1)/side;
    const auto cellZ = std::min(uint32_t(*z),grid.nz-1)/side;
    return (uint64_t(cellZ)<<32)|cellX;
}

bool onSlab(const Room& room, vec3 at, float reachDown) {
    const vec2 p{at.x,at.z};
    return room.slabsAlong(p,p,0.f,[&](int i) {
        const auto& slab = room.slabs[i];
        return std::abs(slab.top-at.y) <= reachDown && inside(p,slab.low,slab.high);
    });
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
    struct Terrain { JPH::BodyID id; solids::TerrainCooker::Ticket ticket; };
    static constexpr size_t maxTerrain = 32;
    std::map<uint64_t,Terrain> terrain;
    std::shared_ptr<const HeightGrid> grid;
    uint64_t groundRevision = 0;
    solids::TerrainCooker::Input geometry;
    std::vector<uint64_t> cells, scanCells;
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
    const Room* stepRoom = nullptr;
    float stepWetness = 0;
    JPH::ShapeRefC chassisBoxes;
    JPH::MassProperties emptyMass;
    float payload = 0;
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
        // Permite que a suspensão estabilize a carga antes do sono.
        auto settings = world.GetPhysicsSettings();
        settings.mPointVelocitySleepThreshold = .005f;
        world.SetPhysicsSettings(settings);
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

    void clearFixed() {
        for (const JPH::BodyID id : fixed) destroy(id);
        fixed.clear();
        built = nullptr;
    }

    void clearTerrain() {
        for (const auto& [cell,entry] : terrain) if (!entry.id.IsInvalid()) destroy(entry.id);
        terrain.clear();
    }

    void clear() {
        clearFixed();
        clearTerrain();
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
        chassisBoxes = compound.Get();
        JPH::OffsetCenterOfMassShapeSettings weighted(toJolt(profile.com)-chassisBoxes->GetCenterOfMass(),chassisBoxes);
        const auto offset = weighted.Create();
        if (offset.HasError()) throw std::runtime_error("Não foi possível criar o centro de massa do veículo");
        emptyMass = offset.Get()->GetMassProperties();
        emptyMass.ScaleToMass(profile.mass);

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
        constraint->SetPostCollideCallback([this](JPH::VehicleConstraint& vehicle, const JPH::PhysicsStepListenerContext&) {
            JPH::Body* body = vehicle.GetVehicleBody();
            const JPH::Vec3 velocity = body->GetLinearVelocity();
            JPH::Vec3 drag = JPH::Vec3::sZero();
            for (size_t i = 0; i < wheels.size(); ++i) {
                const auto* wheel = vehicle.GetWheel(JPH::uint(i));
                Wheel& out = wheels[i];
                if (!wheel->HasContact()) {
                    out.grip = 1.f;
                    out.rollingResistance = 0.f;
                    continue;
                }
                const SurfaceGrip surface = ground(*stepRoom,fromJolt(wheel->GetContactPosition()),stepWetness);
                out.grip = surface.grip;
                out.rollingResistance = surface.resistance;
                const JPH::Vec3 normal = wheel->GetContactNormal();
                const JPH::Vec3 tangent = velocity-normal*velocity.Dot(normal);
                if (tangent.LengthSq() > .15f*.15f)
                    drag += tangent.Normalized()*out.rollingResistance;
            }
            if (body->IsActive()) body->AddForce(-drag*((profile.mass+payload)*9.81f*.25f));
        });
        constraint->SetCombineFriction([this](JPH::uint wheel, float& longitudinal, float& lateral, const JPH::Body&,
                                              const JPH::SubShapeID&) {
            longitudinal *= wheels[wheel].grip;
            lateral *= wheels[wheel].grip;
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
        clearFixed();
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
    }

    // Pedidos em XZ global vão primeiro para o próprio apoio, depois seguem pela trajetória de frenagem.
    void prepareGround(const Room& room, std::span<const vec3> course, float width, Measure* measured) {
        const auto& next = room.heightGrid;
        const uint64_t revision = next ? next->geometryRevision() : 0;
        if (grid != next || groundRevision != revision) {
            if (measured) for (const auto& [key,entry] : terrain) {
                measured->removed += !entry.id.IsInvalid();
                measured->discarded += entry.id.IsInvalid() && bool(entry.ticket);
            }
            clearTerrain();
            grid = next;
            groundRevision = revision;
            geometry = grid && grid->fileSource ? solids::TerrainCooker::shared().geometry(grid) : nullptr;
        }
        if (!grid) return;
        if (measured) measured->revision = revision;
        cells.clear();
        const auto collect = [&](vec3 a, vec3 b, float margin) {
            if (cells.size() >= maxTerrain) return;
            const vec3 pad{margin,0.f,margin};
            scanCells.clear();
            solids::terrainCells(*grid,room.frame,{glm::min(a,b)-pad,glm::max(a,b)+pad},scanCells);
            for (const auto key : scanCells) {
                if (std::ranges::find(cells,key) == cells.end()) cells.push_back(key);
                if (cells.size() >= maxTerrain) break;
            }
        };
        collect(current.position,current.position,std::hypot(profile.half.x+std::abs(profile.center.x),width)+.5f);
        for (size_t i = 1; i < course.size(); ++i) collect(course[i-1],course[i],width);
        collect(current.position,current.position,reach);
        std::erase_if(terrain,[&](const auto& pair) {
            if (std::ranges::find(cells,pair.first) != cells.end()) return false;
            if (!pair.second.id.IsInvalid()) {
                destroy(pair.second.id);
                if (measured) ++measured->removed;
            } else if (measured && pair.second.ticket) ++measured->discarded;
            return true;
        });
        if (measured) measured->wanted = uint32_t(cells.size());
        unsigned published = 0;
        for (const auto key : cells) {
            auto& entry = terrain.try_emplace(key).first->second;
            if (!entry.id.IsInvalid()) {
                if (measured) ++measured->retained;
                continue;
            }
            if (!geometry) {
                entry.id = add(solids::terrainShape(*grid,room.frame,key),vec3(0),JPH::Quat::sIdentity(),
                               JPH::EMotionType::Static,fixedLayer);
                if (measured) ++measured->inserted, measured->publishedKey = key;
                continue;
            }
            auto& cooker = solids::TerrainCooker::shared();
            if (!entry.ticket) {
                bool reused = false;
                entry.ticket = cooker.request(geometry,key,measured ? &reused : nullptr);
                if (measured) {
                    if (!entry.ticket) ++measured->full;
                    else if (reused) ++measured->shared;
                    else ++measured->requests;
                }
            }
            if (published >= 2) continue;
            const auto done = cooker.poll(entry.ticket);
            if (!done) continue;
            if (done->error) std::rethrow_exception(done->error);
            entry.id = add(done->shape,room.frame.toLocal(GlobalPoint{done->anchor}).value,JPH::Quat::sIdentity(),
                           JPH::EMotionType::Static,fixedLayer);
            ++published;
            if (measured) {
                ++measured->prepared;
                ++measured->inserted;
                measured->publishedKey = key;
                measured->prepareMs = std::max(measured->prepareMs,done->prepareMs);
                measured->publishMs = std::max(measured->publishMs,milliseconds(Clock::now()-done->finished));
            }
        }
    }

    SupportState support(const Room& room, vec3 at, bool ahead, uint64_t* key = nullptr) const {
        if (key) *key = UINT64_MAX;
        if (!grid) {
            const solids::Area lot = solids::openLot(room);
            return inside({at.x,at.z},{lot.low.x+1.f,lot.low.z+1.f},{lot.high.x-1.f,lot.high.z-1.f})
                ? SupportState::Ready : SupportState::Outside;
        }
        if (onSlab(room,at,profile.suspension+profile.radius*.35f)) return SupportState::Ready;
        const auto xz = room.terrainXZ({at.x,at.z});
        const auto cell = terrainCell(*grid,xz);
        if (!cell) return SupportState::Outside;
        if (key) *key = *cell;
        const auto found = terrain.find(*cell);
        if (found == terrain.end() || found->second.id.IsInvalid()) return SupportState::Collider;
        const auto sample = grid->sampleResident(xz);
        if (!sample) return SupportState::Page;
        if (ahead && grid->waterDepth(xz,sample->height) > .7) return SupportState::Water;
        return SupportState::Ready;
    }

    SupportState footprint(const Room& room, vec3 offset, bool ahead, uint64_t* key = nullptr) const {
        for (const vec3 mount : profile.wheels) {
            const vec3 point = current.position+current.rotation*(mount-vec3(0,profile.radius,0))+offset;
            const SupportState ready = support(room,point,ahead,key);
            if (ready != SupportState::Ready) return ready;
        }
        return SupportState::Ready;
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

    struct Forecast {
        std::array<vec3,5> course;
        vec3 travel;
        float sense, pace, width, brake, pageMs;
    };

    Forecast forecast(const Room& room, vec3 velocity, const DriveInput& use) const {
        const vec3 nose = current.rotation*vec3(1,0,0);
        const float along = glm::dot(velocity,nose);
        const float sense = std::abs(along) > .4f ? (along > 0 ? 1.f : -1.f) : float(use.direction);
        const vec3 flatNose(nose.x,0,nose.z), flatVelocity(velocity.x,0,velocity.z);
        const float pace = glm::length(flatVelocity);
        const float noseLength = glm::length(flatNose);
        const vec3 travel = pace > .4f ? flatVelocity/pace :
            noseLength > .001f ? flatNose*(sense/noseLength) : vec3(sense,0,0);
        const vec3 side = glm::cross(travel,vec3(0,1,0));
        float grip = 1.f;
        for (const auto& wheel : wheels) if (wheel.contact) grip = std::min(grip,wheel.grip);
        const float deceleration = std::max(grip,.15f)*9.81f*.7f;
        const float brake = pace*pace/(2.f*deceleration)+.8f;
        const bool streaming = room.heightGrid && room.heightGrid->fileSource;
        const float pageTime = streaming ? float(room.heightGrid->prefetchLatencySeconds()) : 0.f;
        const float latency = pageTime+(streaming ? float(solids::TerrainCooker::shared().latencySeconds()) : 0.f);
        const float horizon = brake + pace*std::max(.25f,latency+float(tick*maxTicks));
        const float wheelbase = std::max(.5f,std::abs((profile.wheels[0].x+profile.wheels[1].x-profile.wheels[2].x-profile.wheels[3].x)*.5f));
        const float curvature = std::clamp(sense*std::tan(use.steer*profile.steer),-2.f,2.f)/wheelbase;
        const float bumper = profile.half.x+.2f+profile.center.x*sense;
        const vec3 start = current.position+travel*bumper+side*(profile.center.y*sense);
        const auto arc = [&](float d) {
            const float turn = std::clamp(d*curvature,-1.25f,1.25f);
            if (std::abs(curvature) <= .00001f) return start+travel*d;
            const vec3 bend = start+(travel*std::sin(turn)+side*(1.f-std::cos(turn)))/curvature;
            const float remainder = d-turn/curvature;
            return bend + (travel*std::cos(turn)+side*std::sin(turn))*remainder;
        };
        return {{current.position,start,arc(brake*.5f),arc(brake),arc(horizon)},
                travel,sense,pace,profile.half.y+.45f,brake,pageTime*1000.f};
    }

    SupportState crossCells(const Room& room, vec3 a, vec3 b, uint64_t* key, vec3* point) const {
        if (grid) {
            const auto from = room.terrainXZ({a.x,a.z});
            const auto to = room.terrainXZ({b.x,b.z});
            const auto delta = to-from;
            const double size = 128.0*grid->spacing;
            if (size > 0.) {
                std::array<double,2> edge{2.,2.}, stride{2.,2.};
                for (int axis = 0; axis < 2; ++axis) {
                    if (delta[axis] == 0.) continue;
                    const double s = delta[axis] > 0. ? 1. : -1.;
                    const double f = (from[axis]-grid->origin[axis])/size;
                    const double next = s > 0. ? std::floor(f)+1. : std::ceil(f)-1.;
                    edge[axis] = ((next-f)*size)/delta[axis];
                    stride[axis] = size/std::abs(delta[axis]);
                }
                for (size_t n = 0; n < maxTerrain; ++n) {
                    const double t = std::min(edge[0],edge[1]);
                    if (t >= 1.) break;
                    // Entra no bloco, inclusive no encontro diagonal de dois limites.
                    for (int axis = 0; axis < 2; ++axis)
                        if (edge[axis] <= t+1e-7) edge[axis] += stride[axis];
                    const double inward = std::min({std::min(edge[0],edge[1]),1.})-t;
                    const float probe = float(t+std::min(inward*.5,.02/std::max(glm::length(delta),.02)));
                    const vec3 at = glm::mix(a,b,probe);
                    if (const SupportState check = support(room,at,true,key); check != SupportState::Ready) {
                        if (point) *point = at;
                        return check;
                    }
                    if (n+1 == maxTerrain) {
                        if (point) *point = at;
                        return SupportState::Collider;
                    }
                }
            }
        }
        if (point) *point = b;
        return support(room,b,true,key);
    }

    void guard(const Room& room, vec3 velocity, DriveInput& use, const Forecast& path, Measure* measured) {
        const vec3 side = glm::cross(path.travel,vec3(0,1,0));
        const float wheelFloor = (profile.wheels[0].y+profile.wheels[1].y)*.5f-profile.radius;
        vec3 at;
        uint64_t key;
        auto* blockKey = measured ? &key : nullptr;
        const vec3 move = vec3(velocity.x,0,velocity.z)*tick;
        SupportState reason = footprint(room,move,true,blockKey);
        if (measured) at = current.position+move;
        for (const float lateral : {-path.width,0.f,path.width}) {
            if (reason != SupportState::Ready) break;
            at = path.course[1]+move+vec3(0,wheelFloor,0)+side*lateral;
            reason = support(room,at,true,blockKey);
        }
        const bool edge = reason != SupportState::Ready;
        blocked = edge;
        for (size_t j = 1; !blocked && j < 3; ++j) {
            for (const float lateral : {-path.width,0.f,path.width}) {
                const vec3 offset = side*lateral+vec3(0,wheelFloor,0);
                reason = crossCells(room,path.course[j]+offset,path.course[j+1]+offset,blockKey,measured ? &at : nullptr);
                if (reason != SupportState::Ready) {
                    blocked = true;
                    break;
                }
            }
        }
        if (measured) {
            countGuard(*measured,reason,true);
            if (blocked) {
                const float distance = glm::distance(vec2(at.x,at.z),vec2(current.position.x,current.position.z));
                if (measured->gap < 0.f || distance < measured->gap) {
                    measured->gap = distance;
                    measured->gapKey = key;
                }
            }
        }
        if (!blocked) return;
        const bool toward = path.sense == float(use.direction);
        if (toward) use.throttle = 0;
        if (path.pace > .1f) use.brake = 1;
        if (!edge) return;
        const float out = glm::dot(velocity,path.travel);
        if (out > 0) bodies().SetLinearVelocity(chassis->GetID(),toJolt(velocity-path.travel*out));
        if (toward) use.brake = 1;
    }

    void step(const Room& room, const DriveInput& input, float wetness, const Forecast& path, Measure* measured) {
        const vec3 velocity = fromJolt(chassis->GetLinearVelocity());
        const float speed = glm::length(velocity);
        DriveInput use = input;
        guard(room,velocity,use,path,measured);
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

        if (speed > .15f && chassis->IsActive())
            bodies().AddForce(chassis->GetID(),toJolt(-velocity*speed*.55f)); // Arrasto do ar.
        stepRoom = &room;
        stepWetness = wetness;
        const auto started = measured ? Clock::now() : Clock::time_point{};
        const auto error = world.Update(tick,1,&temp,&jobs);
        if (measured) measured->joltMs += milliseconds(Clock::now()-started);
        stepRoom = nullptr;
        if (error != JPH::EPhysicsUpdateError::None)
            throw std::runtime_error("A física do veículo excedeu um limite do Jolt");
        const vec3 after = fromJolt(chassis->GetLinearVelocity());
        const float change = glm::length(after-velocity-vec3(0,-9.81f*tick,0));
        if (change > 1.2f) impact = std::max(impact,change);
        previous = current;
        current = read();
        uint32_t mask = 0;
        for (size_t i = 0; i < 4; ++i) {
            const auto* wheel = static_cast<const JPH::WheelWV*>(constraint->GetWheel(JPH::uint(i)));
            Wheel& out = wheels[i];
            out.contact = wheel->HasContact();
            out.travel = rest-wheel->GetSuspensionLength();
            out.spin = wheel->GetRotationAngle();
            out.steer = -wheel->GetSteerAngle();
            out.slip = out.contact ? std::min(1.f,std::abs(wheel->mLongitudinalSlip)+std::abs(wheel->mLateralSlip)) : 0.f;
            out.normalLoad = out.contact ? std::max(0.f,wheel->GetSuspensionLambda()/tick) : 0.f;
            if (measured && out.contact) mask |= 1u << i;
        }
        if (measured) {
            ++measured->steps;
            measured->mask = mask;
            measured->minContacts = std::min(measured->minContacts,uint32_t(std::popcount(mask)));
            measured->zeroRun = mask ? 0 : measured->zeroRun+1;
            measured->maxZeroRun = std::max(measured->maxZeroRun,measured->zeroRun);
            measured->velocity = after;
        }
    }

    void advance(const Room& room, float dt, const DriveInput& input, float wetness, Measure* measured) {
        const vec3 velocity = fromJolt(chassis->GetLinearVelocity());
        const Forecast path = forecast(room,velocity,input);
        if (measured) {
            measured->sample = true;
            measured->before = room.frame.toGlobal(LocalPoint{current.position}).value;
            measured->velocity = velocity;
            measured->width = path.width+profile.half.x+.5f;
            measured->brake = path.brake;
            measured->pageMs = path.pageMs;
            for (size_t i = 1; i < path.course.size(); ++i)
                measured->length += glm::distance(path.course[i-1],path.course[i]);
        }
        if (room.heightGrid && room.heightGrid->fileSource) {
            std::array<glm::dvec2,5> global;
            for (size_t i = 0; i < global.size(); ++i)
                global[i] = room.terrainXZ({path.course[i].x,path.course[i].z});
            HeightGrid::CorridorMeasure corridor{};
            room.heightGrid->prefetchCorridor(global,path.width+profile.half.x+.5f,measured ? &corridor : nullptr);
            if (measured) {
                ++measured->corridors;
                measured->pages = corridor.pages;
                measured->missingPages = corridor.missing;
                measured->replacedPages = corridor.queued;
                measured->obsoletePages = corridor.obsolete;
            }
        }
        prepareGround(room,path.course,path.width,measured);
        accumulator = std::min(accumulator+std::max(dt,0.f),tick*maxTicks);
        while (accumulator >= tick) {
            // Sem apoio publicado sob uma roda, não execute Jolt nem acumule tempo para alcançá-lo.
            const SupportState support = footprint(room,vec3(0),false,measured ? &measured->supportKey : nullptr);
            if (support != SupportState::Ready) {
                if (measured) {
                    ++measured->noStep;
                    measured->discardedSeconds += accumulator;
                    measured->gapKey = measured->supportKey;
                    measured->gap = 0.f;
                    countGuard(*measured,support,false);
                    measured->heldSeconds += accumulator-tick;
                }
                blocked = true;
                previous = current;
                accumulator = 0;
                break;
            }
            step(room,input,wetness,path,measured);
            accumulator -= tick;
        }
        if (measured) measured->after = room.frame.toGlobal(LocalPoint{current.position}).value;
    }
};

VehiclePhysics::VehiclePhysics(const VehicleProfile& profile) : impl(std::make_unique<Impl>(profile)) {}
VehiclePhysics::~VehiclePhysics() = default;
void VehiclePhysics::place(const Pose& pose, vec3 velocity, vec3 angular) { impl->place(pose,velocity,angular); }
void VehiclePhysics::surroundings(const Room& room, const View* view, std::span<const Body> moving) {
    impl->surroundings(room,view,moving);
}
void VehiclePhysics::load(float kg) {
    kg = std::max(kg,0.f);
    if (kg == impl->payload) return;
    const auto& profile = impl->profile;
    const float mass = profile.mass+kg;
    const vec3 com = (profile.com*profile.mass+profile.hold*kg)/mass;
    JPH::OffsetCenterOfMassShapeSettings weighted(toJolt(com)-impl->chassisBoxes->GetCenterOfMass(),impl->chassisBoxes);
    const auto shape = weighted.Create();
    if (shape.HasError()) throw std::runtime_error("Não foi possível criar o centro de massa do veículo");
    JPH::MassProperties properties = impl->emptyMass;
    properties.Translate(toJolt(profile.com-com));
    JPH::MassProperties cargo;
    cargo.mMass = kg;
    cargo.Translate(toJolt(profile.hold-com));
    for (int i = 0; i < 3; ++i)
        properties.mInertia.SetColumn4(i,properties.mInertia.GetColumn4(i)+cargo.mInertia.GetColumn4(i));
    properties.mMass = mass;
    JPH::Body* chassis = impl->chassis;
    const JPH::RVec3 oldCOM = chassis->GetCenterOfMassPosition();
    const JPH::Vec3 velocity = chassis->GetLinearVelocity();
    const JPH::Vec3 omega = chassis->GetAngularVelocity();
    impl->bodies().SetShape(chassis->GetID(),shape.Get(),false,JPH::EActivation::Activate);
    JPH::MotionProperties* motion = chassis->GetMotionProperties();
    motion->SetMassProperties(motion->GetAllowedDOFs(),properties);
    const JPH::Vec3 deltaCOM(chassis->GetCenterOfMassPosition()-oldCOM);
    impl->bodies().SetLinearVelocity(chassis->GetID(),velocity+omega.Cross(deltaCOM));
    impl->payload = kg;
}
void VehiclePhysics::advance(const Room& room, float dt, const DriveInput& input, float wetness, Measure* measured) {
    impl->advance(room,dt,input,wetness,measured);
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
    // A forma continua no mesmo bloco global e a pendência também. Só muda a posição local do corpo.
    for (const auto& [cell,entry] : impl->terrain) if (!entry.id.IsInvalid()) {
        auto& bodies = impl->bodies();
        bodies.SetPosition(entry.id,bodies.GetPosition(entry.id)+toJolt(d),JPH::EActivation::DontActivate);
    }
    impl->clearFixed();
}
} // namespace venn
