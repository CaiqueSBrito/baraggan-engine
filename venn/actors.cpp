#include "actors.hpp"
#include "occurrence.hpp"

#include <glm/geometric.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/matrix.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <fstream>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace venn {
namespace {
using glm::mat3;
using glm::quat;
using glm::vec2;
using glm::vec3;
using glm::vec4;
constexpr uint32_t MaxBones = 32;
constexpr uint32_t TileBytes = 256 * 256 * 4;
constexpr float Tau = 2 * std::numbers::pi_v<float>;
constexpr vec3 Up{0, 1, 0}, Forward{0, 0, 1}, Right{1, 0, 0};

struct MeshVertex {
    vec3 position, normal;
    vec2 uv;
    uint32_t layer;
    float occlusion;
    std::array<uint8_t, 4> joint, weight;
};
struct Delta { vec3 position, normal; };
struct Morph {
    uint32_t index;
    std::array<Delta, 3> delta;
};
struct Sample { vec3 origin; vec4 rotation; }; // Quaternion xyzw do GLB.
struct Lod {
    std::vector<MeshVertex> vertices;
    std::vector<uint32_t> indices;
    std::vector<Morph> morphs;
};
struct Pose { vec3 origin; quat rotation; };
struct Transform { mat3 basis; vec3 origin; };
struct Bone { int32_t parent; Transform bind; };
struct Leg {
    uint32_t thigh, shin, foot;
    std::array<vec3, 2> sole;
    quat rest;
};
struct Clip {
    uint32_t frames;
    float duration, stride;
    std::vector<Sample> samples;
    std::vector<std::array<float, 2>> contact;
};
struct Model {
    std::array<Lod, 2> lods;
    float floor{}, deadFloor{};
    uint32_t joints{}, hips{}, spine{}, chest{}, head{};
    std::array<Bone, MaxBones> bones;
    std::array<Leg, 2> legs;
    Clip idle, walk;
    std::array<Transform, MaxBones> dead;
    float idlePhase{}, walkPhase{}, voicePhase{}, move{}, wound{}, talk{}, blink{};
    int lod = -1;
};

// As estruturas lidas em bloco têm o layout escalar de actors.py, não Vertex.
static_assert(std::endian::native == std::endian::little && std::numeric_limits<float>::is_iec559);
static_assert(sizeof(MeshVertex) == 48 && sizeof(Morph) == 76 && sizeof(Sample) == 28);
static_assert(sizeof(std::array<float, 2>) == 8 && sizeof(vec3) == 12);

class Reader {
public:
    explicit Reader(const std::filesystem::path& path) : path(path), stream(path, std::ios::binary | std::ios::ate) {
        const auto end = stream.tellg();
        require(end >= 0 && end <= 128 * 1024 * 1024, "tamanho inválido ou arquivo ausente");
        left = static_cast<size_t>(end);
        stream.seekg(0);
    }
    void require(bool valid, std::string_view why) const {
        if (!valid) throw std::runtime_error("Pacote de elenco " + path.string() + ": " + std::string(why));
    }
    template<class T, size_t Extent> void read(std::span<T, Extent> out) {
        static_assert(std::is_trivially_copyable_v<T>);
        const size_t bytes = out.size_bytes();
        require(bytes <= left, "arquivo truncado");
        if (bytes) {
            require(bool(stream.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(bytes))),
                    "falha de leitura");
            left -= bytes;
        }
    }
    template<class T> T get() {
        T value;
        read(std::span{&value, 1});
        return value;
    }
    template<class T> void block(std::vector<T>& out, size_t count) {
        require(count <= left / sizeof(T), "bloco fora do arquivo");
        out.resize(count);
        read(std::span{out});
    }
    size_t remaining() const { return left; }

private:
    const std::filesystem::path& path;
    std::ifstream stream;
    size_t left{};
};

bool finite(vec2 v) { return std::isfinite(v.x) && std::isfinite(v.y); }
bool finite(vec3 v) { return finite(vec2(v)) && std::isfinite(v.z); }
float lengthSquared(vec3 v) { return glm::dot(v, v); }
vec3 unit(vec3 v, vec3 fallback) {
    const float n = lengthSquared(v);
    return n > 1e-12f ? v * glm::inversesqrt(n) : fallback;
}
float scalar(float value) { return std::clamp(value, 0.f, 1.f); }
float smooth(float low, float high, float value) {
    const float t = scalar((value - low) / (high - low));
    return t * t * (3.f - 2.f * t);
}
float wrap(float v) { return v - std::floor(v); }

