#include "rubble.hpp"
#include "exploration.hpp"

#include <Jolt/Jolt.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayerInterfaceTable.h>
#include <Jolt/Physics/Collision/BroadPhase/ObjectVsBroadPhaseLayerFilterTable.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/ObjectLayerPairFilterTable.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/EPhysicsUpdateError.h>
#include <Jolt/RegisterTypes.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>
#include <utility>
#include <vector>

namespace venn {
namespace {
using glm::vec2;
using glm::vec3;
using Json = nlohmann::json;

constexpr JPH::ObjectLayer fixedLayer = 0, rubbleLayer = 1;
constexpr unsigned maxFixed = 8192, maxPairs = 32768, maxContacts = 16384;
constexpr double fixedStep = 1.0 / 60.0;
constexpr int maxSteps = 8;
constexpr uint32_t verticesPerBox = 24, indicesPerBox = 36;
constexpr uint32_t atlasLimit = 64;

// A fábrica e as tabelas de colisão são globais; cada sala tem seu próprio mundo.
struct JoltRuntime {
    JoltRuntime() {
        JPH::RegisterDefaultAllocator();
        JPH::Factory::sInstance = new JPH::Factory;
        JPH::RegisterTypes();
    }
    ~JoltRuntime() {
        JPH::UnregisterTypes();
        delete JPH::Factory::sInstance;
        JPH::Factory::sInstance = nullptr;
    }
};

std::shared_ptr<const JoltRuntime> joltRuntime() {
    static const auto runtime = std::make_shared<const JoltRuntime>();
    return runtime;
}

JPH::Vec3 toJolt(vec3 v) { return {v.x,v.y,v.z}; }
vec3 fromJolt(JPH::Vec3Arg v) { return {v.GetX(),v.GetY(),v.GetZ()}; }
vec2 xz(vec3 v) { return {v.x,v.z}; }
vec2 across(vec2 v) { return {-v.y,v.x}; }

bool finite(vec3 v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

vec3 vector3(const Json& value) {
    if (!value.is_array() || value.size() != 3)
        throw std::invalid_argument("Vetor de fragmento inválido");
    auto [x,y,z] = value.get<std::array<float,3>>();
    if (!finite({x,y,z})) throw std::invalid_argument("Vetor de fragmento não finito");
    return {x,y,z};
}

JPH::ShapeRefC boxShape(vec3 half) {
    // Recortes e detalhes finos podem ser menores que o raio padrão do Jolt.
    const float radius = std::min(.025f,.15f * std::min({half.x,half.y,half.z}));
    return new JPH::BoxShape(toJolt(half),radius);
}

JPH::ShapeRefC shardShape(vec3 half) {
    // Folga de fratura só na simulação. Com encaixe exato o CCD trava
    // a peça nas faces coplanares do próprio corte, inclusive em repouso.
    return boxShape(half - glm::min(vec3(.002f), half * .1f));
}

// Reboco, rodapé e moldura são mais finos que o miolo de paredes e lajes.
bool core(vec3 half) { return std::min({half.x,half.y,half.z}) >= .025f; }

struct Rect { vec2 low, high; };
struct FixedBox { vec3 center, half; float yaw; };

bool valid(Rect r) { return r.low.x < r.high.x && r.low.y < r.high.y; }

// Particiona apenas o retângulo original; as quatro faixas não se sobrepõem.
void subtract(Rect area, Rect hole, std::vector<Rect>& result) {
    const Rect overlap{glm::max(area.low,hole.low),glm::min(area.high,hole.high)};
    if (!valid(overlap)) {
        result.push_back(area);
        return;
    }
    for (Rect piece : {Rect{area.low,{overlap.low.x,area.high.y}},
                       Rect{{overlap.high.x,area.low.y},area.high},
                       Rect{{overlap.low.x,area.low.y},{overlap.high.x,overlap.low.y}},
                       Rect{{overlap.low.x,overlap.high.y},{overlap.high.x,area.high.y}}})
        if (valid(piece)) result.push_back(piece);
}

Rect footprint(const StairFlight& flight) {
    return {{flight.rect.x,flight.rect.z},{flight.rect.y,flight.rect.w}};
}

std::vector<FixedBox> fixedBoxes(const Room& room) {
    if (!room.removed.empty() && room.removed.size() != room.bodies.size())
        throw std::invalid_argument("Máscara de colisores da casa incompatível");
    std::vector<FixedBox> result;
    result.reserve(room.bodies.size()+room.slabs.size()+room.flights.size()*36+1);
    auto add = [&](FixedBox box) {
        if (std::min({box.half.x,box.half.y,box.half.z}) <= 0.f) return;
        if (result.size() == maxFixed) throw std::length_error("Limite de colisores fixos do Jolt excedido");
        result.push_back(box);
    };
    auto prism = [&](Rect r, float bottom, float top) {
        const vec2 center = (r.low+r.high)*.5f, half = (r.high-r.low)*.5f;
        add({{center.x,(bottom+top)*.5f,center.y},{half.x,(top-bottom)*.5f,half.y},0.f});
    };
    // Blocks de parede/móveis e lajes vêm de listas diferentes no VIG9.
    for (size_t i = 0; i < room.bodies.size(); ++i) {
        if (i == size_t(room.rug()) || (!room.removed.empty() && room.removed[i])) continue;
        const auto& b = room.bodies[i];
        add({{b.center.x,(b.bottom+b.top)*.5f,b.center.y},
             {b.half.x,(b.top-b.bottom)*.5f,b.half.y},-std::atan2(b.axis.y,b.axis.x)});
    }

    // O solo exterior acompanha Exploration: nível zero fora do térreo e -12 cm sob ele.
    // Ele não usa Zone.floor para reconstruir nenhuma laje NAV1 removida.
    Rect lot{{-64.f,-64.f},{64.f,64.f}};
    for (const auto& zone : room.zones) {
        lot.low = glm::min(lot.low,zone.low-vec2(32.f));
        lot.high = glm::max(lot.high,zone.high+vec2(32.f));
    }
    prism(lot,-1.f,-.12f);
    std::vector<Rect> pieces{lot}, next;
    for (const auto& zone : room.zones) {
        if (zone.floor != 0.f) continue;
        next.clear();
        for (Rect piece : pieces) subtract(piece,{zone.low,zone.high},next);
        pieces.swap(next);
    }
    for (Rect piece : pieces) prism(piece,-.12f,0.f);

    if (room.hasNavigation) {
        for (const auto& slab : room.slabs) prism({slab.low,slab.high},slab.bottom,slab.top);
    } else {
        // Só no formato legado faltam as lajes. Não fechar o vão do patamar superior.
        for (const auto& zone : room.zones) {
            pieces.assign(1,{zone.low,zone.high});
            for (const auto& flight : room.flights) {
                if (zone.floor != flight.floor+3.f) continue;
                next.clear();
                for (Rect piece : pieces) subtract(piece,footprint(flight),next);
                pieces.swap(next);
            }
            for (Rect piece : pieces) prism(piece,zone.floor-(zone.floor == 0.f ? .12f : .06f),zone.floor);
        }
    }
    for (const auto& flight : room.flights) {
        const auto [left,right,first,last] = std::array{flight.rect.x,flight.rect.y,flight.rect.z,flight.rect.w};
        // Mesmos 18 espelhos e balanço de 18 mm da planta; não preencher o vão com uma rampa.
        constexpr int steps = StairFlight::steps;
        for (int i = 0; i < steps; ++i) {
            const float a = first+(last-first)*float(i)/steps;
            const float b = first+(last-first)*float(i+1)/steps;
            const float top = flight.floor+3.f*float(i+1)/steps;
            prism({{left,a},{right,b}},flight.floor,top-.04f);
            prism({{left,a-.018f},{right,b}},top-.04f,top);
        }
    }
    return result;
}

struct Box {
    vec3 center, half;
    uint32_t layer;
};
struct Fragment {
    std::vector<Box> boxes;
    vec3 origin;
    JPH::BodyID id;
    JPH::Mat44 pose;
    uint32_t firstVertex{};
    uint32_t index{};
    bool active = true;
};

struct Face { int axis, side, u, uSign, v, vSign; };
constexpr Face faces[] = {{0,1,2,1,1,-1}, {0,-1,2,-1,1,-1},
                          {1,1,0,1,2,-1}, {1,-1,0,1,2,1},
                          {2,1,0,-1,1,-1}, {2,-1,0,1,1,-1}};
constexpr vec2 corners[] = {{-1,-1},{1,-1},{1,1},{-1,1}};

std::array<vec3,3> worldAxes(const Fragment& fragment) {
    return {fromJolt(fragment.pose.GetAxisX()),fromJolt(fragment.pose.GetAxisY()),fromJolt(fragment.pose.GetAxisZ())};
}

template<bool Append>
void writeMesh(const Fragment& fragment, std::vector<Vertex>& mesh) {
    auto offset = fragment.firstVertex;
    const auto axes = worldAxes(fragment);
    for (const auto& box : fragment.boxes) {
        const vec3 center = fromJolt(fragment.pose * toJolt(box.center));
        const vec3 edge[] = {axes[0]*box.half.x,axes[1]*box.half.y,axes[2]*box.half.z};
        for (Face face : faces) {
            const vec3 normal = axes[face.axis]*float(face.side);
            const vec3 faceCenter = center+edge[face.axis]*float(face.side);
            const vec3 u = edge[face.u]*float(face.uSign), v = edge[face.v]*float(face.vSign);
            for (vec2 corner : corners) {
                const vec3 position = faceCenter+u*corner.x+v*corner.y;
                if constexpr (Append) {
                    // UVs em metros; firstInstance=3 usa a grade da casa sem deformar o linho.
                    const vec2 uv = {
                        (fragment.origin[face.u]+box.center[face.u])*float(face.uSign)+corner.x*box.half[face.u],
                        (fragment.origin[face.v]+box.center[face.v])*float(face.vSign)+corner.y*box.half[face.v]
                    };
                    mesh.push_back({position,normal,uv,float(box.layer),1.f,0.f,0,0,0,0});
                } else {
                    auto& out = mesh[offset++];
                    out.position = position;
                    out.normal = normal;
                }
            }
        }
    }
}

// Body aceita só rotação no plano XZ. Envolver a projeção no menor OBB alinhado
// a uma das arestas projetadas conserva o vão melhor que uma caixa mundial axial.
Body restingBox(const Box& box, const JPH::Mat44& pose, const std::array<vec3,3>& axes) {
    const vec3 center = fromJolt(pose * toJolt(box.center));
    const vec3 edges[] = {axes[0]*box.half.x,axes[1]*box.half.y,axes[2]*box.half.z};
    const vec2 projected[] = {xz(edges[0]),xz(edges[1]),xz(edges[2])};
    auto extent = [&](vec2 direction) {
        return std::abs(glm::dot(direction,projected[0]))+std::abs(glm::dot(direction,projected[1]))+
               std::abs(glm::dot(direction,projected[2]));
    };
    vec2 axis{1,0}, half{extent(axis),extent(across(axis))};
    float best = half.x*half.y;
    for (vec3 worldAxis : axes) {
        const vec2 edge = xz(worldAxis);
        const float length2 = glm::dot(edge,edge);
        if (length2 <= 1e-8f) continue;
        const vec2 u = edge/std::sqrt(length2);
        const vec2 size{extent(u),extent(across(u))};
        if (size.x*size.y < best) {
            best = size.x*size.y;
            half = size;
            axis = u;
        }
    }
    const float height = std::abs(edges[0].y)+std::abs(edges[1].y)+std::abs(edges[2].y);
    return {xz(center),half,axis,center.y-height,center.y+height};
}
} // namespace

struct Rubble::Impl {
    // Mantém a fábrica viva inclusive se esta instância pertencer a um global.
    std::shared_ptr<const JoltRuntime> runtime = joltRuntime();
    JPH::BroadPhaseLayerInterfaceTable layers{2,2};
    JPH::ObjectLayerPairFilterTable pairs{2};
    JPH::ObjectVsBroadPhaseLayerFilterTable broad{configureLayers(),2,pairs,2};
    JPH::TempAllocatorImpl temp{16*1024*1024};
    JPH::JobSystemSingleThreaded jobs{JPH::cMaxPhysicsJobs};
    JPH::PhysicsSystem world;
    std::vector<JPH::BodyID> fixed;
    std::vector<Fragment> fragments;
    std::vector<Vertex> mesh;
    std::vector<uint32_t> triangles;
    size_t baseCount{}, publishedCount{};
    const Room* publishedRoom{};
    double accumulator{};
    uint32_t generated{};
    bool collisionDirty = true;

