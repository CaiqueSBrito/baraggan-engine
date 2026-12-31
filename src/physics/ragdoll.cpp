#include "ragdoll.hpp"
#include "solids.hpp"
#include "../render/view.hpp"

#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayerInterfaceTable.h>
#include <Jolt/Physics/Collision/BroadPhase/ObjectVsBroadPhaseLayerFilterTable.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/CollisionDispatch.h>
#include <Jolt/Physics/Collision/GroupFilterTable.h>
#include <Jolt/Physics/Collision/ObjectLayerPairFilterTable.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Constraints/SixDOFConstraint.h>
#include <Jolt/Physics/EPhysicsUpdateError.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <utility>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <numbers>
#include <glm/vec2.hpp>

namespace venn::ragdoll {
namespace {
using glm::quat;
using glm::vec2;
using glm::vec3;
using Json = nlohmann::json;

constexpr JPH::ObjectLayer fixedLayer = 0, bodyLayer = 1;
constexpr double fixedStep = 1. / 120.;
constexpr int maxSteps = 12;
constexpr size_t minPieces = 4, maxPieces = 24;
constexpr unsigned maxPairs = 4096, maxContacts = 2048;
constexpr vec3 Up{0, 1, 0}, Front{0, 0, 1};
constexpr vec3 reachLow{6, 9, 6}, reachHigh{6, 3, 6}; // Até onde a queda pode levar o corpo, em metros.
constexpr float density = 1000.f;                     // kg/m³.
constexpr float thick = .3f;                          // Metros a mais sob os sólidos que recebem o corpo.
constexpr float topple = 50.f;                        // N, no peito de quem ficou sentado.
constexpr float lightest = .35f;                  // Peso mínimo de uma peça em relação à que a leva.

JPH::Vec3 toJolt(vec3 v) { return {v.x, v.y, v.z}; }
JPH::Quat toJolt(quat q) { return {q.x, q.y, q.z, q.w}; }
vec3 fromJolt(JPH::Vec3Arg v) { return {v.GetX(), v.GetY(), v.GetZ()}; }
quat fromJolt(JPH::QuatArg q) { return {q.GetW(), q.GetX(), q.GetY(), q.GetZ()}; }
bool finite(vec3 v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }
bool finite(quat q) { return std::isfinite(q.w) && finite(vec3{q.x, q.y, q.z}); }
vec3 unit(vec3 v, vec3 fallback) {
    const float n = glm::length(v);
    return n > 1e-5f ? v / n : fallback;
}
Pose operator*(const Pose& a, const Pose& b) { return {a.origin + a.rotation * b.origin, a.rotation * b.rotation}; }
vec3 operator*(const Pose& a, vec3 p) { return a.origin + a.rotation * p; }
Pose inverse(const Pose& a) {
    const quat q = glm::conjugate(a.rotation);
    return {q * -a.origin, q};
}

// Quanto uma peça gira sobre a que a leva, em graus a partir do repouso, e o atrito da junta em N·m. `twist` é em torno
// do osso; `bend`, o dobrar natural; `side`, o que resta.
struct Limits { vec2 twist, bend, side; float friction; };
// Um corpo rígido da queda: a junta que o conduz e os eixos dela em repouso.
struct Piece {
    uint32_t joint;
    int32_t parent; // Índice da peça que a leva; -1 na primeira.
    vec3 along, bend; // Ao longo do osso, e o eixo em que ele dobra para o lado certo.
    Limits limits;
    float contact; // Atrito da peça no chão: tronco e pelve seguram; membros escorregam.
};

// Corpo de gente: pelve, tronco em duas peças, cabeça, braços e pernas.
std::vector<Piece> person(const Rig& rig, std::span<const uint8_t> lost) {
    using namespace motion;
    std::vector<Piece> pieces;
    const auto bone = [&](uint32_t role) {
        const uint32_t j = rig.roles[role];
        return j != None && !lost[j] ? int32_t(j) : -1;
    };
    const auto at = [&](int32_t j) { return rig.rest[size_t(j)].origin; };
    // Uma peça sem a que a levaria não existe: quem perde o braço perde a mão.
    const auto add = [&](int32_t joint, int32_t parent, vec3 along, vec3 toward, Limits limits, float contact) {
        if (joint < 0 || (parent < 0 && !pieces.empty())) return int32_t(-1);
        along = unit(along, Up);
        const vec3 other = std::abs(along.x) < .9f ? vec3{1, 0, 0} : Up;
        pieces.push_back({uint32_t(joint), parent, along,
                          unit(glm::cross(along, toward), unit(glm::cross(along, other), Up)),
                          limits, contact});
        return int32_t(pieces.size()) - 1;
    };
    // O joelho e o cotovelo só dobram para um lado: o limite conta do membro esticado, e não do repouso.
    const auto bent = [&](vec3 upper, vec3 lower, vec3 toward, Limits limits) {
        upper = unit(upper, Up);
        lower = unit(lower, Up);
        const vec3 axis = unit(glm::cross(lower, toward), vec3{1, 0, 0});
        const float rest = glm::degrees(std::atan2(glm::dot(glm::cross(upper, lower), axis), glm::dot(upper, lower)));
        limits.bend -= rest;
        return limits;
    };
    const int32_t hips = bone(Hips);
    if (hips < 0) return pieces;
    const int32_t pelvis = add(hips, -1, Up, Front, {}, .7f);
    int32_t low = -1, high = -1;
    for (uint32_t role = Chest; role <= Chest4; ++role)
        if (const int32_t j = bone(role); j >= 0) {
            if (low < 0) low = j;
            high = j;
        }
    int32_t chest = pelvis;
    if (low >= 0 && low != high)
        chest = add(low, chest, at(high) - at(low), Front, {{-15, 15}, {-15, 15}, {-15, 15}, 3.f}, .7f);
    if (high >= 0) chest = add(high, chest, Up, Front, {{-20, 20}, {-12, 12}, {-14, 14}, 3.f}, .7f);
    const int32_t skull = bone(Head), neck = bone(Neck);
    add(neck >= 0 ? neck : skull, chest, Up, Front, {{-50, 50}, {-35, 45}, {-30, 30}, .3f}, .35f);
    for (const auto [shoulder, elbow, wrist] : {std::array{RightShoulder, RightElbow, RightWrist},
                                                std::array{LeftShoulder, LeftElbow, LeftWrist}}) {
        const int32_t a = bone(shoulder), b = bone(elbow), c = bone(wrist);
        if (a < 0 || b < 0) continue;
        const vec3 upper = at(b) - at(a), lower = c >= 0 ? at(c) - at(b) : upper;
        const int32_t arm = add(a, chest, upper, Front, {{-75, 75}, {-55, 110}, {-80, 80}, .4f}, .3f);
        const int32_t forearm =
            add(b, arm, lower, Front, bent(upper, lower, Front, {{-80, 80}, {-2, 145}, {-8, 8}, .4f}), .3f);
        add(c, forearm, lower, Front, {{-60, 60}, {-50, 50}, {-20, 20}, .2f}, .25f);
    }
    for (const auto [hip, knee, ankle, toe] : {std::array{RightHip, RightKnee, RightAnkle, RightToe},
                                               std::array{LeftHip, LeftKnee, LeftAnkle, LeftToe}}) {
        const int32_t a = bone(hip), b = bone(knee), c = bone(ankle), d = bone(toe);
        if (a < 0 || b < 0) continue;
        const vec3 upper = at(b) - at(a), lower = c >= 0 ? at(c) - at(b) : upper;
        const int32_t thigh = add(a, pelvis, upper, Front, {{-45, 45}, {-25, 30}, {-48, 48}, .6f}, .3f);
        const int32_t shin =
            add(b, thigh, lower, -Front, bent(upper, lower, -Front, {{-15, 15}, {-2, 140}, {-6, 6}, .4f}), .3f);
        add(c, shin, d >= 0 ? at(d) - at(c) : Front, Up, {{-15, 15}, {-45, 25}, {-15, 15}, .2f}, .3f);
    }
    return pieces;
}
// Corpo qualquer: as juntas que movem mais carne, cada uma levada pela mais próxima acima dela.
std::vector<Piece> beast(const Rig& rig, std::span<const uint8_t> lost) {
    const size_t n = rig.parents.size();
    std::vector<float> size(n);
    vec3 low{1e9f}, high{-1e9f};
    for (size_t j = 0; j < n; ++j) {
        if (lost[j] || rig.flesh[j].empty()) continue;
        vec3 from{1e9f}, to{-1e9f};
        for (const vec3 p : rig.flesh[j]) {
            from = glm::min(from, p);
            to = glm::max(to, p);
        }
        size[j] = glm::length(to - from);
        low = glm::min(low, from);
        high = glm::max(high, to);
    }
    std::vector<uint32_t> chosen;
    for (uint32_t j : rig.order)
        if (size[j] > .12f * glm::length(high - low)) chosen.push_back(j);
    std::ranges::stable_sort(chosen, [&](uint32_t a, uint32_t b) { return size[a] > size[b]; });
    if (chosen.size() > maxPieces) chosen.resize(maxPieces);
    // `piece` é sempre a peça dona da junta, como em `owners`: quem não é peça segue a de cima.
    std::vector<int32_t> piece(n, 0);
    std::vector<Piece> pieces;
    for (uint32_t j : rig.order) {
        const int32_t up = rig.parents[j];
        // Uma raiz só, a primeira com carne: o que vem antes dela a segue, e as outras se prendem a ela.
        if (std::ranges::find(chosen, j) == chosen.end()) {
            piece[j] = up >= 0 ? piece[size_t(up)] : 0;
            continue;
        }
        vec3 middle{};
        for (const vec3 p : rig.flesh[j]) middle += p / float(rig.flesh[j].size());
        const vec3 along = unit(middle - rig.rest[j].origin, Up);
        const int32_t parent = pieces.empty() ? -1 : up >= 0 ? piece[size_t(up)] : 0;
        const float friction = 6.f * std::pow(size[j], 3.f);
        piece[j] = int32_t(pieces.size());
        pieces.push_back({j, parent, along, unit(glm::cross(along, std::abs(along.y) < .9f ? Up : Front), Front),
                          {{-25, 25}, {-50, 50}, {-50, 50}, friction}, .7f});
    }
    return pieces;
}

struct Part {
    Pose pose, before; // Da junta que a conduz: agora e um passo atrás.
    vec3 linear{}, angular{};
    vec3 anchor{}; // Onde ela se prende, no espaço da peça que a leva.
    vec3 opening{}; // Quanto já girava ao começar, em graus: em torno do osso, dobrada e para o lado.
};

// Cada queda tem o próprio mundo, só com o que há em volta: o resultado não depende das outras.
struct World {
    JPH::BroadPhaseLayerInterfaceTable layers{2, 2};
    JPH::ObjectLayerPairFilterTable pairs{2};
    JPH::ObjectVsBroadPhaseLayerFilterTable broad{configure(), 2, pairs, 2};
    JPH::PhysicsSystem system;
    std::vector<JPH::BodyID> parts;
    std::vector<JPH::BodyID> supports; // Corpos estáticos do piso e das caixas, para trocar de base junto.