quat unpack(const Sample& k) { return {k.rotation.w, k.rotation.x, k.rotation.y, k.rotation.z}; }
quat blend(quat a, quat b, float w) {
    if (glm::dot(a, b) < 0.f) b = -b;
    return glm::normalize(a + (b - a) * w);
}

void readLod(Reader& input, Lod& lod, uint32_t joints, uint32_t layers) {
    const auto [nv, ni, nm] = input.get<std::array<uint32_t, 3>>();
    input.require(nv > 0 && nv <= 200000 && ni >= 3 && ni <= 1500000 && ni % 3 == 0 && nm > 0 && nm <= nv,
                  "contagens inválidas no LOD");
    input.block(lod.vertices, nv);
    input.block(lod.indices, ni);
    input.block(lod.morphs, nm);
    for (const auto& v : lod.vertices) {
        const float norm = lengthSquared(v.normal);
        input.require(finite(v.position) && finite(v.normal) && finite(v.uv) && norm > .5f && norm < 1.5f &&
                      v.layer < layers && v.occlusion >= 0.f && v.occlusion <= 1.f, "vértice incompatível");
        unsigned weight = 0;
        bool padded = false;
        for (size_t k = 0; k < 4; ++k) {
            input.require(!v.weight[k] || (!padded && v.joint[k] < joints), "influência de pele inválida");
            padded |= !v.weight[k];
            weight += v.weight[k];
        }
        input.require(weight == (joints ? 255u : 0u), "pesos fora da faixa normalizada");
    }
    for (uint32_t i : lod.indices) input.require(i < nv, "índice fora da malha");
    uint32_t previous = 0;
    for (const auto& morph : lod.morphs) {
        input.require(morph.index < nv && (&morph == lod.morphs.data() || morph.index > previous), "ordem de morph inválida");
        previous = morph.index;
        for (const auto& value : morph.delta)
            input.require(finite(value.position) && finite(value.normal), "delta de morph inválido");
    }
}

void readClip(Reader& input, Clip& clip, uint32_t joints, bool walk) {
    const auto frames = clip.frames = input.get<uint32_t>();
    clip.duration = input.get<float>();
    clip.stride = input.get<float>();
    input.require(frames >= 2 && frames <= 1000 && clip.duration > 0.f && clip.duration <= 60.f &&
                  (walk ? clip.stride > .1f && clip.stride < 4.f : clip.stride == 0.f), "ciclo de animação inválido");
    input.block(clip.samples, size_t(frames) * joints);
    if (walk) input.block(clip.contact, frames);
    for (const auto& sample : clip.samples) {
        const float norm = glm::dot(sample.rotation, sample.rotation);
        input.require(finite(sample.origin) && std::abs(norm - 1.f) < .002f, "quadro de animação inválido");
    }
    for (const auto& contact : clip.contact)
        for (float weight : contact) input.require(weight >= 0.f && weight <= 1.f, "peso de apoio inválido");
}