    const JPH::BroadPhaseLayerInterface& configureLayers() {
        layers.MapObjectToBroadPhaseLayer(fixedLayer,JPH::BroadPhaseLayer(0));
        layers.MapObjectToBroadPhaseLayer(rubbleLayer,JPH::BroadPhaseLayer(1));
        pairs.EnableCollision(fixedLayer,rubbleLayer);
        pairs.EnableCollision(rubbleLayer,rubbleLayer);
        return layers;
    }

    Impl() {
        world.Init(maxFixed+maxFragments,1,maxPairs,maxContacts,layers,broad,pairs);
        world.SetGravity({0.f,-9.81f,0.f});
        fragments.reserve(maxFragments);
        mesh.reserve(maxVertices);
        triangles.reserve(maxIndices);
    }

    // Toda a ponte roda na mesma thread; não há acesso concorrente durante Update.
    JPH::BodyInterface& bodies() { return world.GetBodyInterfaceNoLock(); }

    void appendMesh(Fragment& fragment) {
        fragment.firstVertex = uint32_t(mesh.size());
        writeMesh<true>(fragment,mesh);
        for (uint32_t v = fragment.firstVertex; v < mesh.size(); v += 4)
            for (uint32_t corner : {0u,1u,2u,0u,2u,3u}) triangles.push_back(v+corner);
    }