    const JPH::BroadPhaseLayerInterface& configure() {
        layers.MapObjectToBroadPhaseLayer(fixedLayer, JPH::BroadPhaseLayer(0));
        layers.MapObjectToBroadPhaseLayer(bodyLayer, JPH::BroadPhaseLayer(1));
        pairs.EnableCollision(fixedLayer, bodyLayer);
        pairs.EnableCollision(bodyLayer, bodyLayer);
        return layers;
    }
    JPH::BodyInterface& bodies() { return system.GetBodyInterfaceNoLock(); }
};

// A junta mais alta do peito que ainda está no corpo; motion::None em bicho.
uint32_t chestOf(const Rig& rig, std::span<const uint8_t> lost) {
    if (rig.roles[motion::Hips] == motion::None) return motion::None;
    uint32_t chest = motion::None;
    for (uint32_t role = motion::Chest; role <= motion::Chest4; ++role)
        if (const uint32_t j = rig.roles[role]; j != motion::None && !lost[j]) chest = j;
    return chest;
}

// Um ponto da carne que cai junto, no referencial da própria junta.
struct Skin { uint32_t joint; vec3 at; };

// A carne do quadril e a da junta filha dele no caminho até `chest`, cada ponto no referencial da sua junta.
std::vector<Skin> pelvisOf(const Rig& rig, uint32_t hips, uint32_t chest) {
    std::vector<Skin> out;
    const auto take = [&](uint32_t j) {
        for (const vec3 p : rig.flesh[j]) out.push_back({j, inverse(rig.rest[j]) * p});
    };
    take(hips);
    if (chest == hips || chest == motion::None) return out;
    // Sobe de `chest` pelos pais até achar a junta cujo pai é o quadril; fora da coluna dele, nada.
    int32_t j = int32_t(chest);
    while (j >= 0 && rig.parents[size_t(j)] != int32_t(hips)) j = rig.parents[size_t(j)];
    if (j >= 0) take(uint32_t(j));
    return out;
}

struct Fall {
    std::string id, model;
    std::vector<uint8_t> lost, owner; // `owner`: a peça que leva cada junta.
    std::vector<Pose> offsets, shown; // Cada junta no espaço da peça dela, e no mundo.
    std::vector<Part> parts;
    std::vector<std::array<uint8_t, 2>> crossings; // Pares de peças que não colidem.
    vec3 place{}; // Onde começou: escolhe o que há em volta.
    uint32_t hips{}, chest = motion::None;
    std::vector<Skin> pelvis; // A carne do quadril e da primeira junta da coluna, para o ombro.
    float time{}, quiet{};
    bool settled{};
    std::unique_ptr<World> world; // Só enquanto cai.
};

std::vector<Piece> plan(const Rig& rig, std::span<const uint8_t> lost) {
    return rig.roles[motion::Hips] != motion::None ? person(rig, lost) : beast(rig, lost);
}
// Um membro arrancado, sem a raiz do corpo, cai mesmo sendo uma peça só; um corpo inteiro assim fica na pose pronta.
bool articulated(const Rig& rig, std::span<const uint8_t> lost, std::span<const Piece> pieces) {
    return pieces.size() >= (lost[rig.order.front()] ? 1 : minPieces);
}
// A peça de cada junta. Numa pessoa, dedos e clavículas seguem a peça acima deles.
std::vector<uint8_t> owners(const Rig& rig, std::span<const Piece> pieces) {
    std::vector<uint8_t> owner(rig.parents.size());
    for (uint32_t j : rig.order) {
        const auto own = std::ranges::find(pieces, j, &Piece::joint);
        if (own != pieces.end()) owner[j] = uint8_t(own - pieces.begin());
        else if (rig.parents[j] >= 0) owner[j] = owner[size_t(rig.parents[j])];
    }
    return owner;
}

// O menor detalhe que conta, em metros: um centímetro numa pessoa, menos num bicho pequeno.
float grain(const Rig& rig) {
    vec3 low{1e9f}, high{-1e9f};
    for (const auto& points : rig.flesh)
        for (const vec3 p : points) {
            low = glm::min(low, p);
            high = glm::max(high, p);
        }
    return low.x <= high.x ? std::clamp(.006f * glm::length(high - low), .0002f, .01f) : .01f;
}

struct HullPoints {
    JPH::Array<JPH::Vec3> points;
    vec3 low{1e9f}, high{-1e9f};