void readRig(Reader& input, Model& model) {
    const uint32_t n = model.joints;
    model.hips = input.get<uint32_t>();
    model.spine = input.get<uint32_t>();
    model.chest = input.get<uint32_t>();
    model.head = input.get<uint32_t>();
    input.require(model.hips == 0 && model.spine < n && model.chest < n && model.head < n, "marcos do rig inválidos");
    for (auto& leg : model.legs) {
        leg.thigh = input.get<uint32_t>();
        leg.shin = input.get<uint32_t>();
        leg.foot = input.get<uint32_t>();
        leg.sole = input.get<std::array<vec3, 2>>();
        input.require(leg.thigh < n && leg.shin < n && leg.foot < n && finite(leg.sole[0]) && finite(leg.sole[1]),
                      "referências do pé inválidas");
    }
    for (uint32_t j = 0; j < n; ++j) {
        auto& bone = model.bones[j];
        bone.parent = input.get<int32_t>();
        for (int c = 0; c < 3; ++c) bone.bind.basis[c] = input.get<vec3>();
        bone.bind.origin = input.get<vec3>();
        input.require((j == 0 ? bone.parent == -1 : bone.parent >= 0 && bone.parent < int32_t(j)) &&
                      finite(bone.bind.origin), "hierarquia ou bind inválidos");
        for (int a = 0; a < 3; ++a)
            for (int b = a; b < 3; ++b)
                input.require(std::abs(glm::dot(bone.bind.basis[a], bone.bind.basis[b]) - float(a == b)) < .002f,
                              "inverse bind não rígido");
        input.require(glm::determinant(bone.bind.basis) > 0.f, "inverse bind refletido");
    }
    auto parent = [&](uint32_t j) { return model.bones[j].parent; };
    input.require(parent(model.spine) == int32_t(model.hips) && parent(model.chest) == int32_t(model.spine) &&
                  parent(model.head) == int32_t(model.chest), "cadeia axial incompatível");
    for (const auto& leg : model.legs) {
        input.require(parent(leg.thigh) == int32_t(model.hips) && parent(leg.shin) == int32_t(leg.thigh) &&
                      parent(leg.foot) == int32_t(leg.shin), "cadeia coxa/canela/pé incompatível");
        for (uint32_t j = 0; j < n; ++j)
            input.require((parent(j) != int32_t(leg.thigh) || j == leg.shin) &&
                          (parent(j) != int32_t(leg.shin) || j == leg.foot) && parent(j) != int32_t(leg.foot),
                          "filhos fora da cadeia de IK");
    }
    input.require(model.legs[0].thigh != model.legs[1].thigh, "cadeia de IK duplicada");
    readClip(input, model.idle, n, false);
    readClip(input, model.walk, n, true);
}

struct Cursor { uint32_t frame; float amount; };
Cursor cursor(const Clip& clip, float phase) {
    const auto last = clip.frames - 1;
    const float f = phase * float(last);
    const uint32_t frame = std::min(uint32_t(f), last - 1);
    return {frame, f - float(frame)};
}
Pose sample(const Clip& clip, Cursor c, uint32_t bone, uint32_t count) {
    const auto& a = clip.samples[c.frame * count + bone];
    const auto& b = clip.samples[(c.frame + 1) * count + bone];
    return {glm::mix(a.origin, b.origin, c.amount), blend(unpack(a), unpack(b), c.amount)};
}

void pose(const Model& model, std::span<Pose> world, Cursor idle, Cursor walk,
          float wound, float voice, float slack = 0.f) {
    for (uint32_t j = 0; j < model.joints; ++j) {
        auto p = sample(model.idle, idle, j, model.joints);
        if (model.move > 0.f) {
            const auto w = sample(model.walk, walk, j, model.joints);
            p.origin = glm::mix(p.origin, w.origin, model.move);
            p.rotation = blend(p.rotation, w.rotation, model.move);
        }
        if (const int parent = model.bones[j].parent; parent >= 0) {
            const auto& up = world[parent];
            p = {up.origin + up.rotation * p.origin, up.rotation * p.rotation};
        }
        if (j == model.hips) p.origin.y -= .065f * wound;
        else if (j == model.spine && (wound || slack))
            p.rotation = glm::angleAxis(.30f * wound + .08f * slack, Right) * p.rotation;
        else if (j == model.chest && (wound || slack))
            p.rotation = glm::angleAxis(-.14f * wound + .12f * slack, Forward) * p.rotation;
        else if (j == model.head && (wound || slack || voice))
            p.rotation = glm::angleAxis(.16f * wound + .19f * slack - .025f * voice, Right) * p.rotation;
        world[j] = p;
    }
}

quat turn(vec3 from, vec3 to) {
    from = unit(from, Forward);
    to = unit(to, Forward);
    const float dot = glm::dot(from, to);
    if (dot < -.9999f)
        return {0.f, unit(glm::cross(from, std::abs(from.y) < .9f ? Up : Right), Forward)};
    return glm::normalize(quat(1.f + dot, glm::cross(from, to)));
}