    void refresh() {
        for (auto& fragment : fragments) {
            JPH::BodyLockRead lock(world.GetBodyLockInterfaceNoLock(),fragment.id);
            const auto& body = lock.GetBody();
            const bool active = body.IsActive();
            const bool changed = active != fragment.active;
            collisionDirty |= changed;
            if (!active && !fragment.active) continue;
            fragment.active = active;
            const auto pose = body.GetWorldTransform();
            if (!(pose == fragment.pose)) {
                fragment.pose = pose;
                writeMesh<false>(fragment,mesh);
            }
        }
    }
};

Rubble::Rubble(const Room& room) : impl(std::make_unique<Impl>()) { replaceRoom(room); }
Rubble::~Rubble() = default;

void Rubble::replaceRoom(const Room& room) {
    const auto boxes = fixedBoxes(room);
    auto& p = *impl;
    auto& bodies = p.bodies();
    p.fixed.reserve(boxes.size());
    if (!p.fixed.empty()) {
        bodies.RemoveBodies(p.fixed.data(),int(p.fixed.size()));
        bodies.DestroyBodies(p.fixed.data(),int(p.fixed.size()));
        p.fixed.clear();
    }
    for (const auto& box : boxes) {
        const auto rotation = JPH::Quat::sRotation(JPH::Vec3::sAxisY(),box.yaw);
        JPH::BodyCreationSettings settings(boxShape(box.half),toJolt(box.center),rotation,
                                           JPH::EMotionType::Static,fixedLayer);
        settings.mFriction = .85f;
        auto* body = bodies.CreateBody(settings);
        if (!body) throw std::runtime_error("Não foi possível criar colisor fixo no Jolt");
        p.fixed.push_back(body->GetID());
    }
    if (!p.fixed.empty()) {
        const int count = int(p.fixed.size());
        auto state = bodies.AddBodiesPrepare(p.fixed.data(),count);
        bodies.AddBodiesFinalize(p.fixed.data(),count,state,JPH::EActivation::DontActivate);
        p.world.OptimizeBroadPhase();
    }
    for (const auto& fragment : p.fragments) bodies.ActivateBody(fragment.id);
    p.refresh();
    p.baseCount = room.bodies.size();
    p.publishedCount = 0;
    p.publishedRoom = nullptr;
    p.collisionDirty = true;
}

Rubble::Snapshot Rubble::snapshot() const {
    const auto& p = *impl;
    Snapshot saved{p.generated,p.accumulator};
    saved.poses.reserve(p.fragments.size());
    for (const auto& fragment : p.fragments) {
        JPH::BodyLockRead lock(p.world.GetBodyLockInterfaceNoLock(),fragment.id);
        const auto& body = lock.GetBody();
        const auto q = body.GetRotation();
        saved.poses.push_back({fragment.index,fromJolt(body.GetPosition()),fromJolt(body.GetLinearVelocity()),
                              fromJolt(body.GetAngularVelocity()),{q.GetX(),q.GetY(),q.GetZ(),q.GetW()},body.IsActive()});
    }
    return saved;
}

void Rubble::collapse(const Json& fracture, const Snapshot* saved) {
    auto& p = *impl;
    const auto& event = fracture.at("fragments").get_ref<const Json::array_t&>();
    if (saved) {
        if (p.generated || saved->generated != event.size() || !(saved->remainder >= 0 && saved->remainder < fixedStep))
            throw std::invalid_argument("Histórico de fratura incompatível");
        uint32_t next = 0;
        for (const auto& pose : saved->poses) {
            if (pose.index < next || pose.index >= event.size() ||
                !(std::abs(glm::dot(pose.rotation,pose.rotation)-1.f) < .001f))
                throw std::invalid_argument("Pose de escombro inválida");
            next = pose.index+1;
        }
        p.accumulator = saved->remainder;
    }
    const auto count = saved ? saved->poses.size() : event.size();
    if (count > maxFragments-p.fragments.size())
        throw std::length_error("Impacto excede a capacidade de corpos dos escombros");
    const auto index = [&](size_t i) { return saved ? saved->poses[i].index : uint32_t(i); };
    size_t available = maxBoxes-p.mesh.size()/verticesPerBox;
    for (size_t i = 0; i < count; ++i) {
        const auto count = event[index(i)].at("boxes").get_ref<const Json::array_t&>().size();
        if (!count) throw std::invalid_argument("Fragmento sem caixas");
        if (count > available) throw std::length_error("Impacto excede a capacidade de caixas dos escombros");
        available -= count;
    }
    for (size_t i = 0; i < count; ++i) {
        const auto& source = event[index(i)];
        const auto& boxes = source.at("boxes").get_ref<const Json::array_t&>();
        const auto* pose = saved ? &saved->poses[i] : nullptr;
        Fragment fragment;
        fragment.index = p.generated+index(i);
        fragment.active = !pose || pose->active;
        fragment.boxes.reserve(boxes.size());
        for (const auto& piece : boxes) {
            const vec3 center = vector3(piece.at("center")), half = vector3(piece.at("size"))*.5f;
            const auto& value = piece.at("layer");
            if (!value.is_number_integer() || value.get<uint64_t>() >= atlasLimit ||
                std::min({half.x,half.y,half.z}) <= 0.f)
                throw std::invalid_argument("Caixa de fragmento inválida");
            if (fragment.boxes.empty()) fragment.origin = center;
            fragment.boxes.push_back({center-fragment.origin,half,value.get<uint32_t>()});
        }
        JPH::ShapeRefC shape;
        if (fragment.boxes.size() == 1) {
            shape = shardShape(fragment.boxes.front().half);
        } else {
            // Os acabamentos avançam sobre o miolo que ficou na parede e prendem a peça no
            // vão. Eles seguem na malha; só colidem quando o fragmento não tem miolo.
            const bool solid = std::ranges::any_of(fragment.boxes,[](const Box& box) { return core(box.half); });
            JPH::StaticCompoundShapeSettings compound;
            for (const auto& box : fragment.boxes) {
                if (solid && !core(box.half)) continue;
                const auto child = shardShape(box.half);
                compound.AddShape(toJolt(box.center),JPH::Quat::sIdentity(),child.GetPtr());
            }
            const auto result = compound.Create(p.temp);
            if (result.HasError()) throw std::runtime_error("Forma composta dos escombros inválida");
            shape = result.Get();
        }
        auto rotation = JPH::Quat::sIdentity();
        if (pose) {
            const auto q = pose->rotation;
            rotation = JPH::Quat(q.x,q.y,q.z,q.w).Normalized();
        }
        JPH::BodyCreationSettings settings(shape,toJolt(pose ? pose->position : fragment.origin),rotation,
                                           JPH::EMotionType::Dynamic,rubbleLayer);
        settings.mMotionQuality = JPH::EMotionQuality::LinearCast;
        settings.mFriction = .78f;
        settings.mRestitution = .06f;
        settings.mLinearDamping = .12f;
        settings.mAngularDamping = .2f;
        auto& bodies = p.bodies();
        auto* body = bodies.CreateBody(settings);
        if (!body) throw std::runtime_error("Não foi possível criar fragmento no Jolt");
        body->SetLinearVelocityClamped(toJolt(pose ? pose->linear : vector3(source.at("velocity"))));
        if (pose) body->SetAngularVelocityClamped(toJolt(pose->angular));
        fragment.id = body->GetID();
        fragment.pose = body->GetWorldTransform();
        bodies.AddBody(fragment.id,fragment.active ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);
        p.appendMesh(fragment);
        p.fragments.push_back(std::move(fragment));
    }
    p.generated += uint32_t(event.size());
}

void Rubble::advance(float dt) {
    auto& p = *impl;
    if (!std::isfinite(dt) || dt <= 0.f || !p.world.GetNumActiveBodies(JPH::EBodyType::RigidBody)) return;
    p.accumulator = std::min(p.accumulator+dt,maxSteps*fixedStep);
    if (p.accumulator < fixedStep) return;
    // Limita a recuperação de uma pausa longa sem aumentar o passo de colisão.
    auto errors = JPH::EPhysicsUpdateError::None;
    for (int i = 0; i < maxSteps && p.accumulator >= fixedStep; ++i) {
        errors |= p.world.Update(float(fixedStep),1,&p.temp,&p.jobs);
        p.accumulator -= fixedStep;
        if (!p.world.GetNumActiveBodies(JPH::EBodyType::RigidBody)) {
            p.accumulator = 0.;
            break;
        }
    }
    p.refresh();
    if (errors != JPH::EPhysicsUpdateError::None) throw std::runtime_error("Limite de contatos do Jolt excedido");
}

std::span<const Vertex> Rubble::vertices() const { return impl->mesh; }

std::span<const uint32_t> Rubble::indices() const { return impl->triangles; }

void Rubble::sync(Room& room) {
    auto& p = *impl;
    const auto size = room.bodies.size();
    if ((size != p.baseCount && (p.publishedRoom != &room || size != p.baseCount+p.publishedCount)) ||
        (!room.removed.empty() && room.removed.size() != size))
        throw std::invalid_argument("Atualize a base dos escombros com replaceRoom antes de sync");
    if (!p.collisionDirty && p.publishedRoom == &room && size == p.baseCount+p.publishedCount) return;
    room.bodies.reserve(p.baseCount+maxBoxes);
    room.removed.reserve(p.baseCount+maxBoxes);
    room.bodies.resize(p.baseCount);
    room.removed.resize(p.baseCount);
    for (const auto& fragment : p.fragments) {
        if (fragment.active) continue;
        const auto axes = worldAxes(fragment);
        for (const auto& box : fragment.boxes) {
            room.bodies.push_back(restingBox(box,fragment.pose,axes));
            room.removed.push_back(0);
        }
    }
    p.publishedCount = room.bodies.size()-p.baseCount;
    p.publishedRoom = &room;
    p.collisionDirty = false;
    room.reindex();
}

bool Rubble::clear(vec3 origin, vec3 direction, float reach) {
    const float length2 = glm::dot(direction,direction);
    if (!finite(origin) || !std::isfinite(length2) || length2 <= 0.f ||
        !std::isfinite(reach) || reach <= 0.f || impl->fragments.empty()) return false;
    auto& p = *impl;
    JPH::RayCastResult hit;
    const auto ray = JPH::RRayCast(toJolt(origin),toJolt(direction/std::sqrt(length2)*reach));
    // O primeiro sólido conta, inclusive parede, piso ou outro fragmento ainda em movimento.
    if (!p.world.GetNarrowPhaseQueryNoLock().CastRay(ray,hit) || hit.mFraction > 1.f) return false;
    const auto found = std::ranges::find(p.fragments,hit.mBodyID,&Fragment::id);
    if (found == p.fragments.end() || found->active) return false;

    JPH::AABox area;
    {
        JPH::BodyLockRead lock(p.world.GetBodyLockInterfaceNoLock(),found->id);
        area = lock.GetBody().GetWorldSpaceBounds();
    }
    area.ExpandBy(JPH::Vec3::sReplicate(.05f));
    auto& bodies = p.bodies();
    bodies.RemoveBody(found->id);
    bodies.DestroyBody(found->id);
    const auto deletedVertices = found->boxes.size()*verticesPerBox;
    const auto first = p.mesh.begin()+found->firstVertex;
    p.mesh.erase(first,first+deletedVertices);
    p.triangles.resize(p.mesh.size()/verticesPerBox*indicesPerBox);
    for (auto it = p.fragments.erase(found); it != p.fragments.end(); ++it)
        it->firstVertex -= uint32_t(deletedVertices);

    // Retirar a peça de baixo deve liberar as peças que dormiam apoiadas nela.
    for (const auto& fragment : p.fragments) {
        if (fragment.active) continue;
        bool overlaps;
        {
            JPH::BodyLockRead lock(p.world.GetBodyLockInterfaceNoLock(),fragment.id);
            overlaps = area.Overlaps(lock.GetBody().GetWorldSpaceBounds());
        }
        if (overlaps) bodies.ActivateBody(fragment.id);
    }
    p.refresh();
    p.collisionDirty = true;
    return true;
}
} // namespace venn