    void add(std::span<const vec3> flesh, const Pose& place) {
        for (const vec3 p : flesh) {
            const vec3 q = place * p;
            points.push_back(toJolt(q));
            low = glm::min(low, q);
            high = glm::max(high, q);
        }
    }

    JPH::ShapeRefC make(float fine) {
        if (points.size() >= 4 && std::min({high.x - low.x, high.y - low.y, high.z - low.z}) > fine) {
            JPH::ConvexHullShapeSettings settings(points, fine);
            settings.SetDensity(density);
            const auto made = settings.Create();
            if (!made.HasError() && made.Get()->GetVolume() > 10.f * fine * fine * fine) return made.Get();
        }
        // Junta quase sem malha: um bloco pequeno no lugar dela.
        if (points.empty()) low = high = vec3{0.f};
        const vec3 middle = .5f * (low + high), half = glm::max(.5f * (high - low), vec3{2.f * fine});
        JPH::Array<JPH::Vec3> corners;
        for (int c = 0; c < 8; ++c)
            corners.push_back(
                toJolt(middle + half * vec3{(c & 1) ? 1.f : -1.f, (c & 2) ? 1.f : -1.f, (c & 4) ? 1.f : -1.f}));
        JPH::ConvexHullShapeSettings settings(corners, fine);
        settings.SetDensity(density);
        const auto made = settings.Create();
        if (made.HasError()) throw std::runtime_error("Forma do corpo inválida na queda");
        return made.Get();
    }
};

JPH::ShapeRefC hull(const Rig& rig, const Fall& fall, size_t piece, float fine) {
    HullPoints points;
    for (size_t j = 0; j < rig.flesh.size(); ++j)
        if (fall.owner[j] == piece && !fall.lost[j])
            points.add(rig.flesh[j], fall.offsets[j] * inverse(rig.rest[j]));
    return points.make(fine);
}

std::vector<JPH::ShapeRefC> hulls(const Rig& rig, const Fall& fall, size_t count, float fine) {
    std::vector<JPH::ShapeRefC> shapes;
    for (size_t i = 0; i < count; ++i) shapes.push_back(hull(rig, fall, i, fine));
    return shapes;
}

// Os pares que não colidem: peças presas uma à outra ou à mesma, e as que a malha já cruzava na pose de onde caiu,
// como a mão na saia. Separá-las à força daria um tranco.
std::vector<std::array<uint8_t, 2>> crossings(const Fall& fall, std::span<const Piece> pieces,
                                              std::span<const JPH::ShapeRefC> shapes) {
    std::vector<JPH::Mat44> places;
    for (size_t i = 0; i < pieces.size(); ++i) {
        const Pose& at = fall.parts[i].pose;
        places.push_back(JPH::Mat44::sRotationTranslation(toJolt(at.rotation), toJolt(at.origin))
                             .PreTranslated(shapes[i]->GetCenterOfMass()));
    }
    std::vector<std::array<uint8_t, 2>> result;
    for (size_t a = 0; a < pieces.size(); ++a)
        for (size_t b = a + 1; b < pieces.size(); ++b) {
            bool cross = pieces[b].parent == int32_t(a) || pieces[b].parent == pieces[a].parent;
            if (!cross) {
                JPH::AnyHitCollisionCollector<JPH::CollideShapeCollector> hit;
                JPH::CollisionDispatch::sCollideShapeVsShape(shapes[a], shapes[b], JPH::Vec3::sOne(), JPH::Vec3::sOne(),
                                                             places[a], places[b], {}, {},
                                                             JPH::CollideShapeSettings{}, hit);
                cross = hit.HadHit();
            }
            if (cross) result.push_back({uint8_t(a), uint8_t(b)});
        }
    return result;
}

// Os eixos da junta no espaço da peça que a leva e no da própria: X ao longo do osso, Y no eixo em que dobra.
// Em repouso coincidem; os do repouso vão com o osso logo acima da junta, que é sobre ele que ela gira.
std::array<quat, 2> axes(const Rig& rig, const Fall& fall, const Piece& piece) {
    const quat rest = glm::quat_cast(glm::mat3{piece.along, piece.bend, glm::cross(piece.along, piece.bend)});
    const int32_t bone = rig.parents[piece.joint];
    const quat carrier = bone >= 0 ? fall.offsets[size_t(bone)].rotation
                                   * glm::conjugate(rig.rest[size_t(bone)].rotation)
                                   : quat{1, 0, 0, 0};
    return {glm::normalize(carrier * rest), glm::normalize(glm::conjugate(rig.rest[piece.joint].rotation) * rest)};
}
// Os três ângulos da junta como o Jolt os mede, em graus: em torno do osso, dobrada e para o lado.
vec3 opened(quat q) {
    if (q.w < 0.f) q = -q;
    const float n = std::sqrt(q.w * q.w + q.x * q.x);
    const quat twist = n > 1e-6f ? quat{q.w / n, q.x / n, 0.f, 0.f} : quat{1.f, 0.f, 0.f, 0.f};
    const quat swing = q * glm::conjugate(twist);
    return glm::degrees(2.f * vec3{std::atan2(twist.x, twist.w),
                                   std::atan2(swing.y, swing.w), std::atan2(swing.z, swing.w)});
}

// Os apoios são os mesmos para testar uma pose e para simular a queda.
std::unique_ptr<World> supportWorld(vec3 place, size_t count, float fine, const Room& room, const View& view) {
    auto world = std::make_unique<World>();
    const solids::Area area{place - reachLow, place + reachHigh};
    const auto boxes = solids::fixedBoxes(room, &view, &area);
    const auto ground = solids::terrainShapes(room, &area);
    if (boxes.size() + ground.size() > solids::maxFixed) throw std::length_error("Colisores fixos demais para a queda");
    world->system.Init(JPH::uint(boxes.size() + ground.size() + count), 1, maxPairs, maxContacts, world->layers, world->broad,
                       world->pairs);
    world->system.SetGravity({0.f, -9.81f, 0.f});
    JPH::PhysicsSettings settings;
    settings.mMaxInFlightBodyPairs = int(maxPairs);
    settings.mPenetrationSlop = .4f * fine;
    settings.mSpeculativeContactDistance = 2.f * fine;
    settings.mNumVelocitySteps = 24;
    settings.mNumPositionSteps = 8;
    settings.mAllowSleeping = false;
    // Sem nada herdado do passo anterior, o passo só depende do que o save guarda.
    settings.mConstraintWarmStart = false;
    settings.mUseBodyPairContactCache = false;
    world->system.SetPhysicsSettings(settings);
    auto& bodies = world->bodies();
    const auto put = [&](const JPH::BodyCreationSettings& made) {
        auto* body = bodies.CreateBody(made);
        if (!body) throw std::runtime_error("Não foi possível criar um apoio da queda no Jolt");
        const JPH::BodyID id = body->GetID();
        world->supports.push_back(id);
        bodies.AddBody(id, JPH::EActivation::DontActivate);
    };
    // Uma peça espremida que passe do meio de um piso fino sairia por baixo: para quem cai, o que está sob ele é grosso.
    for (auto box : boxes) {
        if (box.center.y + box.half.y <= place.y) {
            box.half.y += .5f * thick;
            box.center.y -= .5f * thick;
        }
        JPH::BodyCreationSettings made(solids::boxShape(box.half), toJolt(box.center),
                                       JPH::Quat::sRotation(JPH::Vec3::sAxisY(), box.yaw), JPH::EMotionType::Static,
                                       fixedLayer);
        made.mFriction = .85f;
        put(made);
    }
    for (const auto& shape : ground) {
        JPH::BodyCreationSettings made(shape, JPH::RVec3::sZero(), JPH::Quat::sIdentity(),
                                       JPH::EMotionType::Static, fixedLayer);
        made.mFriction = .85f;
        put(made);
    }
    return world;
}

// Monta os corpos móveis. Começar e continuar de um save passam pelo mesmo caminho.
void build(Fall& fall, const Rig& rig, std::span<const Piece> pieces, std::span<const JPH::ShapeRefC> shapes,
           std::unique_ptr<World> world) {
    auto& bodies = world->bodies();
    const JPH::Ref<JPH::GroupFilterTable> group = new JPH::GroupFilterTable(JPH::uint(pieces.size()));
    for (const auto [a, b] : fall.crossings) group->DisableCollision(a, b);
    std::vector<JPH::Body*> made;
    for (size_t i = 0; i < pieces.size(); ++i) {
        const auto& part = fall.parts[i];
        JPH::BodyCreationSettings settings(shapes[i], toJolt(part.pose.origin), toJolt(part.pose.rotation),
                                           JPH::EMotionType::Dynamic, bodyLayer);
        settings.mMotionQuality = JPH::EMotionQuality::LinearCast;
        settings.mFriction = pieces[i].contact;
        settings.mRestitution = 0.f;
        settings.mAllowSleeping = false;
        settings.mMaxLinearVelocity = 20.f;
        settings.mMaxAngularVelocity = 25.f;
        settings.mCollisionGroup = {group, 0, JPH::CollisionGroup::SubGroupID(i)};
        settings.mLinearVelocity = toJolt(part.linear);
        settings.mAngularVelocity = toJolt(part.angular);
        // Um pé leve sob o corpo inteiro afunda no chão: cada peça pesa ao menos parte da que a leva.
        const int32_t up = pieces[i].parent;
        const float carried = up < 0 ? 0.f : 1.f / made[size_t(up)]->GetMotionProperties()->GetInverseMass();
        settings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
        settings.mMassPropertiesOverride.mMass = std::max(shapes[i]->GetMassProperties().mMass, lightest * carried);
        auto* body = bodies.CreateBody(settings);
        if (!body) throw std::runtime_error("Não foi possível criar um corpo da queda no Jolt");
        made.push_back(body);
        bodies.AddBody(made.back()->GetID(), JPH::EActivation::Activate);
        world->parts.push_back(made.back()->GetID());
        const auto& piece = pieces[i];
        if (up < 0) continue;
        const auto [carrier, own] = axes(rig, fall, piece);
        using Six = JPH::SixDOFConstraintSettings;
        JPH::Ref<Six> joint = new Six;
        joint->mSpace = JPH::EConstraintSpace::LocalToBodyCOM;
        joint->mPosition1 = toJolt(part.anchor) - shapes[size_t(up)]->GetCenterOfMass();
        joint->mPosition2 = -shapes[i]->GetCenterOfMass();
        joint->mAxisX1 = toJolt(carrier * vec3{1, 0, 0}).Normalized();
        joint->mAxisY1 = toJolt(carrier * Up).Normalized();
        joint->mAxisX2 = toJolt(own * vec3{1, 0, 0}).Normalized();
        joint->mAxisY2 = toJolt(own * Up).Normalized();
        joint->mSwingType = JPH::ESwingType::Pyramid;
        for (const auto axis : {Six::TranslationX, Six::TranslationY, Six::TranslationZ}) joint->MakeFixedAxis(axis);
        // A pose de onde caiu vale sempre: puxar para o limite de uma vez daria um tranco.
        const auto limit = [&](Six::EAxis axis, vec2 range, float opening) {
            joint->SetLimitedAxis(axis, glm::radians(std::min(range.x, opening)),
                                  glm::radians(std::max(range.y, opening)));
            joint->mMaxFriction[axis] = piece.limits.friction;
        };
        limit(Six::RotationX, piece.limits.twist, part.opening.x);
        limit(Six::RotationY, piece.limits.bend, part.opening.y);
        limit(Six::RotationZ, piece.limits.side, part.opening.z);
        world->system.AddConstraint(joint->Create(*made[size_t(up)], *made[i]));
    }
    world->system.OptimizeBroadPhase();
    fall.world = std::move(world);
}

bool clearShape(const World& world, const JPH::Shape& shape, const Pose& pose) {
    const auto rotation = toJolt(pose.rotation);
    const JPH::RVec3 center(toJolt(pose.origin) + rotation * shape.GetCenterOfMass());
    const auto transform = JPH::RMat44::sRotationTranslation(rotation, center);
    JPH::ClosestHitCollisionCollector<JPH::CollideShapeCollector> hit;
    world.system.GetNarrowPhaseQueryNoLock().CollideShape(&shape, JPH::Vec3::sOne(), transform,
                                                        JPH::CollideShapeSettings{}, center, hit);
    return !hit.HadHit() || hit.mHit.mPenetrationDepth <= world.system.GetPhysicsSettings().mPenetrationSlop;
}

// Uma esfera contida num dos convexos e centrada no pivô não muda em nenhum dos giros da busca.
float pivotCore(const Fall& fall, std::span<const JPH::ShapeRefC> shapes, vec3 pivot) {
    float core = 0.f;
    for (size_t i = 0; i < shapes.size(); ++i) {
        const auto& hull = static_cast<const JPH::ConvexHullShape&>(*shapes[i]);
        const auto point = toJolt(inverse(fall.parts[i].pose) * pivot) - hull.GetCenterOfMass();
        float radius = hull.GetInnerRadius();
        for (const auto& plane : hull.GetPlanes()) radius = std::min(radius, -plane.SignedDistance(point));
        // A esfera deve caber mesmo na forma reduzida antes de arredondar as arestas.
        core = std::max(core, radius - hull.GetConvexRadius());
    }
    return core;
}

float underside(const JPH::Shape& shape, const Pose& pose) {
    const auto& convex = static_cast<const JPH::ConvexShape&>(shape);
    const auto rotation = toJolt(pose.rotation);
    const auto down = -JPH::Vec3::sAxisY();
    JPH::ConvexShape::SupportBuffer buffer;
    const auto* support = convex.GetSupportFunction(JPH::ConvexShape::ESupportMode::IncludeConvexRadius,
                                                    buffer, JPH::Vec3::sOne());
    const auto lowest = support->GetSupport(rotation.Conjugated() * down) + shape.GetCenterOfMass();
    return pose.origin.y + (rotation * lowest).GetY();
}

struct SupportContact : JPH::CollideShapeCollector {
    float slop, relativeFloor;
    bool blocked{}, supported{};