void plantFoot(const Leg& leg, std::span<Pose> world, float floor, float plant) {
    auto& thigh = world[leg.thigh];
    auto& shin = world[leg.shin];
    auto& foot = world[leg.foot];
    const quat contact = blend(foot.rotation, leg.rest, plant);
    const float bottom = foot.origin.y + std::min((contact * leg.sole[0]).y, (contact * leg.sole[1]).y);
    const float offset = floor - bottom;
    // Só há o plano definido por Actor::feet. Em balanço, a ponta não o atravessa.
    const float lift = offset > 0.f ? offset : offset * plant;
    if (std::abs(lift) > 1e-5f) {
        const vec3 upper = shin.origin - thigh.origin, lower = foot.origin - shin.origin;
        const float a = glm::length(upper), b = glm::length(lower);
        const vec3 target = foot.origin + vec3(0, lift, 0) - thigh.origin;
        const vec3 away = unit(target, -Up);
        const float distance = std::clamp(glm::length(target), std::abs(a - b) + 1e-5f, a + b - 1e-5f);
        const float along = (distance * distance + a * a - b * b) / (2.f * distance);
        const float bend = std::sqrt(std::max(0.f, a * a - along * along));
        const vec3 pole = unit(upper - glm::dot(upper, away) * away,
                               unit(Forward - glm::dot(Forward, away) * away, Right));
        const vec3 knee = along * away + bend * pole, ankle = distance * away;
        const quat upperCorrection = turn(upper, knee);
        thigh.rotation = upperCorrection * thigh.rotation;
        shin.origin = thigh.origin + knee;
        shin.rotation = turn(upperCorrection * lower, ankle - knee) * upperCorrection * shin.rotation;
        foot.origin = thigh.origin + ankle;
    }
    foot.rotation = contact;
}

Transform skinTransform(const Pose& world, const Transform& inverseBind, const mat3& actorRotation) {
    const mat3 basis = actorRotation * glm::mat3_cast(world.rotation);
    return {basis * inverseBind.basis, basis * inverseBind.origin + actorRotation * world.origin};
}

vec3 skinnedPoint(const MeshVertex& v, vec3 p, std::span<const Transform> skin) {
    if (v.weight[0] == 255) {
        const auto& bone = skin[v.joint[0]];
        return bone.basis * p + bone.origin;
    }
    vec3 result{0.f};
    for (size_t k = 0; k < 4 && v.weight[k]; ++k) {
        const auto& bone = skin[v.joint[k]];
        result += (bone.basis * p + bone.origin) * float(v.weight[k]);
    }
    return result * (1.f / 255.f);
}

void cachePoses(Model& model) {
    std::array<Pose, MaxBones> world;
    pose(model, world, {}, {}, 0.f, 0.f);
    for (auto& leg : model.legs) leg.rest = world[leg.foot].rotation;
    pose(model, world, {}, {}, .20f, 0.f, 1.f);
    // Decúbito fixo: os ossos continuam na pose de repouso do ativo, com
    // tronco e cabeça relaxados. A superfície de apoio vem da malha vestida.
    const mat3 laid = glm::mat3_cast(glm::angleAxis(-1.53f, Right) * glm::angleAxis(.18f, Forward));
    for (uint32_t j = 0; j < model.joints; ++j)
        model.dead[j] = skinTransform(world[j], model.bones[j].bind, laid);
    model.deadFloor = std::numeric_limits<float>::infinity();
    for (const auto& v : model.lods[0].vertices)
        model.deadFloor = std::min(model.deadFloor, skinnedPoint(v, v.position, model.dead).y);
}

void advance(Model& model, const Actor& actor, bool critical, float dt) {
    const float motion = std::max(0.f, actor.speed);
    const bool start = model.lod < 0;
    const float response = start ? 1.f : -std::expm1(-dt * 11.f);
    model.move = std::lerp(model.move, smooth(.025f, .64f, motion), response);
    model.wound = std::lerp(model.wound, std::max(scalar(actor.hurt), critical ? .68f : 0.f), response);
    if (!model.joints) {
        model.walkPhase = wrap(model.walkPhase + dt * motion / .30f);
        return;
    }
    model.idlePhase = wrap(model.idlePhase + dt / model.idle.duration);
    model.walkPhase = wrap(model.walkPhase + dt * motion / model.walk.stride);
    model.voicePhase = wrap(model.voicePhase + dt * 4.7f);
    model.talk = std::lerp(model.talk, scalar(actor.talk), start ? 1.f : -std::expm1(-dt * 19.f));
    // A entrada já é a curva de piscar da ocorrência: não atenua o pico.
    model.blink = scalar(actor.blink);
}

