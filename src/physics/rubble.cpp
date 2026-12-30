#include "rubble.hpp"
#include "../world/room.hpp"
#include "solids.hpp"

#include <Jolt/Jolt.h>
#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayerInterfaceTable.h>
#include <Jolt/Physics/Collision/BroadPhase/ObjectVsBroadPhaseLayerFilterTable.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/ObjectLayerPairFilterTable.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/EPhysicsUpdateError.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <map>
#include <mutex>
#include <optional>
#include <thread>
#include <stdexcept>
#include <utility>
#include <vector>

namespace venn {
namespace {
using glm::vec2;
using glm::vec3;

constexpr JPH::ObjectLayer fixedLayer = 0, rubbleLayer = 1;
constexpr unsigned maxPairs = 32768, maxContacts = 16384;
constexpr double fixedStep = 1.0 / 60.0;
constexpr int maxSteps = 8;
constexpr uint32_t verticesPerBox = 24, indicesPerBox = 36;
constexpr uint32_t atlasLimit = 64;

JPH::Vec3 toJolt(vec3 v) { return {v.x,v.y,v.z}; }
vec3 fromJolt(JPH::Vec3Arg v) { return {v.GetX(),v.GetY(),v.GetZ()}; }
vec2 xz(vec3 v) { return {v.x,v.z}; }
vec2 across(vec2 v) { return {-v.y,v.x}; }

bool finite(vec3 v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

JPH::ShapeRefC shardShape(vec3 half) {
    // Folga de fratura só na simulação. Com encaixe exato o CCD trava
    // a peça nas faces coplanares do próprio corte, inclusive em repouso.
    return solids::boxShape(half - glm::min(vec3(.002f), half * .1f));
}

// Reboco, rodapé e moldura são mais finos que o miolo de paredes e lajes.
bool core(vec3 half) { return std::min({half.x,half.y,half.z}) >= .025f; }

struct Box {
    vec3 center, half;
    uint32_t layer;
};
struct Shard {
    std::vector<Box> boxes;
    vec3 origin;
    JPH::BodyID id;
    JPH::Mat44 pose;
    uint32_t firstVertex{};
    uint32_t index{};
    bool active = true;
};

// Peça da Biblioteca, que uma regra pode mover ou esconder. Escondida, não tem corpo no Jolt.
struct Piece {
    int body; // Em Room::bodies.
    Body box;
    JPH::BodyID id;
};

struct Face { int axis, side, u, uSign, v, vSign; };
constexpr Face faces[] = {{0,1,2,1,1,-1}, {0,-1,2,-1,1,-1},
                          {1,1,0,1,2,-1}, {1,-1,0,1,2,1},
                          {2,1,0,-1,1,-1}, {2,-1,0,1,1,-1}};
constexpr vec2 corners[] = {{-1,-1},{1,-1},{1,1},{-1,1}};

std::array<vec3,3> worldAxes(const Shard& fragment) {
    return {fromJolt(fragment.pose.GetAxisX()),fromJolt(fragment.pose.GetAxisY()),fromJolt(fragment.pose.GetAxisZ())};
}

template<bool Append>
void writeMesh(const Shard& fragment, std::vector<Vertex>& mesh) {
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
    std::shared_ptr<const solids::JoltRuntime> runtime = solids::joltRuntime();
    JPH::BroadPhaseLayerInterfaceTable layers{2,2};
    JPH::ObjectLayerPairFilterTable pairs{2};
    JPH::ObjectVsBroadPhaseLayerFilterTable broad{configureLayers(),2,pairs,2};
    JPH::TempAllocatorImpl temp{16*1024*1024};
    JPH::JobSystemSingleThreaded jobs{JPH::cMaxPhysicsJobs};
    JPH::PhysicsSystem world;
    std::vector<JPH::BodyID> fixed; // Inclui os de `pieces`.
    static constexpr size_t maxTerrain = 128;
    OriginFrame groundFrame;
    struct TerrainRequest { uint64_t key; std::shared_ptr<const HeightGrid> grid; OriginFrame frame; };
    struct TerrainResult { TerrainRequest request; JPH::ShapeRefC shape; std::exception_ptr error; };
    std::map<uint64_t,JPH::BodyID> terrain;
    std::shared_ptr<const HeightGrid> grid;
    std::vector<uint64_t> needed, retained;
    std::mutex terrainMutex;
    std::condition_variable_any terrainReady;
    std::optional<TerrainRequest> request;
    std::optional<TerrainResult> result;
    bool busy = false;
    std::jthread worker;
    std::vector<Piece> pieces;
    uint32_t shifted{}; // Room::shifted que `pieces` acompanha.
    std::vector<Shard> fragments;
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
        world.Init(solids::maxFixed+maxFragments+maxTerrain,1,maxPairs,maxContacts,layers,broad,pairs);
        world.SetGravity({0.f,-9.81f,0.f});
        fragments.reserve(maxFragments);
        mesh.reserve(maxVertices);
        triangles.reserve(maxIndices);
    }

    ~Impl() {
        if (worker.joinable()) {
            worker.request_stop();
            terrainReady.notify_all();
            worker.join();
        }
    }

    void requestTerrain(uint64_t key) {
        std::lock_guard lock(terrainMutex);
        if (busy || request || result) return;
        if (!worker.joinable()) {
            worker = std::jthread([this](std::stop_token stop) {
                for (;;) {
                    std::unique_lock lock(terrainMutex);
                    if (!terrainReady.wait(lock,stop,[&] { return request.has_value(); })) return;
                    auto work = std::move(*request);
                    request.reset();
                    busy = true;
                    lock.unlock();
                    TerrainResult completed{work,{},{}};
                    try { completed.shape = solids::terrainShape(*work.grid,work.frame,work.key,true); }
                    catch (...) { completed.error = std::current_exception(); }
                    lock.lock();
                    busy = false;
                    if (work.grid == grid && work.frame.global() == groundFrame.global()) result = std::move(completed);
                }
            });
        }
        request = TerrainRequest{key,grid,groundFrame};
        terrainReady.notify_one();
    }

    void removeTerrain(std::map<uint64_t,JPH::BodyID>::iterator it) {
        bodies().RemoveBody(it->second);
        bodies().DestroyBody(it->second);
        terrain.erase(it);
    }

    // Toda a ponte roda na mesma thread; não há acesso concorrente durante Update.
    JPH::BodyInterface& bodies() { return world.GetBodyInterfaceNoLock(); }

    // Cria, sem pôr no mundo.
    JPH::BodyID fix(const solids::FixedBox& box) {
        const auto rotation = JPH::Quat::sRotation(JPH::Vec3::sAxisY(),box.yaw);
        JPH::BodyCreationSettings settings(solids::boxShape(box.half),toJolt(box.center),rotation,
                                           JPH::EMotionType::Static,fixedLayer);
        settings.mFriction = .85f;
        auto* body = bodies().CreateBody(settings);
        if (!body) throw std::runtime_error("Não foi possível criar colisor fixo no Jolt");
        return fixed.emplace_back(body->GetID());
    }

    JPH::AABox bounds(JPH::BodyID id) {
        JPH::BodyLockRead lock(world.GetBodyLockInterfaceNoLock(),id);
        return lock.GetBody().GetWorldSpaceBounds();
    }

    // Acorda quem dorme encostado em `area`: o apoio dele mudou.
    void wake(JPH::AABox area) {
        area.ExpandBy(JPH::Vec3::sReplicate(.05f));
        for (const auto& fragment : fragments)
            if (!fragment.active && area.Overlaps(bounds(fragment.id))) bodies().ActivateBody(fragment.id);
    }

    void appendMesh(Shard& fragment) {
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

    // Troca de base sem recriar corpos: IDs, sono e apoios permanecem; só as posições deslocam.
    void rebase(const OriginFrame& next) {
        if (groundFrame.global() == next.global()) return;
        const vec3 delta = vec3(groundFrame.global() - next.global());
        {
            std::lock_guard lock(terrainMutex);
            groundFrame = next;
            request.reset();
            result.reset();
        }
        const auto activeBefore = world.GetNumActiveBodies(JPH::EBodyType::RigidBody);
#ifdef VIGILIA_DEVELOPMENT
        const bool traceRebase = std::getenv("VIGILIA_TRACE_REBASE") != nullptr;
        // Sono e contatos dos fragments; só percorre quando a variável de rastreio está definida.
        auto snapshot = [&] {
            std::pair<std::vector<uint32_t>,std::vector<std::pair<uint32_t,uint32_t>>> state;
            if (!traceRebase) return state;
            for (const auto& fragment : fragments) {
                const auto fragmentId = fragment.id.GetIndexAndSequenceNumber();
                if (!bodies().IsActive(fragment.id)) state.first.push_back(fragmentId);
                for (JPH::BodyID fixedId : fixed)
                    if (world.WereBodiesInContact(fragment.id,fixedId)) state.second.emplace_back(fragmentId,fixedId.GetIndexAndSequenceNumber());
                for (auto& entry : terrain)
                    if (world.WereBodiesInContact(fragment.id,entry.second)) state.second.emplace_back(fragmentId,entry.second.GetIndexAndSequenceNumber());
            }
            return state;
        };
        const auto stateBefore = snapshot();
#endif
        const auto terrainBefore = terrain.size(), fixedBefore = fixed.size();
        const JPH::Vec3 shift = toJolt(delta);
        auto move = [&](JPH::BodyID id) {
            bodies().SetPosition(id,JPH::Vec3(bodies().GetPosition(id))+shift,JPH::EActivation::DontActivate);
        };
        for (JPH::BodyID id : fixed) move(id);
        for (auto& entry : terrain) move(entry.second);
        for (auto& fragment : fragments) {
            move(fragment.id);
            fragment.pose.SetTranslation(fragment.pose.GetTranslation()+shift);
            writeMesh<false>(fragment,mesh);
        }
        for (auto& piece : pieces) piece.box.center += glm::vec2(delta.x,delta.z);
#ifdef VIGILIA_DEVELOPMENT
        if (traceRebase) {
            const auto stateAfter = snapshot();
            if (stateAfter != stateBefore) throw std::logic_error("Troca de base alterou sono ou contatos dos fragmentos");
            std::fprintf(stderr,"REBASE_RUBBLE fragments=%zu published=%zu dormindo=%zu->%zu contatos=%zu->%zu\n",
                fragments.size(),publishedCount,stateBefore.first.size(),stateAfter.first.size(),stateBefore.second.size(),stateAfter.second.size());
        }
#endif
        if (world.GetNumActiveBodies(JPH::EBodyType::RigidBody) != activeBefore || terrain.size() != terrainBefore ||
            fixed.size() != fixedBefore)
            throw std::logic_error("Troca de base divergiu do estado físico");
    }
};

Rubble::Rubble(const Room& room) : impl(std::make_unique<Impl>()) { replaceRoom(room); }
Rubble::~Rubble() = default;

void Rubble::replaceRoom(const Room& room) {
    const auto boxes = solids::fixedBoxes(room);
    auto& p = *impl;
    auto& bodies = p.bodies();
    if (p.grid != room.heightGrid || p.groundFrame.global() != room.frame.global()) {
        {
            std::lock_guard lock(p.terrainMutex);
            p.grid = room.heightGrid;
            p.groundFrame = room.frame;
            p.request.reset();
            p.result.reset();
        }
        while (!p.terrain.empty()) p.removeTerrain(p.terrain.begin());
    }
    p.fixed.reserve(boxes.size());
    if (!p.fixed.empty()) {
        bodies.RemoveBodies(p.fixed.data(),int(p.fixed.size()));
        bodies.DestroyBodies(p.fixed.data(),int(p.fixed.size()));
        p.fixed.clear();
    }
    for (const auto& box : boxes) p.fix(box);
    p.pieces.clear();
    for (const auto& thing : room.things) {
        if (!thing.placed || thing.body < 0) continue;
        const auto at = std::ranges::find(boxes,thing.body,&solids::FixedBox::body);
        p.pieces.push_back({thing.body,room.bodies[thing.body],
                            at == boxes.end() ? JPH::BodyID() : p.fixed[size_t(at-boxes.begin())]});
    }
    p.shifted = room.shifted;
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

void Rubble::follow(const Room& room) {
    auto& p = *impl;
    p.rebase(room.frame);
    if (room.shifted == p.shifted) return;
    p.shifted = room.shifted;
    auto& bodies = p.bodies();
    for (auto& piece : p.pieces) {
        const Body& now = room.bodies[piece.body];
        const bool hidden = room.removed[piece.body];
        if (hidden == piece.id.IsInvalid() && now == piece.box) continue;
        piece.box = now;
        if (!piece.id.IsInvalid()) {
            const auto left = p.bounds(piece.id);
            bodies.RemoveBody(piece.id);
            bodies.DestroyBody(piece.id);
            std::erase(p.fixed,piece.id);
            piece.id = {};
            p.wake(left);
        }
        if (hidden) continue;
        piece.id = p.fix(solids::fixedBox(now));
        bodies.AddBody(piece.id,JPH::EActivation::DontActivate);
        p.wake(p.bounds(piece.id));
    }
    p.refresh();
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

void Rubble::collapse(std::span<const ::venn::Fragment> event, const Snapshot* saved) {
    auto& p = *impl;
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
        const auto boxCount = event[index(i)].boxes.size();
        if (!boxCount) throw std::invalid_argument("Fragmento sem caixas");
        if (boxCount > available) throw std::length_error("Impacto excede a capacidade de caixas dos escombros");
        available -= boxCount;
    }
    for (size_t i = 0; i < count; ++i) {
        const auto& source = event[index(i)];
        const auto& boxes = source.boxes;
        const auto* pose = saved ? &saved->poses[i] : nullptr;
        Shard fragment;
        fragment.index = p.generated+index(i);
        fragment.active = !pose || pose->active;
        fragment.boxes.reserve(boxes.size());
        for (const auto& piece : boxes) {
            if (!finite(piece.center)) throw std::invalid_argument("Vetor de fragmento não finito");
            if (!finite(piece.size)) throw std::invalid_argument("Vetor de fragmento não finito");
            const vec3 center = piece.center, half = piece.size*.5f;
            if (piece.layer >= atlasLimit || std::min({half.x,half.y,half.z}) <= 0.f)
                throw std::invalid_argument("Caixa de fragmento inválida");
            if (fragment.boxes.empty()) fragment.origin = center;
            fragment.boxes.push_back({center-fragment.origin,half,piece.layer});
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
        if (!pose && !finite(source.velocity)) throw std::invalid_argument("Vetor de fragmento não finito");
        body->SetLinearVelocityClamped(toJolt(pose ? pose->linear : source.velocity));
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
    if (!std::isfinite(dt) || dt <= 0.f) return;
    if (p.grid) {
        p.needed.clear();
        p.retained.clear();
        for (const auto& fragment : p.fragments) {
            JPH::BodyLockRead lock(p.world.GetBodyLockInterfaceNoLock(),fragment.id);
            const auto& body = lock.GetBody();
            const auto bounds = body.GetWorldSpaceBounds();
            vec3 low = fromJolt(bounds.mMin), high = fromJolt(bounds.mMax);
            if (body.IsActive()) {
                const vec3 delta = fromJolt(body.GetLinearVelocity())*float(maxSteps*fixedStep);
                low = glm::min(low,low+delta);
                high = glm::max(high,high+delta);
            }
            solids::terrainCells(*p.grid,p.groundFrame,{low-vec3(2.f,0.f,2.f),high+vec3(2.f,0.f,2.f)},p.needed);
            solids::terrainCells(*p.grid,p.groundFrame,{low-vec3(6.f,0.f,6.f),high+vec3(6.f,0.f,6.f)},p.retained);
        }
        auto normalize = [](auto& cells) {
            std::sort(cells.begin(),cells.end());
            cells.erase(std::unique(cells.begin(),cells.end()),cells.end());
        };
        normalize(p.needed);
        normalize(p.retained);
        if (p.needed.size() > p.maxTerrain)
            throw std::length_error("Cobertura de terreno excede 128 células");
        size_t removed = 0;
        for (auto it = p.terrain.begin(); it != p.terrain.end() && removed < 8;) {
            if (!std::binary_search(p.retained.begin(),p.retained.end(),it->first)) {
                auto old = it++;
                p.removeTerrain(old);
                ++removed;
            } else ++it;
        }
        std::optional<Impl::TerrainResult> ready;
        {
            std::lock_guard lock(p.terrainMutex);
            ready = std::move(p.result);
            p.result.reset();
        }
        if (ready && ready->request.grid == p.grid &&
            std::binary_search(p.needed.begin(),p.needed.end(),ready->request.key) &&
            !p.terrain.contains(ready->request.key)) {
            if (ready->error) std::rethrow_exception(ready->error);
            if (p.terrain.size() == p.maxTerrain && removed < 8) {
                for (auto it = p.terrain.begin(); it != p.terrain.end(); ++it) {
                    if (!std::binary_search(p.needed.begin(),p.needed.end(),it->first)) {
                        p.removeTerrain(it);
                        ++removed;
                        break;
                    }
                }
            }
            if (p.terrain.size() < p.maxTerrain) {
                JPH::BodyCreationSettings settings(ready->shape,JPH::RVec3::sZero(),JPH::Quat::sIdentity(),
                                                   JPH::EMotionType::Static,fixedLayer);
                settings.mFriction = .85f;
                auto* body = p.bodies().CreateBody(settings);
                if (!body) throw std::runtime_error("Não foi possível criar terreno no Jolt");
                const auto id = body->GetID();
                p.bodies().AddBody(id,JPH::EActivation::DontActivate);
                p.terrain.emplace(ready->request.key,id);
            }
        }
        for (uint64_t key : p.needed) {
            if (!p.terrain.contains(key)) {
                p.requestTerrain(key);
                return;
            }
        }
    }
    if (!p.world.GetNumActiveBodies(JPH::EBodyType::RigidBody)) return;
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

void Rubble::publish(Room& room, Room&& staged) noexcept {
    static_assert(noexcept(room = std::move(staged)));
    room = std::move(staged);
    impl->publishedRoom = &room;
}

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
    const auto found = std::ranges::find(p.fragments,hit.mBodyID,&Shard::id);
    if (found == p.fragments.end() || found->active) return false;

    const auto area = p.bounds(found->id);
    auto& bodies = p.bodies();
    bodies.RemoveBody(found->id);
    bodies.DestroyBody(found->id);
    const auto deletedVertices = found->boxes.size()*verticesPerBox;
    const auto first = p.mesh.begin()+found->firstVertex;
    p.mesh.erase(first,first+deletedVertices);
    p.triangles.resize(p.mesh.size()/verticesPerBox*indicesPerBox);
    for (auto it = p.fragments.erase(found); it != p.fragments.end(); ++it)
        it->firstVertex -= uint32_t(deletedVertices);

    p.wake(area); // Retirar a peça de baixo deve liberar as peças que dormiam apoiadas nela.
    p.refresh();
    p.collisionDirty = true;
    return true;
}
} // namespace venn