    SupportContact(float slop, float relativeFloor) : slop(slop), relativeFloor(relativeFloor) {}
    void AddHit(const JPH::CollideShapeResult& hit) override {
        if (hit.mPenetrationDepth > slop) { blocked = true; ForceEarlyOut(); return; }
        const auto axis = hit.mPenetrationAxis;
        const float down = -axis.GetY();
        if (down > 0.f && 4.f * down * down >= axis.LengthSq() &&
            std::abs(hit.mContactPointOn2.GetY() - relativeFloor) <= slop) supported = true;
    }
};

bool clearNearFloor(const World& world, const JPH::Shape& shape, const Pose& pose, float floor, float slop,
                    bool& supported) {
    const auto rotation = toJolt(pose.rotation);
    const JPH::RVec3 center(toJolt(pose.origin) + rotation * shape.GetCenterOfMass());
    const auto transform = JPH::RMat44::sRotationTranslation(rotation, center);
    JPH::CollideShapeSettings settings;
    settings.mMaxSeparationDistance = slop;
    SupportContact hit(slop, floor - float(center.GetY()));
    world.system.GetNarrowPhaseQueryNoLock().CollideShape(&shape, JPH::Vec3::sOne(), transform, settings, center, hit);
    supported |= hit.supported;
    return !hit.blocked;
}

// Rumo atual primeiro; depois cresce o desvio nos dois sentidos. Para uma inclinação, tenta rumos mais espaçados
// antes de preencher o intervalo fino, evitando repetir as mesmas consultas.
template<class Accepts>
std::optional<quat> headings(const Accepts& accepts, int spacing) {
    constexpr int halfTurn = 36;
    constexpr float increment = std::numbers::pi_v<float> / halfTurn;
    for (int pass = 0; pass < (spacing == 1 ? 1 : 2); ++pass) {
        for (int i = pass; i <= halfTurn; i += (pass == 0 ? spacing : 1)) {
            if (pass != 0 && i % spacing == 0) continue;
            for (const int sign : {1, -1}) {
                if (sign < 0 && (i == 0 || i == halfTurn)) break;
                const quat yaw = glm::angleAxis(float(sign * i) * increment, Up);
                if (accepts(yaw)) return yaw;
            }
        }
    }
    return {};
}

// Eixos no referencial do corpo: o segundo giro é em Y global e não altera nenhuma cota.
// Para cada eixo, só sondamos o mundo se o ponto mais baixo toca a cota pedida, sem transladar o pivô.
template<class Candidate>
std::optional<quat> supportedTilt(const World& world, const Fall& fall, std::span<const JPH::ShapeRefC> shapes,
                                  float floor, const Candidate& candidate) {
    const float slop = world.system.GetPhysicsSettings().mPenetrationSlop;
    constexpr float circle = 2.f * std::numbers::pi_v<float>;
    constexpr int axes = 36, steps = 18; // Uma volta dos eixos horizontais; até deitar de lado, em passos de 5°.
    constexpr float step = circle / (4.f * steps);
    const auto altitude = [&](quat lean) {
        float low = underside(*shapes[0], candidate(fall.parts[0].pose, lean));
        for (size_t i = 1; i < shapes.size(); ++i)
            low = std::min(low, underside(*shapes[i], candidate(fall.parts[i].pose, lean)));
        return low - floor;
    };
    const auto tryLean = [&](quat lean) {
        uint32_t near = 0;
        for (size_t i = 0; i < shapes.size(); ++i)
            if (underside(*shapes[i], candidate(fall.parts[i].pose, lean)) <= floor + slop)
                near |= uint32_t{1} << i;
        return headings([&](quat yaw) {
            const quat turn = glm::normalize(yaw * lean);
            bool supported = false;
            for (size_t i = 0; i < shapes.size(); ++i) {
                const auto pose = candidate(fall.parts[i].pose, turn);
                if (near & (uint32_t{1} << i)) {
                    if (!clearNearFloor(world, *shapes[i], pose, floor, slop, supported)) return false;
                } else if (!clearShape(world, *shapes[i], pose)) return false;
            }
            return supported;
        }, 3).transform([&](quat yaw) { return glm::normalize(yaw * lean); });
    };
    std::array<vec3, axes> direction;
    for (int i = 0; i < axes; ++i) {
        const float angle = float(i) * circle / axes;
        direction[i] = {std::cos(angle), 0.f, std::sin(angle)};
    }
    std::array<float, axes> prior;
    prior.fill(altitude(quat{1, 0, 0, 0}));
    for (int sample = 1; sample <= steps; ++sample) {
        const float angle = float(sample) * step;
        for (int axis = 0; axis < axes; ++axis) {
            const quat lean = glm::angleAxis(angle, direction[axis]);
            const float height = altitude(lean);
            const float previous = std::exchange(prior[axis], height);
            if (std::abs(height) <= slop) {
                if (auto turn = tryLean(lean)) return turn;
            } else if (std::abs(previous) > slop && (previous < 0.f) != (height < 0.f)) {
                float low = angle - step, high = angle;
                for (int refine = 0; refine < 10; ++refine) {
                    const float middle = .5f * (low + high);
                    if ((altitude(glm::angleAxis(middle, direction[axis])) < 0.f) == (previous < 0.f)) low = middle;
                    else high = middle;
                }
                const quat level = glm::angleAxis(.5f * (low + high), direction[axis]);
                if (std::abs(altitude(level)) <= slop)
                    if (auto turn = tryLean(level)) return turn;
            }
        }
    }
    return {};
}

void shiftPose(Fall& fall, vec3 delta) {
    fall.place += delta;
    for (auto& pose : fall.shown) pose.origin += delta;
    for (auto& part : fall.parts) {
        part.pose.origin += delta;
        part.before.origin += delta;
    }
}

void shiftContacts(World& world, vec3 delta) {
    const auto shift = toJolt(delta);
    auto& bodies = world.bodies();
    for (const auto id : world.supports)
        bodies.SetPosition(id, bodies.GetPosition(id) + shift, JPH::EActivation::DontActivate);
    for (const auto id : world.parts)
        bodies.SetPosition(id, bodies.GetPosition(id) + shift, JPH::EActivation::DontActivate);
}

// As juntas no mundo entre os dois últimos passos; `amount` 1 é o último.
void show(Fall& fall, float amount) {
    for (size_t j = 0; j < fall.offsets.size(); ++j) {
        const auto& part = fall.parts[fall.owner[j]];
        Pose at = part.pose;
        if (amount < 1.f) at = {glm::mix(part.before.origin, at.origin, amount),
                                glm::normalize(glm::slerp(part.before.rotation, at.rotation, amount))};
        fall.shown[j] = at * fall.offsets[j];
    }
}

void settle(Fall& fall) {
    for (auto& part : fall.parts) {
        part.before = part.pose;
        part.linear = part.angular = {};
    }
    fall.settled = true;
    fall.world.reset();
}

void step(Fall& fall, JPH::TempAllocator& temp, JPH::JobSystem& jobs) {
    auto& world = *fall.world;
    auto& bodies = world.bodies();
    // Passado o tombo, as juntas endurecem até o corpo parar.
    const float stiff = std::max(0.f, fall.time - 1.2f), slow = std::max(0.f, fall.time - 2.f);
    for (size_t i = 0; i < fall.parts.size(); ++i) {
        const auto& part = fall.parts[i];
        // O que vale é o que a queda guarda, e não o centro de massa do Jolt: assim o save retoma no mesmo bit.
        bodies.SetPositionAndRotation(world.parts[i], toJolt(part.pose.origin), toJolt(part.pose.rotation),
                                      JPH::EActivation::DontActivate);
        bodies.SetLinearAndAngularVelocity(world.parts[i], toJolt(part.linear), toJolt(part.angular));
        auto* moved = world.system.GetBodyLockInterfaceNoLock().TryGetBody(world.parts[i])->GetMotionProperties();
        moved->SetAngularDamping(.4f + 6.f * stiff);
        moved->SetLinearDamping(.05f + 10.f * slow);
    }
    // Um morto não se equilibra sentado: enquanto o tronco está em pé, o peso o leva para onde já pende.
    if (fall.chest != motion::None) {
        const auto joint = [&](uint32_t j) { return (fall.parts[fall.owner[j]].pose * fall.offsets[j]).origin; };
        const vec3 rise = joint(fall.chest) - joint(fall.hips);
        if (rise.y > .5f * glm::length(rise))
            bodies.AddForce(world.parts[fall.owner[fall.chest]], toJolt(unit({rise.x, 0.f, rise.z}, {}) * topple));
    }
    const auto errors = world.system.Update(float(fixedStep), 1, &temp, &jobs);
    float fastest = 0.f, spin = 0.f;
    bool sane = errors == JPH::EPhysicsUpdateError::None;
    for (const auto id : world.parts) {
        const auto* body = world.system.GetBodyLockInterfaceNoLock().TryGetBody(id);
        const vec3 linear = fromJolt(body->GetLinearVelocity()), angular = fromJolt(body->GetAngularVelocity());
        sane = sane && finite(fromJolt(body->GetPosition())) && finite(fromJolt(body->GetRotation())) &&
               finite(linear) &&
               finite(angular);
        fastest = std::max(fastest, glm::length(linear));
        spin = std::max(spin, glm::length(angular));
    }
    // Passo que não fechou: o corpo fica como estava antes dele.
    if (!sane) return settle(fall);
    for (size_t i = 0; i < fall.parts.size(); ++i) {
        const auto* body = world.system.GetBodyLockInterfaceNoLock().TryGetBody(world.parts[i]);
        auto& part = fall.parts[i];
        part.before = std::exchange(part.pose, {fromJolt(body->GetPosition()), fromJolt(body->GetRotation())});
        part.linear = fromJolt(body->GetLinearVelocity());
        part.angular = fromJolt(body->GetAngularVelocity());
    }
    fall.time += float(fixedStep);
    fall.quiet = fastest < .08f && spin < .8f ? fall.quiet + float(fixedStep) : 0.f;
    // Quem ainda despenca aos três segundos, num vão, segue até bater.
    if ((fall.time > .4f && fall.quiet >= .15f) || (fall.time >= 2.8f && fastest < 1.2f) ||
        fall.time >= 6.f) settle(fall);
}

// Um tiro ou uma pancada: a parte atingida leva até onde aguenta, e o resto empurra o corpo inteiro.
void strike(Fall& fall, const Impulse& hit) {
    const float length = glm::length(hit.direction);
    if (!(hit.force > 0.f) || !finite(hit.point) || !std::isfinite(hit.force) || !(length > 1e-6f)) return;
    const vec3 direction = hit.direction / length;
    auto& world = *fall.world;
    auto& bodies = world.bodies();
    const auto body = [&](size_t i) { return world.system.GetBodyLockInterfaceNoLock().TryGetBody(world.parts[i]); };
    size_t nearest = 0;
    float best = std::numeric_limits<float>::max(), mass = 0.f;
    for (size_t i = 0; i < fall.parts.size(); ++i) {
        mass += 1.f / body(i)->GetMotionProperties()->GetInverseMass();
        const auto box = body(i)->GetWorldSpaceBounds();
        if (const float far = std::sqrt(box.GetSqDistanceTo(toJolt(hit.point))); far < best) {
            best = far;
            nearest = i;
        }
    }
    const float own = std::min(hit.force, 5.f / body(nearest)->GetMotionProperties()->GetInverseMass());
    bodies.AddImpulse(world.parts[nearest], toJolt(direction * own), toJolt(hit.point));
    const vec3 rest = direction * std::min((hit.force - own) / mass, 4.f);
    for (size_t i = 0; i < fall.parts.size(); ++i) {
        fall.parts[i].linear = fromJolt(bodies.GetLinearVelocity(world.parts[i])) + rest;
        fall.parts[i].angular = fromJolt(bodies.GetAngularVelocity(world.parts[i]));
    }
}

Json array(glm::dvec3 v) { return {v.x, v.y, v.z}; }
void append(Json& out, const Pose& p, glm::dvec3 at) {
    for (const double v : {at.x, at.y, at.z}) out.push_back(v);
    for (const float v : {p.rotation.x, p.rotation.y, p.rotation.z, p.rotation.w})
        out.push_back(v);
}
[[noreturn]] void broken(const std::string& why) { throw std::invalid_argument("Queda salva inválida: " + why); }
float number(const Json& value) {
    const float read = value.is_number() ? value.get<float>() : NAN;
    if (!std::isfinite(read)) broken("número não finito");
    return read;
}
vec3 vector(const Json& row, size_t from = 0) {
    if (!row.is_array() || row.size() < from + 3) broken("vetor incompleto");
    return {number(row[from]), number(row[from + 1]), number(row[from + 2])};
}
vec3 place(const Json& row, size_t from, const OriginFrame& frame) {
    if (!row.is_array() || row.size() < from + 3) broken("ponto incompleto");
    glm::dvec3 global{};
    for (int i = 0; i < 3; ++i) {
        const auto& component = row[from + size_t(i)];
        if (!component.is_number()) broken("coordenada inválida");
        global[i] = component.get<double>();
    }
    return frame.toLocal(GlobalPoint{global}).value;
}
Pose posed(const Json& row, size_t from = 0, const OriginFrame* frame = nullptr) {
    if (!row.is_array() || row.size() < from + 7) broken("pose incompleta");
    const Pose read{frame ? place(row, from, *frame) : vector(row, from),
                    {number(row[from + 6]), number(row[from + 3]), number(row[from + 4]), number(row[from + 5])}};
    if (std::abs(glm::dot(read.rotation, read.rotation) - 1.f) > .001f) broken("rotação sem norma");
    return read;
}
} // namespace

struct Falls::Impl {
    std::shared_ptr<const solids::JoltRuntime> runtime = solids::joltRuntime();
    JPH::TempAllocatorImpl temp{8 * 1024 * 1024};
    JPH::JobSystemSingleThreaded jobs{JPH::cMaxPhysicsJobs};
    std::vector<Fall> falls;
    double remainder{};
    OriginFrame frame; // Base em que as coordenadas locais das quedas estão.