void deformMesh(const Lod& mesh, std::span<Vertex> output, const std::array<float, 3>& expression,
                vec3 origin, std::span<const Transform> skin, const mat3& yaw, float collapse) {
    size_t next = 0;
    const bool morphing = expression[0] != 0.f || expression[1] != 0.f || expression[2] != 0.f;
    for (size_t i = 0; i < mesh.vertices.size(); ++i) {
        const auto& v = mesh.vertices[i];
        auto p = v.position, n = v.normal;
        if (morphing && next < mesh.morphs.size() && mesh.morphs[next].index == i) {
            const auto& morph = mesh.morphs[next++];
            for (size_t j = 0; j < expression.size(); ++j) {
                p += morph.delta[j].position * expression[j];
                n += morph.delta[j].normal * expression[j];
            }
        }
        if (skin.empty()) {
            p.y *= collapse;
            n.y /= collapse;
            p = yaw * p;
            n = yaw * n;
        } else if (v.weight[0] == 255) {
            const auto& bone = skin[v.joint[0]];
            p = bone.basis * p + bone.origin;
            n = bone.basis * n;
        } else {
            vec3 point{0.f}, normal{0.f};
            for (size_t k = 0; k < 4 && v.weight[k]; ++k) {
                const auto& bone = skin[v.joint[k]];
                const float w = float(v.weight[k]);
                point += (bone.basis * p + bone.origin) * w;
                normal += (bone.basis * n) * w;
            }
            p = point * (1.f / 255.f);
            n = normal; // O fator comum cancela na normalização.
        }
        // A iluminação indireta vem do volume no renderer; os alfas da
        // iluminação estática não são material, transparência nem emissão.
        output[i] = {origin + p, unit(n, Up), v.uv, float(v.layer), v.occlusion, 1.f, 0, 0, 0, 0};
    }
}

void drawPose(const Model& model, const Actor& actor, const Lod& mesh, std::span<Vertex> out) {
    const mat3 yaw = glm::mat3_cast(glm::angleAxis(actor.yaw, Up));
    auto origin = actor.feet;
    if (!model.joints) {
        const float stroke = std::sin(Tau * model.walkPhase) * model.move;
        const float retraction = model.wound;
        const float reach = actor.alive ? std::max(0.f, stroke) * (1.f - retraction) : 0.f;
        const float pull = actor.alive ? std::lerp(std::max(0.f, -stroke), .94f, retraction) : .72f;
        const float height = actor.alive ? 1.f : .28f;
        origin.y -= model.floor * height;
        deformMesh(mesh, out, {reach, pull, 0.f}, origin, {}, yaw, height);
        return;
    }
    std::array<Transform, MaxBones> transforms;
    std::array<float, 3> expression;
    if (actor.alive) {
        // Envelope silábico guiado por talk, não reconhecimento de fonemas.
        const float syllable = .5f + .5f * std::sin(Tau * model.voicePhase);
        const float speech = model.talk * (.12f + .88f * syllable * syllable);
        expression = {speech, std::max(model.blink, .28f * model.wound), model.wound};
        std::array<Pose, MaxBones> world;
        const Cursor idle = cursor(model.idle, model.idlePhase);
        const Cursor walk = cursor(model.walk, model.walkPhase);
        pose(model, world, idle, walk, model.wound, speech);
        for (size_t i = 0; i < model.legs.size(); ++i) {
            const float plant = model.move > 0.f ? std::lerp(1.f, std::lerp(model.walk.contact[walk.frame][i],
                                model.walk.contact[walk.frame + 1][i], walk.amount), model.move) : 1.f;
            plantFoot(model.legs[i], world, model.floor, plant);
        }
        for (uint32_t j = 0; j < model.joints; ++j)
            transforms[j] = skinTransform(world[j], model.bones[j].bind, yaw);
        origin.y -= model.floor;
    } else {
        expression = {0.f, .88f, 0.f};
        for (uint32_t j = 0; j < model.joints; ++j) {
            const auto& dead = model.dead[j];
            transforms[j] = {yaw * dead.basis, yaw * dead.origin};
        }
        origin.y -= model.deadFloor;
    }
    deformMesh(mesh, out, expression, origin, std::span{transforms}.first(model.joints), yaw, 1.f);
}
}