    const Fall* find(std::string_view id) const {
        const auto it = std::ranges::find(falls, id, &Fall::id);
        return it == falls.end() ? nullptr : &*it;
    }
};

Falls::Falls() : impl(std::make_unique<Impl>()) {}
Falls::~Falls() = default;

namespace {
bool valid(const Figure& figure) {
    return figure.rig && !figure.rig->parents.empty() && figure.world.size() == figure.rig->parents.size() &&
           figure.lost.size() == figure.world.size() && std::ranges::all_of(figure.world,
                               [](const Pose& p) { return finite(p.origin) && finite(p.rotation); });
}

Fall seed(std::string_view id, const Figure& figure, vec3 velocity, std::span<const Piece> pieces) {
    const Rig& rig = *figure.rig;
    const size_t n = rig.parents.size();
    Fall fall;
    fall.id = id;
    fall.model = rig.model;
    fall.lost = figure.lost;
    fall.owner = owners(rig, pieces);
    fall.hips = pieces.front().joint;
    fall.place = figure.world[fall.hips].origin;
    fall.chest = chestOf(rig, figure.lost);
    fall.pelvis = pelvisOf(rig, fall.hips, fall.chest);
    for (const auto& piece : pieces) {
        Part part;
        part.pose = {figure.world[piece.joint].origin, glm::normalize(figure.world[piece.joint].rotation)};
        part.before = part.pose;
        part.linear = finite(velocity) ? velocity : vec3{0.f};
        if (piece.parent >= 0) part.anchor = inverse(fall.parts[size_t(piece.parent)].pose) * part.pose.origin;
        fall.parts.push_back(part);
    }
    for (size_t j = 0; j < n; ++j) {
        Pose offset = inverse(fall.parts[fall.owner[j]].pose) * figure.world[j];
        offset.rotation = glm::normalize(offset.rotation);
        fall.offsets.push_back(offset);
    }
    for (size_t i = 1; i < pieces.size(); ++i) {
        const auto [carrier, own] = axes(rig, fall, pieces[i]);
        const quat up = fall.parts[size_t(pieces[i].parent)].pose.rotation * carrier;
        fall.parts[i].opening = opened(glm::conjugate(up) * fall.parts[i].pose.rotation * own);
    }
    return fall;
}
} // namespace

struct Placement {
    std::shared_ptr<const solids::JoltRuntime> runtime;
    OriginFrame frame;
    Fall fall;
};

PlacementFit fitPlacement(std::string_view id, const Figure& figure, vec3 feet, const Room& room, const View& view) {
    if (!valid(figure)) return {};
    auto runtime = solids::joltRuntime();
    const Rig& rig = *figure.rig;
    const auto pieces = plan(rig, figure.lost);
    const float fine = grain(rig);
    if (!articulated(rig, figure.lost, pieces)) {
        // Uma malha rígida conserva a sua pose; testa cada junta que ainda tem volume, sem criar uma queda.
        auto world = supportWorld(feet, 0, fine, room, view);
        for (const auto j : rig.order) {
            if (figure.lost[j] || rig.flesh[j].empty()) continue;
            HullPoints points;
            points.add(rig.flesh[j], inverse(rig.rest[j]));
            if (!clearShape(*world, *points.make(fine), figure.world[j])) return {};
        }
        return {true, {}};
    }
    Fall fall = seed(id, figure, {}, pieces);
    const auto shapes = hulls(rig, fall, pieces.size(), fine);
    const vec3 pivot = fall.place;
    fall.place = {feet.x, pivot.y, feet.z};
    auto world = supportWorld(fall.place, pieces.size(), fine, room, view);
    const auto candidate = [&](const Pose& part, quat q) {
        return Pose{fall.place + q * (part.origin - pivot), q * part.rotation};
    };
    const auto fits = [&](quat q) {
        for (size_t i = 0; i < shapes.size(); ++i)
            if (!clearShape(*world, *shapes[i], candidate(fall.parts[i].pose, q))) return false;
        return true;
    };
    quat turn{1, 0, 0, 0};
    if (!fits(turn)) {
        const float core = pivotCore(fall, shapes, pivot);
        if (core > world->system.GetPhysicsSettings().mPenetrationSlop) {
            const JPH::SphereShape fixed(core);
            if (!clearShape(*world, fixed, {fall.place, turn})) return {};
        }
        // Não muda a orientação se já cabe; esgota os rumos verticais antes de inclinar a figura inteira.
        auto yaw = headings([&](quat q) { return q.y != 0.f && fits(q); }, 1);
        if (!yaw) yaw = supportedTilt(*world, fall, shapes, feet.y, candidate);
        if (!yaw) return {};
        turn = *yaw;
    }
    fall.crossings = crossings(fall, pieces, shapes);
    for (auto& part : fall.parts) part.before = part.pose = candidate(part.pose, turn);
    fall.shown.resize(figure.world.size());
    build(fall, rig, pieces, shapes, std::move(world));
    show(fall, 1.f);
    return {true, std::make_shared<Placement>(Placement{std::move(runtime), view.origin, std::move(fall)})};
}

bool clearBodyBox(vec3 feet, vec3 half, quat turn, const Room& room, const View& view) {
    const auto runtime = solids::joltRuntime();
    constexpr float fine = .01f;
    const auto world = supportWorld(feet, 0, fine, room, view);
    return clearShape(*world, *solids::boxShape(half), {feet + Up * half.y, turn});
}

bool Falls::start(std::string_view id, const Figure& figure, vec3 velocity, const Room& room, const View& view,
                  const std::optional<Impulse>& hit) {
    if (has(id) || !valid(figure)) return false;
    const Rig& rig = *figure.rig;
    const auto pieces = plan(rig, figure.lost);
    if (!articulated(rig, figure.lost, pieces)) return false;
    Fall fall = seed(id, figure, velocity, pieces);
    const float fine = grain(rig);
    const auto shapes = hulls(rig, fall, pieces.size(), fine);
    fall.crossings = crossings(fall, pieces, shapes);
    fall.shown.resize(figure.world.size());
    build(fall, rig, pieces, shapes, supportWorld(fall.place, pieces.size(), fine, room, view));
    if (hit) strike(fall, *hit);
    show(fall, 1.f);
    if (impl->falls.empty()) impl->frame = view.origin;
    impl->falls.push_back(std::move(fall));
    return true;
}

bool Falls::adopt(Placement& placed, const OriginFrame& frame) {
    auto& fall = placed.fall;
    if (!fall.world) return false;
    rebase(frame);
    const vec3 delta = vec3(placed.frame.global() - frame.global());
    if (delta != vec3{}) {
        shiftPose(fall, delta);
        shiftContacts(*fall.world, delta);
    }
    release(fall.id);
    impl->falls.push_back(std::move(fall));
    return true;
}

void Falls::rebase(const OriginFrame& next) {
    auto& p = *impl;
    if (p.frame.global() == next.global()) return;
    const glm::vec3 delta = glm::vec3(p.frame.global() - next.global());
#ifdef VIGILIA_DEVELOPMENT
    const bool traceRebase = std::getenv("VIGILIA_TRACE_REBASE") != nullptr;
    // Sono e contatos das peças; só percorre quando a variável de rastreio está definida.
    auto snapshot = [&](auto& world) {
        std::pair<std::vector<uint32_t>,std::vector<std::pair<uint32_t,uint32_t>>> state;
        if (!traceRebase) return state;
        for (const auto part : world.parts) if (!world.bodies().IsActive(part)) state.first.push_back(part.GetIndexAndSequenceNumber());
        for (const auto part : world.parts)
            for (const auto support : world.supports)
                if (world.system.WereBodiesInContact(part,support)) state.second.emplace_back(part.GetIndexAndSequenceNumber(),support.GetIndexAndSequenceNumber());
        return state;
    };
#endif
    for (auto& fall : p.falls) {
        shiftPose(fall, delta);
        if (!fall.world) continue;
#ifdef VIGILIA_DEVELOPMENT
        const auto stateBefore = snapshot(*fall.world);
#endif
        shiftContacts(*fall.world, delta);
#ifdef VIGILIA_DEVELOPMENT
        if (traceRebase) {
            const auto stateAfter = snapshot(*fall.world);
            if (stateAfter != stateBefore) throw std::logic_error("Troca de base alterou sono ou contatos das peças");
            std::fprintf(stderr,"REBASE_FALL parts=%zu supports=%zu dormindo=%zu->%zu contatos=%zu->%zu\n",
                fall.world->parts.size(),fall.world->supports.size(),stateBefore.first.size(),stateAfter.first.size(),stateBefore.second.size(),stateAfter.second.size());
        }
#endif
    }
#ifdef VIGILIA_DEVELOPMENT
    if (traceRebase) std::fprintf(stderr,"REBASE_FALL falls=%zu assentadas=%zu\n",p.falls.size(),std::ranges::count(p.falls,true,&Fall::settled));
#endif
    p.frame = next;
}

void Falls::advance(float dt) {
    auto& p = *impl;
    if (!std::isfinite(dt) || dt <= 0.f || std::ranges::all_of(p.falls, &Fall::settled)) return;
    p.remainder = std::min(p.remainder + dt, maxSteps * fixedStep);
    for (; p.remainder >= fixedStep; p.remainder -= fixedStep)
        for (auto& fall : p.falls)
            if (fall.world) {
                step(fall, p.temp, p.jobs);
                if (fall.settled) show(fall, 1.f);
            }
    for (auto& fall : p.falls)
        if (fall.world) show(fall, float(p.remainder / fixedStep));
    if (std::ranges::all_of(p.falls, &Fall::settled)) p.remainder = 0.;
}

void Falls::finish(std::string_view id) {
    auto& p = *impl;
    const auto it = std::ranges::find(p.falls, id, &Fall::id);
    if (it == p.falls.end() || !it->world) return;
    // `step` assenta de qualquer jeito até seis segundos de queda, então o laço sempre termina.
    while (it->world && !it->settled) step(*it, p.temp, p.jobs);
    show(*it, 1.f);
}

void Falls::release(std::string_view id) { std::erase_if(impl->falls, [&](const Fall& f) { return f.id == id; }); }
void Falls::clear() {
    impl->falls.clear();
    impl->remainder = 0.;
}
bool Falls::has(std::string_view id) const { return impl->find(id); }
bool Falls::settled(std::string_view id) const {
    const auto* fall = impl->find(id);
    return fall && fall->settled;
}
std::optional<vec3> Falls::hips(std::string_view id) const {
    const auto* fall = impl->find(id);
    return fall ? std::optional{fall->shown[fall->hips].origin} : std::nullopt;
}
// Em cima do quadril: onde a mão pousa.
std::optional<vec3> Falls::top(std::string_view id) const {
    const auto* fall = impl->find(id);
    if (!fall) return std::nullopt;
    const vec3 origin = fall->shown[fall->hips].origin;
    vec3 peak = origin;
    for (const Skin& s : fall->pelvis) {
        const vec3 p = fall->shown[s.joint] * s.at;
        if (glm::length(glm::vec2(p.x - origin.x, p.z - origin.z)) < .22f) peak.y = std::max(peak.y, p.y);
    }
    return peak;
}
std::optional<Falls::Pool> Falls::pool(std::string_view id) const {
    const auto* fall = impl->find(id);
    if (!fall) return std::nullopt;
    const vec3 origin = fall->shown[fall->hips].origin;
    float size = 0.f;
    for (const Skin& s : fall->pelvis) size = std::max(size, glm::length(fall->shown[s.joint] * s.at - origin));
    const float grown = fall->settled ? 1.f : std::min(1.f, std::floor(fall->time * 2.f) / 6.f);
    return Pool{origin, std::clamp(.9f * size, .06f, .7f) * grown};
}
std::span<const Pose> Falls::pose(std::string_view id) const {
    const auto* fall = impl->find(id);
    return fall ? std::span<const Pose>{fall->shown} : std::span<const Pose>{};
}

Json Falls::save(const OriginFrame& origin) const {
    Json out{{"resto", impl->remainder}, {"corpos", Json::array()}};
    for (const auto& fall : impl->falls) {
        Json parts = Json::array(), bones = Json::array(), lost = Json::array();
        for (const auto& part : fall.parts) {
            Json row = Json::array();
            append(row, part.pose, origin.toGlobal(LocalPoint{part.pose.origin}).value);
            append(row, part.before, origin.toGlobal(LocalPoint{part.before.origin}).value);
            for (const vec3 v : {part.linear, part.angular, part.anchor, part.opening})
                for (int i = 0; i < 3; ++i) row.push_back(v[i]);
            parts.push_back(std::move(row));
        }
        for (const auto& offset : fall.offsets) {
            Json row = Json::array();
            append(row, offset, glm::dvec3(offset.origin));
            bones.push_back(std::move(row));
        }
        for (size_t j = 0; j < fall.lost.size(); ++j) if (fall.lost[j]) lost.push_back(j);
        out["corpos"].push_back({{"id", fall.id}, {"modelo", fall.model}, {"lugar", array(origin.toGlobal(LocalPoint{fall.place}).value)},
                                 {"tempo", fall.time},
                                 {"quieto", fall.quiet}, {"assentado", fall.settled},
                                 {"perdidas", std::move(lost)}, {"cruzam", fall.crossings},
                                 {"partes", std::move(parts)}, {"ossos", std::move(bones)}});
    }
    return out;
}

void Falls::load(const Json& in, const std::function<const Rig*(std::string_view)>& rigs, const Room& room,
                 const View& view) {
    std::vector<Fall> read;
    double remainder = 0.;
    try {
        remainder = in.at("resto").get<double>();
        if (!(remainder >= 0. && remainder < fixedStep)) broken("tempo fora do passo");
        for (const auto& item : in.at("corpos")) {
            Fall fall;
            fall.id = item.at("id").get<std::string>();
            fall.model = item.at("modelo").get<std::string>();
            if (std::ranges::find(read, fall.id, &Fall::id) != read.end()) broken("corpo repetido, " + fall.id);
            const Rig* rig = rigs(fall.model);
            if (!rig) broken("o modelo de " + fall.id + " não existe");
            // Corpo de gente que não bate com o modelo recusa o save. Criatura cujo modelo mudou no editor é pulada:
            // cai de novo pela regra normal.
            const bool person = rig->roles[motion::Hips] != motion::None;
            const auto &parts = item.at("partes"), &bones = item.at("ossos");
            if (bones.size() != rig->parents.size()) {
                if (person) broken("o modelo de " + fall.id + " mudou");
                continue;
            }
            fall.lost.resize(bones.size());
            for (const auto& j : item.at("perdidas")) fall.lost.at(j.get<size_t>()) = 1;
            const auto pieces = plan(*rig, fall.lost);
            if (!articulated(*rig, fall.lost, pieces) || parts.size() != pieces.size()) {
                if (person) broken("o modelo de " + fall.id + " mudou");
                continue;
            }
            for (const auto& row : parts)
                fall.parts.push_back(
                    {posed(row, 0, &view.origin), posed(row, 7, &view.origin), vector(row, 14), vector(row, 17), vector(row, 20), vector(row, 23)});
            for (const auto& row : bones) fall.offsets.push_back(posed(row));
            fall.crossings = item.at("cruzam").get<std::vector<std::array<uint8_t, 2>>>();
            if (!std::ranges::all_of(fall.crossings, [&](auto p) { return p[0] < p[1] && p[1] < pieces.size(); }))
                broken("par de peças inexistente");
            fall.owner = owners(*rig, pieces);
            fall.hips = pieces.front().joint;
            fall.place = place(item.at("lugar"), 0, view.origin);
            fall.chest = chestOf(*rig, fall.lost);
            fall.pelvis = pelvisOf(*rig, fall.hips, fall.chest);
            fall.time = number(item.at("tempo"));
            fall.quiet = number(item.at("quieto"));
            fall.settled = item.at("assentado").get<bool>();
            fall.shown.resize(bones.size());
            if (!fall.settled) {
                const float fine = grain(*rig);
                build(fall, *rig, pieces, hulls(*rig, fall, pieces.size(), fine),
                      supportWorld(fall.place, pieces.size(), fine, room, view));
            }
            show(fall, fall.settled ? 1.f : float(remainder / fixedStep));
            read.push_back(std::move(fall));
        }
    } catch (const Json::exception& error) {
        broken(error.what());
    } catch (const std::out_of_range&) {
        broken("junta fora do rig");
    }
    impl->falls = std::move(read);
    impl->remainder = remainder;
    impl->frame = view.origin;
}
} // namespace venn::ragdoll