struct Actors::Data {
    std::array<Model, ActorCount> models;
    std::vector<Vertex> vertices;
    std::vector<uint32_t> indices;
    std::vector<std::byte> tiles;
    uint32_t vertexCount{}, indexCount{};
};

Actors::Actors(const std::filesystem::path& package) : data(std::make_unique<Data>()) {
    Reader input(package);
    const auto magic = input.get<std::array<char, 4>>();
    const auto [version, count, layers] = input.get<std::array<uint32_t, 3>>();
    input.require(magic == std::array{'V', 'A', 'C', 'T'} && version == 1 && count == ActorCount &&
                  layers > 0 && layers <= 64, "cabeçalho ou versão incompatível");
    size_t maxV = 0, maxI = 0;
    for (size_t i = 0; i < data->models.size(); ++i) {
        auto& model = data->models[i];
        model.joints = input.get<uint32_t>();
        model.floor = input.get<float>();
        input.require(std::isfinite(model.floor) && (i == Parasite ? model.joints == 0 :
                      model.joints >= 10 && model.joints <= MaxBones), "rig do residente incompatível");
        if (model.joints) readRig(input, model);
        for (auto& lod : model.lods) readLod(input, lod, model.joints, layers);
        const auto& near = model.lods[0];
        const auto& far = model.lods[1];
        input.require(far.vertices.size() <= near.vertices.size() && far.indices.size() < near.indices.size(), "LOD não reduzido");
        maxV += near.vertices.size();
        maxI += near.indices.size();
        if (model.joints) cachePoses(model);
        model.idlePhase = .17f * float(i);
        model.voicePhase = .23f * float(i);
    }
    const size_t textureBytes = size_t(2) * layers * TileBytes;
    input.require(input.remaining() == textureBytes, "bloco de texturas incompatível");
    input.block(data->tiles, textureBytes);
    data->vertices.resize(maxV);
    data->indices.resize(maxI);
}

Actors::~Actors() = default;

void Actors::animate(const GameState& state, vec3 viewer, float dt) {
    dt = std::max(0.f, dt);
    bool layoutChanged = false;
    uint32_t nv = 0;
    for (size_t i = 0; i < data->models.size(); ++i) {
        auto& model = data->models[i];
        const auto& actor = state.actors[i];
        if (!actor.visible) {
            layoutChanged |= model.lod >= 0;
            model.lod = -1;
            continue;
        }
        const float distance = lengthSquared(actor.feet - viewer);
        const float split = i == Parasite ? 4.6f : 6.5f;
        const float threshold = split + (model.lod == 1 ? -.4f : .4f);
        const int lod = distance > threshold * threshold ? 1 : 0;
        layoutChanged |= model.lod != lod;
        if (actor.alive) advance(model, actor, i == Daren && state.critical, dt);
        model.lod = lod;
        const auto& geometry = model.lods[lod];
        drawPose(model, actor, geometry, std::span{data->vertices}.subspan(nv, geometry.vertices.size()));
        nv += uint32_t(geometry.vertices.size());
    }
    data->vertexCount = nv;
    // O layout só muda quando alguém aparece, some ou troca de LOD.
    if (layoutChanged) {
        uint32_t base = 0, next = 0;
        for (const auto& model : data->models) {
            if (model.lod < 0) continue;
            const auto& lod = model.lods[model.lod];
            for (uint32_t index : lod.indices) data->indices[next++] = base + index;
            base += uint32_t(lod.vertices.size());
        }
        data->indexCount = next;
    }
}

std::span<const Vertex> Actors::vertices() const { return std::span{data->vertices}.first(data->vertexCount); }
std::span<const uint32_t> Actors::indices() const { return std::span{data->indices}.first(data->indexCount); }
std::span<const std::byte> Actors::textures() const { return data->tiles; }
uint32_t Actors::maxVertices() const { return uint32_t(data->vertices.size()); }
uint32_t Actors::maxIndices() const { return uint32_t(data->indices.size()); }
}
