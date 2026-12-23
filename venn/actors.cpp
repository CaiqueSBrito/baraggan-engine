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
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <vector>

namespace venn {
namespace {
using glm::mat3;
using glm::quat;
using glm::vec2;
using glm::vec3;
using glm::vec4;
constexpr uint32_t MaxBones = 255;
constexpr uint32_t MaxLayers = 128;
constexpr size_t MaxClips = 19;
constexpr uint8_t KindCharacter = 0;
constexpr uint8_t KindCreature = 1;
constexpr uint8_t KindPlayer = 2;
constexpr uint32_t TileBytes = 256 * 256 * 4;
constexpr size_t MaxPackageBytes = 512u * 1024u * 1024u;
constexpr float Tau = 2 * std::numbers::pi_v<float>;
constexpr float HalfPi = std::numbers::pi_v<float> * .5f;
constexpr vec3 Up{0, 1, 0}, Forward{0, 0, 1}, Right{1, 0, 0};

enum ResidentClip : uint32_t {
    RIdle, RWalk, RCarried, RClean, RDie, RDrink, REat, RFall, RFear, RLie, RLimp, RPain, RShock, RSit, RSleep,
    RStand, RTalk, RTurn, RWake, ResidentClipCount
};
enum BaneClip : uint32_t {
    BIdle, BWalk, BRun, BQuiet, BRetreat, BLeft, BRight, BRaise, BRecoil, BPump, BReload1, BReload2, BReload3,
    BReload4, BStrike, BCarry, BaneClipCount
};
static_assert(ResidentClipCount == 19 && BaneClipCount == 16);
static_assert(uint32_t(ResidentMotion::Wake) == ResidentClipCount &&
              uint32_t(BaneMotion::Carry) == BaneClipCount);

struct LayerInfo {
    uint8_t cutoff{};       // 0 = opaco (modelColor.a = roughness); >0 = recorte (modelColor.a = alpha)
    uint8_t shadowCutoff{}; // 0 = não projeta sombra cutout; >0 = limiar na sombra
    uint8_t roughness{};    // rugosidade constante usada quando cutoff > 0
    uint8_t flags{};        // reservado (0)
};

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
// Malhas de todos os corpos em repouso, na ordem em que deform.comp.slang as lê.
struct Rest {
    std::vector<MeshVertex> vertices; // `layer` leva também a expressão do vértice, a partir do bit 7.
    std::vector<Morph> morphs;
};
struct Lod {
    uint32_t source{}, count{}; // Vértices em Rest.
    std::vector<uint32_t> indices; // Agrupados por faixa: opacos | cutout c/ sombra | cutout s/ sombra.
    std::array<uint32_t, 3> bands{}; // Índices de cada faixa.
    std::vector<Bounds> reach; // O que cada junta move, com qualquer expressão; half negativo: nada.
};
struct Pose { vec3 origin; quat rotation; };
struct Transform { mat3 basis; vec3 origin; };
struct Bone { int32_t parent; Transform bind; };
struct Leg {
    uint32_t thigh{}, shin{}, foot{};
    std::array<vec3, 2> sole{};
    quat rest{1.f, 0.f, 0.f, 0.f};
    bool ik{};
    std::vector<uint32_t> footDescendants;
};
struct Clip {
    uint32_t frames{}, flags{};
    float duration{}, stride{};
    std::vector<Sample> samples;
    std::vector<std::array<float, 2>> contact;
    bool loops() const { return (flags & 1u) != 0; }
};
struct Model {
    uint8_t kind = KindCharacter;
    std::string id, name;
    float height = 1.7f, radius = 0.25f;
    std::array<Lod, 2> lods;
    float floor{};
    uint32_t joints{}, hips{}, spine{}, chest{}, head{};
    int supportArm = -1;
    std::vector<uint8_t> weaponMask; // Só no personagem jogável: a arma e o que se move nela.
    std::vector<Bone> bones;
    std::vector<uint32_t> order;
    std::array<Leg, 2> legs;
    std::vector<uint8_t> spineMask;
    std::vector<Clip> clips;
    std::array<float, MaxClips> clipTime{}, clipWeight{};
    float walkPhase{}, voicePhase{}, move{}, wound{}, talk{}, blink{}, blinkClock{};
    float upperWeight{}, upperTime{}, carryWeight{}, carryTime{};
    int upperClip = -1;
    int residentAction = -1;
    int lod = -1;
};

// As estruturas lidas em bloco têm o layout escalar de actors.py, não Vertex.
static_assert(std::endian::native == std::endian::little && std::numeric_limits<float>::is_iec559);
static_assert(sizeof(LayerInfo) == 4 && sizeof(MeshVertex) == 48 && sizeof(Morph) == 76 && sizeof(Sample) == 28);
static_assert(sizeof(std::array<float, 2>) == 8 && sizeof(vec3) == 12);

class Reader {
public:
    explicit Reader(const std::filesystem::path& path) : path(path), stream(path, std::ios::binary | std::ios::ate) {
        const std::streamoff end = static_cast<std::streamoff>(stream.tellg());
        require(end >= 0 && static_cast<size_t>(end) <= MaxPackageBytes, "tamanho inválido ou arquivo ausente");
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
    return n > 1e-12f ? v * (1.f / std::sqrt(n)) : fallback;
}
float scalar(float value) { return std::isfinite(value) ? std::clamp(value, 0.f, 1.f) : 0.f; }
float smooth(float low, float high, float value) {
    const float t = scalar((value - low) / (high - low));
    return t * t * (3.f - 2.f * t);
}
float wrap(float v) { return v - std::floor(v); }
float seconds(float value) { return std::isfinite(value) ? std::max(0.f, value) : 0.f; }
float motionOf(const Actor& actor) { return std::isfinite(actor.speed) ? std::max(0.f, actor.speed) : 0.f; }
float approach(float dt, float rate, bool snap) {
    return snap ? 1.f : -std::expm1(-std::max(0.f, dt) * rate);
}

// Piscar espontâneo determinístico por ator; cede lugar ao valor do jogo quando > 0.
float spontaneousBlink(float& clock, uint32_t seed, float dt) {
    clock = std::fmod(clock + dt, 1000.f);
    const uint32_t cycle = uint32_t(clock / 4.2f);
    uint32_t h = (cycle * 747796405u + (seed + 1u) * 2891336453u);
    h = ((h >> ((h >> 28u) + 4u)) ^ h) * 277803737u;
    h ^= h >> 22u;
    const float jitter = float(h & 0xFFFFu) / 65535.f; // 0..1
    const float phase = clock - float(cycle) * 4.2f;
    const float onset = 0.8f + jitter * 2.8f;
    constexpr float duration = 0.16f;
    if (phase >= onset && phase <= onset + duration) {
        const float u = (phase - onset) / duration;
        return std::sin(std::numbers::pi_v<float> * u);
    }
    return 0.f;
}

float moveToward(float value, float target, float step) {
    if (std::abs(target - value) <= step) return target;
    return value + std::copysign(step, target - value);
}

quat unpack(const Sample& k) { return {k.rotation.w, k.rotation.x, k.rotation.y, k.rotation.z}; }
quat blend(quat a, quat b, float w) {
    if (glm::dot(a, b) < 0.f) b = -b;
    return glm::normalize(a + (b - a) * w);
}
Pose blendPose(const Pose& a, const Pose& b, float w) {
    return {glm::mix(a.origin, b.origin, w), blend(a.rotation, b.rotation, w)};
}

// Agrupa os triângulos por faixa, sem mudar a ordem dentro de cada uma.
void partition(Lod& lod, std::span<const MeshVertex> vertices, std::span<const LayerInfo> layerInfo) {
    auto band = [&](size_t k) -> size_t {
        const auto& li = layerInfo[vertices[lod.indices[k]].layer];
        return li.cutoff == 0 ? 0 : li.shadowCutoff > 0 ? 1 : 2;
    };
    for (size_t k = 0; k < lod.indices.size(); k += 3) lod.bands[band(k)] += 3;
    std::array<size_t, 3> next{0, lod.bands[0], size_t(lod.bands[0]) + lod.bands[1]};
    std::vector<uint32_t> sorted(lod.indices.size());
    for (size_t k = 0; k < lod.indices.size(); k += 3) {
        auto& at = next[band(k)];
        std::copy_n(lod.indices.begin() + k, 3, sorted.begin() + at);
        at += 3;
    }
    lod.indices = std::move(sorted);
}

void readLod(Reader& input, Lod& lod, uint32_t joints, std::span<const LayerInfo> layerInfo, Rest& rest) {
    const auto [nv, ni, nm] = input.get<std::array<uint32_t, 3>>();
    input.require(nv > 0 && nv <= 260000 && ni >= 3 && ni <= 1500000 && ni % 3 == 0 && nm <= nv,
                  "contagens inválidas no LOD");
    std::vector<MeshVertex> vertices;
    std::vector<Morph> morphs;
    input.block(vertices, nv);
    input.block(lod.indices, ni);
    input.block(morphs, nm);
    for (const auto& v : vertices) {
        const float norm = lengthSquared(v.normal);
        input.require(finite(v.position) && finite(v.normal) && finite(v.uv) && norm > .5f && norm < 1.5f &&
                      v.layer < layerInfo.size() && v.occlusion >= 0.f && v.occlusion <= 1.f, "vértice incompatível");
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
    partition(lod, vertices, layerInfo);
    uint32_t previous = 0;
    for (const auto& morph : morphs) {
        input.require(morph.index < nv && (&morph == morphs.data() || morph.index > previous),
                      "ordem de morph inválida");
        previous = morph.index;
        for (const auto& value : morph.delta)
            input.require(finite(value.position) && finite(value.normal), "delta de morph inválido");
    }

    std::vector<std::array<vec3, 2>> limits(std::max(joints, 1u),
        {vec3{std::numeric_limits<float>::max()}, vec3{std::numeric_limits<float>::lowest()}});
    size_t next = 0;
    for (uint32_t i = 0; i < nv; ++i) {
        auto& v = vertices[i];
        if (!joints) v.joint = {}, v.weight = {255}; // Sem esqueleto, uma junta só gira o corpo.
        vec3 low = v.position, high = v.position;
        if (next < morphs.size() && morphs[next].index == i) {
            for (const auto& value : morphs[next].delta) {
                low += glm::min(value.position, vec3{0.f});
                high += glm::max(value.position, vec3{0.f});
            }
            v.layer |= uint32_t(rest.morphs.size() + ++next) * MaxLayers;
        }
        for (size_t k = 0; k < 4 && v.weight[k]; ++k) {
            auto& [from, to] = limits[v.joint[k]];
            from = glm::min(from, low);
            to = glm::max(to, high);
        }
    }
    for (const auto& [low, high] : limits)
        lod.reach.push_back(low.x <= high.x ? Bounds{(low + high) * .5f, (high - low) * .5f} : Bounds{{}, vec3{-1.f}});
    lod.source = uint32_t(rest.vertices.size());
    lod.count = nv;
    rest.vertices.insert(rest.vertices.end(), vertices.begin(), vertices.end());
    rest.morphs.insert(rest.morphs.end(), morphs.begin(), morphs.end());
}

void readClip(Reader& input, Clip& clip, uint32_t joints, bool residentWalk) {
    clip.frames = input.get<uint32_t>();
    clip.flags = input.get<uint32_t>();
    clip.duration = input.get<float>();
    clip.stride = input.get<float>();
    input.require(clip.frames >= 2 && clip.frames <= 100000 && (clip.flags & ~1u) == 0 &&
                  std::isfinite(clip.duration) && clip.duration > 0.f && clip.duration <= 3600.f &&
                  std::isfinite(clip.stride), "clipe de animação inválido");
    input.require(residentWalk ? clip.stride > .01f && clip.stride < 10.f : clip.stride == 0.f,
                  "passada de locomoção inválida");
    input.block(clip.samples, size_t(clip.frames) * joints);
    if (clip.stride > 0.f) input.block(clip.contact, clip.frames);
    for (const auto& sample : clip.samples) {
        const float norm = glm::dot(sample.rotation, sample.rotation);
        input.require(finite(sample.origin) && std::isfinite(norm) && std::abs(norm - 1.f) < .002f,
                      "quadro de animação inválido");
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
    input.require(model.hips < n && model.spine < n && model.chest < n && model.head < n,
                  "marcos do rig inválidos");
    for (auto& leg : model.legs) {
        leg.thigh = input.get<uint32_t>();
        leg.shin = input.get<uint32_t>();
        leg.foot = input.get<uint32_t>();
        leg.sole = input.get<std::array<vec3, 2>>();
        input.require(leg.thigh < n && leg.shin < n && leg.foot < n && leg.thigh != leg.shin &&
                      leg.shin != leg.foot && leg.thigh != leg.foot &&
                      finite(leg.sole[0]) && finite(leg.sole[1]), "referências do pé inválidas");
    }
    input.require(model.legs[0].thigh != model.legs[1].thigh, "cadeia de locomoção duplicada");
    model.bones.resize(n);
    for (uint32_t j = 0; j < n; ++j) {
        auto& bone = model.bones[j];
        bone.parent = input.get<int32_t>();
        for (int c = 0; c < 3; ++c) bone.bind.basis[c] = input.get<vec3>();
        bone.bind.origin = input.get<vec3>();
        input.require((bone.parent == -1 || (bone.parent >= 0 && bone.parent < int32_t(n))) &&
                      bone.parent != int32_t(j) && finite(bone.bind.origin), "hierarquia ou bind inválidos");
        for (int a = 0; a < 3; ++a) {
            input.require(finite(bone.bind.basis[a]), "inverse bind não finito");
            for (int b = a; b < 3; ++b)
                input.require(std::abs(glm::dot(bone.bind.basis[a], bone.bind.basis[b]) - float(a == b)) < .002f,
                              "inverse bind não rígido");
        }
        input.require(glm::determinant(bone.bind.basis) > 0.f, "inverse bind refletido");
    }
    std::vector<uint32_t> depth(n);
    for (uint32_t j = 0; j < n; ++j) {
        uint32_t d = 0;
        for (int32_t p = int32_t(j); p >= 0; p = model.bones[p].parent)
            input.require(++d <= n, "ciclo hierárquico no rig");
        depth[j] = d;
    }
    model.order.resize(n);
    for (uint32_t j = 0; j < n; ++j) model.order[j] = j;
    std::stable_sort(model.order.begin(), model.order.end(),
                     [&](uint32_t a, uint32_t b) { return depth[a] < depth[b]; });
    model.spineMask.assign(n, 0);
    for (uint32_t j = 0; j < n; ++j)
        for (int32_t p = int32_t(j); p >= 0; p = model.bones[p].parent)
            if (p == int32_t(model.spine)) { model.spineMask[j] = 1; break; }
    if (model.kind == KindPlayer) {
        // O empacotador acrescenta a telha como última junta, filha da arma.
        const int32_t weapon = model.bones[n - 1].parent;
        input.require(weapon >= 0 && model.spineMask[weapon], "arma fora do tronco do personagem");
        model.weaponMask.assign(n, 0);
        for (uint32_t j = 0; j < n; ++j)
            for (int32_t p = int32_t(j); p >= 0; p = model.bones[p].parent)
                if (p == weapon) { model.weaponMask[j] = 1; break; }
        // Caminho Unity Chest/ClavicleR/ShoulderR; no GLB nativo o lado direito
        // fica em +X (o glTFast espelha X) e os bindings são rígidos.
        auto bindX = [&](uint32_t j) {
            const auto& b = model.bones[j];
            return -(glm::transpose(b.bind.basis) * b.bind.origin).x;
        };
        int clavicle = -1;
        float clavicleX = -std::numeric_limits<float>::infinity();
        for (uint32_t j = 0; j < n; ++j)
            if (model.bones[j].parent == int32_t(model.chest) && bindX(j) > clavicleX) {
                clavicle = int32_t(j);
                clavicleX = bindX(j);
            }
        if (clavicle >= 0 && clavicleX > 0.f) {
            int shoulder = -1;
            float shoulderX = -std::numeric_limits<float>::infinity();
            for (uint32_t j = 0; j < n; ++j)
                if (model.bones[j].parent == clavicle && bindX(j) > shoulderX) {
                    shoulder = int32_t(j);
                    shoulderX = bindX(j);
                }
            if (shoulder >= 0 && shoulderX > clavicleX && model.spineMask[shoulder])
                model.supportArm = shoulder;
        }
    }
    for (size_t i = 0; i < model.legs.size(); ++i) {
        auto& leg = model.legs[i];
        bool ok = model.bones[leg.shin].parent == int32_t(leg.thigh) &&
                  model.bones[leg.foot].parent == int32_t(leg.shin);
        const auto& other = model.legs[1 - i];
        ok &= leg.thigh != other.thigh && leg.thigh != other.shin && leg.thigh != other.foot &&
              leg.shin != other.thigh && leg.shin != other.shin && leg.shin != other.foot &&
              leg.foot != other.thigh && leg.foot != other.shin && leg.foot != other.foot;
        if (ok)
            for (uint32_t j = 0; j < n; ++j) {
                const int32_t parent = model.bones[j].parent;
                if (parent == int32_t(leg.thigh) && j != leg.shin) ok = false;
                if (parent == int32_t(leg.shin) && j != leg.foot) ok = false;
            }
        // Só corrige pés cuja subárvore é exatamente coxa/canela/pé e
        // descendentes rígidos do pé; dedos acompanham o pé sem perder a
        // animação local e ossos intermediários seguem o clipe portado.
        leg.ik = ok;
        if (ok)
            for (uint32_t j = 0; j < n; ++j)
                for (int32_t p = model.bones[j].parent; p >= 0; p = model.bones[p].parent)
                    if (p == int32_t(leg.foot)) { leg.footDescendants.push_back(j); break; }
    }
    const uint32_t expected = model.kind == KindPlayer ? uint32_t(BaneClipCount) : uint32_t(ResidentClipCount);
    const uint32_t count = input.get<uint32_t>();
    input.require(count == expected, "quantidade de clipes incompatível");
    model.clips.resize(count);
    for (uint32_t c = 0; c < count; ++c)
        readClip(input, model.clips[c], n, model.kind == KindCharacter && c == RWalk);
}

struct Cursor { uint32_t frame; float amount; };
Cursor cursor(const Clip& clip, float time) {
    float t = std::isfinite(time) ? time : 0.f;
    if (clip.loops()) {
        t = std::fmod(t, clip.duration);
        if (t < 0.f) t += clip.duration;
    } else {
        t = std::clamp(t, 0.f, clip.duration);
    }
    const auto last = clip.frames - 1;
    const float f = t / clip.duration * float(last);
    const uint32_t frame = std::min(uint32_t(f), last - 1);
    return {frame, f - float(frame)};
}
Pose sample(const Clip& clip, Cursor c, uint32_t bone, uint32_t count) {
    const auto& a = clip.samples[c.frame * count + bone];
    const auto& b = clip.samples[(c.frame + 1) * count + bone];
    return {glm::mix(a.origin, b.origin, c.amount), blend(unpack(a), unpack(b), c.amount)};
}
void sampleLocal(const Model& model, const Clip& clip, float time, std::array<Pose, MaxBones>& local) {
    const Cursor c = cursor(clip, time);
    for (uint32_t j = 0; j < model.joints; ++j) local[j] = sample(clip, c, j, model.joints);
}
void composeWeighted(const Model& model, std::array<Pose, MaxBones>& local) {
    std::array<Cursor, MaxClips> cursors{};
    float total = 0.f;
    for (uint32_t c = 0; c < model.clips.size(); ++c)
        if (model.clipWeight[c] > 1e-4f) {
            cursors[c] = cursor(model.clips[c], model.clipTime[c]);
            total += model.clipWeight[c];
        }
    if (!(total > 0.f)) {
        sampleLocal(model, model.clips[0], 0.f, local);
        return;
    }
    for (uint32_t j = 0; j < model.joints; ++j) {
        vec3 position{0.f};
        quat rotation{1.f, 0.f, 0.f, 0.f};
        float accumulated = 0.f;
        for (uint32_t c = 0; c < model.clips.size(); ++c) {
            if (model.clipWeight[c] <= 1e-4f) continue;
            const float w = model.clipWeight[c] / total;
            const Pose p = sample(model.clips[c], cursors[c], j, model.joints);
            position += p.origin * w;
            rotation = accumulated == 0.f ? p.rotation : blend(rotation, p.rotation, w / (accumulated + w));
            accumulated += w;
        }
        local[j] = {position * (1.f / accumulated), glm::normalize(rotation)};
    }
}
void solveWorld(const Model& model, const std::array<Pose, MaxBones>& local,
                std::array<Pose, MaxBones>& world) {
    for (uint32_t j : model.order) {
        Pose p = local[j];
        if (const int parent = model.bones[j].parent; parent >= 0) {
            const auto& up = world[parent];
            p = {up.origin + up.rotation * p.origin, up.rotation * p.rotation};
        }
        world[j] = p;
    }
}
void cacheLegs(Model& model) {
    if (model.clips.empty() || model.joints == 0) return;
    std::array<Pose, MaxBones> local{}, world{};
    sampleLocal(model, model.clips[0], 0.f, local);
    solveWorld(model, local, world);
    for (auto& leg : model.legs) leg.rest = world[leg.foot].rotation;
}
void smoothWeights(Model& model, const std::array<float, MaxClips>& target, float dt, bool snap, float rate) {
    const float amount = approach(dt, rate, snap);
    for (uint32_t c = 0; c < model.clips.size(); ++c) {
        float value = model.clipWeight[c] + (target[c] - model.clipWeight[c]) * amount;
        if (std::abs(value - target[c]) < 1e-4f) value = target[c];
        model.clipWeight[c] = value;
    }
}

// Clipe imposto pelo estado do morador; -1 deixa a escolha para fala, ferimento e locomoção.
int stateClip(const GameState& state, int id) {
    if (state.carried == id) return RCarried;
    if (state.support[id] == 0) return RSit;
    if (state.support[id] > 0) return RSleep;
    if (!state.actors[id].alive) return RDie;
    if (state.physical[id] == Physical::Critical) return RFall;
    if (state.physical[id] == Physical::Stabilized) return RSleep;
    return -1;
}
void advanceResidentAuto(Model& model, const Actor& actor, uint32_t seed, bool critical, int imposed,
                         float dt, bool snap) {
    const float response = approach(dt, 11.f, snap);
    const float targetWound = std::max(scalar(actor.hurt), critical ? .68f : 0.f);
    const float speed = motionOf(actor);
    model.wound += (targetWound - model.wound) * response;
    model.talk += (scalar(actor.talk) - model.talk) * approach(dt, 19.f, snap);
    // A entrada do jogo prevalece; quando zerada, pisca espontaneamente.
    const float autoBlink = spontaneousBlink(model.blinkClock, seed, dt);
    model.blink = std::max(scalar(actor.blink), autoBlink);
    model.voicePhase = std::fmod(model.voicePhase + dt, 100.f);
    std::array<float, MaxClips> target{};
    int action = imposed;
    if (action < 0) {
        const bool hurt = model.wound > .12f || targetWound > .12f;
        if (speed > .025f) action = hurt ? int(RLimp) : -1;
        else if (model.talk > .08f) action = RTalk;
        else if (hurt) action = RPain;
    }
    if (action != model.residentAction) {
        // Sentar no banco, estados recém-carregados e quem já estava no chão começam na pose final.
        const int last = model.residentAction;
        const bool down = last == RFall || last == RDie || last == RCarried || last == RSit || last == RSleep;
        const bool settled = snap || action == RSit || (down && (action == RFall || action == RDie));
        if (action >= 0) model.clipTime[action] = settled ? model.clips[action].duration : 0.f;
        model.residentAction = action;
    }
    if (action >= 0) {
        target[action] = 1.f;
    } else {
        const float locomotion = smooth(.025f, .64f, speed);
        model.move += (locomotion - model.move) * response;
        target[RIdle] = 1.f - model.move;
        target[RWalk] = model.move;
    }
    // Misturar em pé com deitado ou carregado deformaria o corpo: o estado troca a pose de uma vez.
    smoothWeights(model, target, dt, snap || imposed >= 0, 17.f);
    for (uint32_t c = 0; c < model.clips.size(); ++c) {
        const bool active = model.clipWeight[c] > 1e-4f || target[c] > 1e-4f;
        if (!active) continue;
        auto& clip = model.clips[c];
        float& time = model.clipTime[c];
        if (c == RIdle) time += dt;
        else if (c == RWalk) time += dt * speed / clip.stride * clip.duration;
        else time += dt;
        if (clip.loops()) time = std::fmod(time, clip.duration);
        else time = std::clamp(time, 0.f, clip.duration);
        if (time < 0.f) time = 0.f;
    }
}
void advanceParasite(Model& model, const Actor& actor, float dt, bool snap) {
    const float speed = motionOf(actor);
    const float response = approach(dt, 11.f, snap);
    model.move = std::lerp(model.move, smooth(.025f, .64f, speed), response);
    model.wound = std::lerp(model.wound, scalar(actor.hurt), response);
    model.walkPhase = wrap(model.walkPhase + dt * speed / .30f);
}
void advanceBaneAuto(Model& model, const BanePose& pose, float dt, bool snap) {
    model.blink = spontaneousBlink(model.blinkClock, 99u, dt);
    const vec2 travel = finite(pose.travel) ? pose.travel : vec2{0.f};
    const float distance = glm::length(travel);
    const bool moving = distance > .001f;
    const uint32_t action = uint32_t(pose.action);
    const bool explicitAction = action > 0 && action <= uint32_t(BaneMotion::Carry);
    const bool gesture = explicitAction && action >= uint32_t(BaneMotion::Raise) &&
                         action <= uint32_t(BaneMotion::Reload4);
    const float aimTime = seconds(pose.aimTime);
    float upperTarget = 0.f;
    if (gesture) {
        model.upperClip = int(action - 1);
        model.upperTime = seconds(pose.seconds);
        upperTarget = 1.f;
    } else if (aimTime > 0.f) {
        model.upperClip = int(BRaise);
        model.upperTime = aimTime;
        upperTarget = 1.f;
    }
    model.upperWeight = snap ? upperTarget : moveToward(model.upperWeight, upperTarget, dt * 9.f);
    const bool carrying = pose.carrying || (explicitAction && action == uint32_t(BaneMotion::Carry));
    const float carryTarget = carrying ? 1.f : 0.f;
    const float previousCarry = model.carryWeight;
    model.carryWeight = snap ? carryTarget : moveToward(model.carryWeight, carryTarget, dt * 5.f);
    if (model.carryWeight <= 0.f) {
        model.carryWeight = 0.f;
        model.carryTime = 0.f;
    } else {
        if (previousCarry <= 0.f) model.carryTime = 0.f;
        model.carryTime += dt;
        const float duration = model.clips[BCarry].duration;
        model.carryTime = std::fmod(model.carryTime, duration);
        if (model.carryTime < 0.f) model.carryTime += duration;
    }
    uint32_t gait = BIdle;
    if (moving) {
        if (std::abs(travel.x) > std::abs(travel.y)) gait = travel.x < 0.f ? BLeft : BRight;
        else if (travel.y < 0.f) gait = BRetreat;
        else if (pose.cautious) gait = BQuiet;
        else if (pose.sprint && !carrying) gait = BRun;
        else gait = BWalk;
    }
    const float goal = moving ? 1.f : 0.f;
    if (snap) model.move = goal;
    else model.move += std::clamp(goal - model.move, -dt * 7.f, dt * 7.f);
    std::array<float, MaxClips> target{};
    if (gait == BIdle) target[BIdle] = 1.f;
    else {
        target[BIdle] = 1.f - model.move;
        target[gait] = model.move;
    }
    smoothWeights(model, target, dt, snap, 18.f);
    for (uint32_t c = 0; c < model.clips.size(); ++c) {
        const bool active = model.clipWeight[c] > 1e-4f || target[c] > 1e-4f;
        if (!active) continue;
        auto& clip = model.clips[c];
        float& time = model.clipTime[c];
        if (c == BIdle) {
            time += dt;
        } else if (moving) {
            const float cycle = c == BRun ? 2.78f : c == BQuiet ? 1.06f : c == BRetreat ? 1.29f : 1.48f;
            time += distance / cycle * clip.duration;
        }
        if (clip.loops()) time = std::fmod(time, clip.duration);
        else time = std::clamp(time, 0.f, clip.duration);
        if (time < 0.f) time = 0.f;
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
    const Pose original = foot;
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
    if (leg.footDescendants.empty()) return;
    const quat deltaRotation = contact * glm::conjugate(original.rotation);
    const vec3 deltaOrigin = foot.origin - deltaRotation * original.origin;
    for (uint32_t j : leg.footDescendants) {
        auto& child = world[j];
        child = {deltaRotation * child.origin + deltaOrigin, deltaRotation * child.rotation};
    }
}

Transform skinTransform(const Pose& world, const Transform& inverseBind, const mat3& actorRotation) {
    const mat3 basis = actorRotation * glm::mat3_cast(world.rotation);
    return {basis * inverseBind.basis, basis * inverseBind.origin + actorRotation * world.origin};
}

// Corpos do quadro, na ordem de desenho.
struct Crowd {
    std::vector<ActorBody> bodies;
    std::vector<glm::mat3x4> palette;
    uint32_t vertices{}, morphs{};

    void clear() {
        bodies.clear();
        palette.clear();
        vertices = 0;
    }
    void add(const Lod& mesh, vec3 expression, vec3 origin, std::span<const Transform> skin, float collapse = 1.f) {
        ActorBody body{{mesh.source, mesh.count, vertices, uint32_t(palette.size()), origin, collapse, expression, morphs},
                       mesh.bands};
        vec3 low{std::numeric_limits<float>::max()}, high{std::numeric_limits<float>::lowest()};
        for (size_t j = 0; j < skin.size(); ++j) {
            const auto& [basis, offset] = skin[j];
            palette.emplace_back(vec4{basis[0].x, basis[1].x, basis[2].x, offset.x},
                                 vec4{basis[0].y, basis[1].y, basis[2].y, offset.y},
                                 vec4{basis[0].z, basis[1].z, basis[2].z, offset.z});
            // Cada vértice é uma média das juntas que o movem: a união das caixas delas o contém.
            auto [center, half] = mesh.reach[j];
            if (half.x < 0.f) continue;
            center.y *= collapse;
            half.y *= collapse;
            center = basis * center + offset;
            half = glm::abs(basis[0]) * half.x + glm::abs(basis[1]) * half.y + glm::abs(basis[2]) * half.z;
            low = glm::min(low, center - half);
            high = glm::max(high, center + half);
        }
        body.bounds = {origin + (low + high) * .5f, (high - low) * .5f};
        bodies.push_back(body);
        vertices += mesh.count;
    }
};

void drawParasite(const Model& model, const Actor& actor, const Lod& mesh, Crowd& out) {
    const mat3 yaw = glm::mat3_cast(glm::angleAxis(std::isfinite(actor.yaw) ? actor.yaw : 0.f, Up));
    auto origin = finite(actor.feet) ? actor.feet : vec3{0.f};
    const float stroke = std::sin(Tau * model.walkPhase) * model.move;
    const float retraction = model.wound;
    const float reach = actor.alive ? std::max(0.f, stroke) * (1.f - retraction) : 0.f;
    const float pull = actor.alive ? std::lerp(std::max(0.f, -stroke), .94f, retraction) : .72f;
    const float height = actor.alive ? 1.f : .28f;
    origin.y -= model.floor * height;
    out.add(mesh, {reach, pull, 0.f}, origin, std::array{Transform{yaw, vec3{0.f}}}, height);
}

void drawResident(const Model& model, const Actor& actor, const Lod& mesh, Crowd& out,
                  uint32_t motion, float clipSeconds, bool explicitPose) {
    std::array<Pose, MaxBones> local{}, world{};
    std::array<Transform, MaxBones> transforms{};
    if (explicitPose) {
        sampleLocal(model, model.clips[motion - 1], clipSeconds, local); // Peso 1, sem locomoção nem IK.
    } else {
        composeWeighted(model, local);
    }
    bool applyIk = false;
    float walkMix = 0.f;
    if (!explicitPose) {
        float actionWeight = 0.f;
        for (uint32_t c = RCarried; c < model.clips.size(); ++c) actionWeight += model.clipWeight[c];
        const float locomotionWeight = model.clipWeight[RIdle] + model.clipWeight[RWalk];
        if (actionWeight < 1e-3f && locomotionWeight > 1e-5f) {
            applyIk = true;
            walkMix = model.clipWeight[RWalk] / locomotionWeight;
        }
    }
    solveWorld(model, local, world);
    // Sit e Sleep trazem só a pose, sem mover a pelve: o quadril desce até o apoio e, em Sleep, o corpo
    // deita de costas. Nos dois, `feet` é a superfície de contato.
    const bool asleep = model.clipWeight[RSleep] > .5f;
    if (!explicitPose && (asleep || model.clipWeight[RSit] > .5f)) {
        const quat turned = asleep ? glm::angleAxis(-glm::half_pi<float>(), Right) : quat(1.f, 0.f, 0.f, 0.f);
        const vec3 hips = world[model.hips].origin;
        const vec3 contact{0.f, model.floor + (hips.y - model.floor) * .12f, 0.f};
        for (uint32_t j = 0; j < model.joints; ++j)
            world[j] = {contact + turned * (world[j].origin - hips), turned * world[j].rotation};
    }
    if (applyIk) {
        const Cursor walk = cursor(model.clips[RWalk], model.clipTime[RWalk]);
        for (size_t i = 0; i < model.legs.size(); ++i) {
            const auto& leg = model.legs[i];
            if (!leg.ik) continue;
            const auto& contact = model.clips[RWalk].contact;
            const float planted = contact[walk.frame][i] +
                                  (contact[walk.frame + 1][i] - contact[walk.frame][i]) * walk.amount;
            plantFoot(leg, world, model.floor, glm::mix(1.f, planted, walkMix));
        }
    }
    const float yawAngle = std::isfinite(actor.yaw) ? actor.yaw : 0.f;
    const mat3 yaw = glm::mat3_cast(glm::angleAxis(yawAngle, Up));
    for (uint32_t j = 0; j < model.joints; ++j)
        transforms[j] = skinTransform(world[j], model.bones[j].bind, yaw);
    vec3 expression{};
    if (actor.alive) {
        // Envelope silábico suave guiado por talk, evitando boca travada aberta.
        const float t = model.voicePhase;
        const float env = std::clamp(0.5f + 0.35f * std::sin(t * 13.7f) +
                                     0.25f * std::sin(t * 21.3f + 1.3f), 0.f, 1.f);
        const float speech = model.talk * (0.25f + 0.75f * env);
        expression = {speech, std::max(model.blink, .28f * model.wound), model.wound};
    } else {
        expression = {0.f, .88f, 0.f};
    }
    auto origin = finite(actor.feet) ? actor.feet : vec3{0.f};
    origin.y -= model.floor;
    out.add(mesh, expression, origin, std::span{transforms}.first(model.joints));
}

void drawBane(const Model& model, const BanePose& bane, const Lod& mesh, Crowd& out,
              uint32_t action, bool explicitAction) {
    std::array<Pose, MaxBones> local{}, overlay{}, world{};
    std::array<Transform, MaxBones> transforms{};
    const bool fullbody = explicitAction && action >= uint32_t(BaneMotion::Idle) &&
                          action <= uint32_t(BaneMotion::Right);
    const bool strike = explicitAction && action == uint32_t(BaneMotion::Strike);
    if (fullbody) {
        sampleLocal(model, model.clips[action - 1], seconds(bane.seconds), local);
    } else {
        composeWeighted(model, local);
        if (strike) {
            const auto& clip = model.clips[BStrike];
            const float time = seconds(bane.seconds);
            sampleLocal(model, clip, time, overlay);
            const float hit = scalar((clip.duration - time) / .16f);
            for (uint32_t j = 0; j < model.joints; ++j)
                local[j] = blendPose(local[j], overlay[j], hit);
        }
    }
    if (model.upperWeight > 1e-4f && model.upperClip >= 0 &&
        size_t(model.upperClip) < model.clips.size()) {
        sampleLocal(model, model.clips[model.upperClip], model.upperTime, overlay);
        const float weight = scalar(model.upperWeight);
        for (uint32_t j = 0; j < model.joints; ++j)
            if (model.spineMask[j]) local[j] = blendPose(local[j], overlay[j], weight); // A arma desliza no tronco.
    }
    if (model.carryWeight > 1e-4f && model.supportArm >= 0 &&
        uint32_t(model.supportArm) < model.joints && BCarry < model.clips.size()) {
        const auto& clip = model.clips[BCarry];
        const auto arm = uint32_t(model.supportArm);
        const Pose pair = sample(clip, cursor(clip, model.carryTime), arm, model.joints);
        local[arm].rotation = blend(local[arm].rotation, pair.rotation, scalar(model.carryWeight));
    }
    solveWorld(model, local, world);
    const float aimTime = seconds(bane.aimTime);
    const float aimFactor = std::clamp(aimTime / .55f, 0.f, 1.f);
    const float pitch =
        aimTime > 0.f && std::isfinite(bane.pitch) ? std::clamp(bane.pitch, -HalfPi, HalfPi) * aimFactor : 0.f;
    if (pitch != 0.f) {
        // Pitch do chamador é positivo para cima (convenção nativa de view.forward), escalado
        // pelo fator de mira; rotação mundial em torno do lado direito, após as camadas:
        // em GLB nativo +X é a direita e -pitch sobe a frente +Z.
        const quat delta = glm::normalize(glm::angleAxis(-pitch, Right));
        const vec3 pivot = world[model.spine].origin;
        for (uint32_t j = 0; j < model.joints; ++j) {
            if (!model.spineMask[j]) continue;
            auto& p = world[j];
            p.origin = pivot + delta * (p.origin - pivot);
            p.rotation = glm::normalize(delta * p.rotation);
        }
    }
    const float yawAngle = std::isfinite(bane.yaw) ? bane.yaw : 0.f;
    const mat3 yaw = glm::mat3_cast(glm::angleAxis(yawAngle, Up));
    for (uint32_t j = 0; j < model.joints; ++j)
        // Sem a arma, a malha dela se recolhe a um ponto dentro do tronco e não gera fragmento nem sombra.
        transforms[j] = bane.armed || !model.weaponMask[j]
                            ? skinTransform(world[j], model.bones[j].bind, yaw)
                            : Transform{mat3{0.f}, yaw * world[model.chest].origin};
    auto origin = finite(bane.feet) ? bane.feet : vec3{0.f};
    origin.y -= model.floor;
    out.add(mesh, {0.f, model.blink, 0.f}, origin, std::span{transforms}.first(model.joints));
}
}

struct Actors::Data {
    std::vector<Model> models;
    std::vector<CharacterInfo> characterInfos;
    std::vector<size_t> characterModels;
    std::unordered_map<std::string, size_t> byId;
    std::unordered_map<std::string, size_t> charInfoById;
    std::optional<size_t> creatureModel;
    std::optional<size_t> playerModel;
    std::vector<std::byte> meshes;
    std::vector<uint32_t> indices;
    Crowd crowd;
    std::vector<const Lod*> posed, layout; // Malhas do quadro atual e as que geraram `indices`.
    std::vector<std::byte> tiles;
    uint32_t maxVertices{}, indexCount{};
    uint64_t indexRevision{};
    float idleTime{};

    void arrange();
};

// Os índices só mudam quando alguém aparece, some ou troca de LOD.
void Actors::Data::arrange() {
    if (posed == layout) return;
    layout = posed;
    ++indexRevision;
    uint32_t* out = indices.data();
    for (size_t band = 0; band < 3; ++band) {
        uint32_t base = 0;
        for (const auto* lod : layout) {
            const uint32_t* in = lod->indices.data();
            for (size_t b = 0; b < band; ++b) in += lod->bands[b];
            for (uint32_t k = 0; k < lod->bands[band]; ++k) out[k] = base + in[k];
            out += lod->bands[band];
            base += lod->count;
        }
    }
    indexCount = uint32_t(out - indices.data());
}

Actors::Actors(const std::filesystem::path& package) : data(std::make_unique<Data>()) {
    Reader input(package);
    const auto magic = input.get<std::array<char, 4>>();
    const auto [version, count, layers] = input.get<std::array<uint32_t, 3>>();
    input.require(magic == std::array{'V', 'A', 'C', 'T'} && version == 4 && count >= 1 &&
                  layers > 0 && layers <= MaxLayers, "cabeçalho ou versão incompatível (esperado VACT v4)");
    std::vector<LayerInfo> layerInfo;
    input.block(layerInfo, layers);
    Rest rest;
    data->models.resize(count);
    size_t maxI = 0;
    size_t charOffset = 0;
    auto readString = [&](std::string& out) {
        const uint16_t len = input.get<uint16_t>();
        out.resize(len);
        if (len) input.read(std::span{reinterpret_cast<std::byte*>(out.data()), len});
    };
    for (size_t i = 0; i < data->models.size(); ++i) {
        auto& model = data->models[i];
        model.kind = input.get<uint8_t>();
        input.require(model.kind <= KindPlayer, "tipo de modelo inválido");
        readString(model.id);
        readString(model.name);
        model.height = input.get<float>();
        model.radius = input.get<float>();
        input.require(!model.id.empty() && !model.name.empty() &&
                      std::isfinite(model.height) && model.height > 0.f &&
                      std::isfinite(model.radius) && model.radius > 0.f,
                      "metadados do modelo inválidos");
        input.require(data->byId.emplace(model.id, i).second, "identificador de modelo duplicado");
        model.joints = input.get<uint32_t>();
        model.floor = input.get<float>();
        input.require(std::isfinite(model.floor) &&
                      (model.kind == KindCreature ? model.joints == 0
                                                  : model.joints > 0 && model.joints <= MaxBones),
                      "rig do modelo incompatível");
        if (model.joints) readRig(input, model);
        for (auto& lod : model.lods) readLod(input, lod, model.joints, layerInfo, rest);
        const auto& near = model.lods[0];
        const auto& far = model.lods[1];
        input.require(far.count <= near.count && far.indices.size() <= near.indices.size(), "LOD maior que o próximo");
        data->maxVertices += near.count;
        maxI += near.indices.size();
        if (model.joints) cacheLegs(model);
        if (model.kind == KindCharacter) {
            data->charInfoById.emplace(model.id, data->characterInfos.size());
            data->characterInfos.push_back({model.id, model.name, model.height, model.radius});
            data->characterModels.push_back(i);
            if (!model.clips.empty())
                model.clipTime[RIdle] = .17f * float(charOffset) * model.clips[RIdle].duration;
            model.voicePhase = .23f * float(charOffset);
            model.blinkClock = .75f * float(charOffset);
            ++charOffset;
        } else if (model.kind == KindCreature) {
            data->creatureModel = i;
        } else if (model.kind == KindPlayer) {
            data->playerModel = i;
            model.blinkClock = .75f * float(i);
        }
    }
    const size_t textureBytes = size_t(2) * layers * TileBytes;
    input.require(input.remaining() == textureBytes, "bloco de texturas incompatível");
    input.block(data->tiles, textureBytes);
    data->indices.resize(maxI);

    // bulb.r = rugosidade, bulb.g = cutoff superfície, bulb.b = cutoff sombra, bulb.a = 0.
    std::array<uint32_t, MaxLayers> looks{};
    for (size_t i = 0; i < layerInfo.size(); ++i)
        looks[i] = uint32_t(layerInfo[i].roughness) | (uint32_t(layerInfo[i].cutoff) << 8u) |
                   (uint32_t(layerInfo[i].shadowCutoff) << 16u);
    auto append = [&](auto values) {
        const auto bytes = std::as_bytes(values);
        data->meshes.insert(data->meshes.end(), bytes.begin(), bytes.end());
    };
    data->meshes.reserve(sizeof(looks) + rest.vertices.size() * sizeof(MeshVertex) + rest.morphs.size() * sizeof(Morph));
    append(std::span{looks});
    append(std::span{rest.vertices});
    data->crowd.morphs = uint32_t(data->meshes.size() / sizeof(uint32_t));
    append(std::span{rest.morphs});
}

Actors::~Actors() = default;

void Actors::animate(const GameState& state, vec3 viewer, float dt, const BanePose& bane,
                     std::span<const ResidentPose> residents) {
    dt = std::isfinite(dt) ? std::max(0.f, dt) : 0.f;
    data->posed.clear();
    data->crowd.clear();
    auto slotOf = [&](size_t modelIndex) -> std::pair<bool, size_t> {
        const auto& model = data->models[modelIndex];
        if (model.kind == KindPlayer) return {true, 0};
        if (model.kind == KindCreature) return {false, size_t(Parasite)};
        // Só os quatro residentes ocupam slot de estado; extras do catálogo ficam sem slot e não são animados.
        for (size_t k = 0; k < std::min(data->characterModels.size(), size_t(Parasite)); ++k)
            if (data->characterModels[k] == modelIndex) return {false, k};
        return {false, size_t(-1)};
    };
    for (size_t i = 0; i < data->models.size(); ++i) {
        auto& model = data->models[i];
        const auto [isPlayer, slot] = slotOf(i);
        const bool isCreature = model.kind == KindCreature;
        if (!isPlayer && !isCreature && slot >= size_t(Parasite)) {
            model.lod = -1;
            continue;
        }
        const bool visible = isPlayer ? bane.visible : state.actors[slot].visible;
        const vec3 feet = isPlayer ? (finite(bane.feet) ? bane.feet : vec3{0.f})
                                   : (finite(state.actors[slot].feet) ? state.actors[slot].feet : vec3{0.f});
        if (!visible) {
            model.lod = -1;
            continue;
        }
        const float distance = lengthSquared(feet - viewer);
        const float split = isCreature ? 4.6f : 6.5f;
        const float threshold = split + (model.lod == 1 ? -.4f : .4f);
        const int lod = distance > threshold * threshold ? 1 : 0;
        const bool snap = model.lod < 0;
        const auto& geometry = model.lods[lod];
        if (isPlayer) {
            advanceBaneAuto(model, bane, dt, snap);
            model.lod = lod;
            const uint32_t action = uint32_t(bane.action);
            const bool explicitAction = action > 0 && action <= uint32_t(BaneMotion::Carry);
            drawBane(model, bane, geometry, data->crowd, action, explicitAction);
        } else if (isCreature) {
            const auto& actor = state.actors[slot];
            advanceParasite(model, actor, dt, snap);
            model.lod = lod;
            drawParasite(model, actor, geometry, data->crowd);
        } else {
            const auto& actor = state.actors[slot];
            advanceResidentAuto(model, actor, uint32_t(slot), slot == Daren && state.critical,
                                stateClip(state, int(slot)), dt, snap);
            model.lod = lod;
            const uint32_t motion = slot < residents.size() ? uint32_t(residents[slot].motion) : 0;
            const bool explicitPose = motion > 0 && motion <= uint32_t(ResidentMotion::Wake);
            drawResident(model, actor, geometry, data->crowd, motion,
                         explicitPose && slot < residents.size() ? seconds(residents[slot].seconds) : 0.f,
                         explicitPose);
        }
        data->posed.push_back(&geometry);
    }
    data->arrange();
}

float Actors::duration(BaneMotion motion) const {
    const auto clip = size_t(motion);
    if (!data->playerModel || !clip) return 0.f;
    const auto& clips = data->models[*data->playerModel].clips;
    return clip <= clips.size() ? clips[clip - 1].duration : 0.f;
}

void Actors::poseEditor(std::span<const EditorPose> poses, vec3 viewer, float dt, const BanePose& bane) {
    dt = std::isfinite(dt) ? std::max(0.f, dt) : 0.f;
    data->idleTime = std::fmod(data->idleTime + dt, 3600.f);
    Model* player = bane.visible && data->playerModel ? &data->models[*data->playerModel] : nullptr;
    const bool appeared = player && player->lod < 0;
    for (auto& model : data->models) model.lod = -1;

    struct Candidate {
        size_t modelIndex;
        vec3 feet;
        float yaw;
        ResidentMotion motion;
        float seconds;
        float talk;
        float dist2;
        int lod; // -1 = fora do orçamento
    };
    std::vector<Candidate> list;
    list.reserve(poses.size());
    for (const auto& pose : poses) {
        auto it = data->byId.find(pose.modelId);
        if (it == data->byId.end()) continue;
        const vec3 feet = finite(pose.feet) ? pose.feet : vec3{0.f};
        list.push_back({it->second, feet, std::isfinite(pose.yaw) ? pose.yaw : 0.f,
                        pose.motion, pose.seconds, pose.talk,
                        lengthSquared(feet - viewer), -1});
    }
    std::ranges::sort(list, [](const Candidate& a, const Candidate& b) { return a.dist2 < b.dist2; });

    const size_t maxV = data->maxVertices;
    const size_t maxI = data->indices.size();
    // O jogador fica sempre junto da câmera: LOD0 reservado antes dos demais.
    size_t usedV = player ? player->lods[0].count : 0;
    size_t usedI = player ? player->lods[0].indices.size() : 0;
    auto fits = [&](size_t v, size_t idx) { return v <= maxV && idx <= maxI; };
    // Passada 1: garante o máximo de instâncias próximas em LOD1 dentro do buffer GPU fixo.
    for (auto& c : list) {
        const auto& far = data->models[c.modelIndex].lods[1];
        if (fits(usedV + far.count, usedI + far.indices.size())) {
            c.lod = 1;
            usedV += far.count;
            usedI += far.indices.size();
        }
    }
    // Passada 2: promove para LOD0 da mais próxima à mais distante enquanto houver folga.
    constexpr float lod0Dist2 = 6.5f * 6.5f;
    for (auto& c : list) {
        if (c.lod != 1 || c.dist2 > lod0Dist2) continue;
        const auto& model = data->models[c.modelIndex];
        const size_t dv = model.lods[0].count - model.lods[1].count;
        const size_t di = model.lods[0].indices.size() - model.lods[1].indices.size();
        if (fits(usedV + dv, usedI + di)) {
            c.lod = 0;
            usedV += dv;
            usedI += di;
        }
    }

    data->posed.clear();
    data->crowd.clear();
    for (const auto& c : list) {
        if (c.lod < 0) continue;
        auto& model = data->models[c.modelIndex];
        const auto& mesh = model.lods[c.lod];
        if (model.joints && !model.clips.empty()) {
            Actor actor{};
            actor.feet = c.feet;
            actor.yaw = c.yaw;
            actor.visible = true;
            actor.alive = true;
            model.talk = std::clamp(c.talk, 0.f, 1.f);
            model.voicePhase = data->idleTime * 9.f;
            const bool posed = c.motion > ResidentMotion::Auto && c.motion <= ResidentMotion::Wake;
            const uint32_t motion = posed ? uint32_t(c.motion) : uint32_t(ResidentMotion::Idle);
            drawResident(model, actor, mesh, data->crowd, motion,
                         posed ? std::max(0.f, c.seconds) : data->idleTime, true);
        } else {
            const mat3 yaw = glm::mat3_cast(glm::angleAxis(c.yaw, Up));
            vec3 origin = c.feet;
            origin.y -= model.floor;
            data->crowd.add(mesh, vec3{0.f}, origin, std::array{Transform{yaw, vec3{0.f}}});
        }
        data->posed.push_back(&mesh);
    }
    if (player) {
        const auto& mesh = player->lods[0];
        const uint32_t action = uint32_t(bane.action);
        advanceBaneAuto(*player, bane, dt, appeared);
        player->lod = 0;
        drawBane(*player, bane, mesh, data->crowd, action, action > 0 && action <= uint32_t(BaneMotion::Carry));
        data->posed.push_back(&mesh);
    }
    data->arrange();
}

std::optional<ResidentMotion> residentMotion(std::string_view name) {
#define VENN_POSE(label, motion) if (name == label) return ResidentMotion::motion;
#include "poses.inc"
#undef VENN_POSE
    return std::nullopt;
}

std::span<const CharacterInfo> Actors::characters() const { return data->characterInfos; }
const CharacterInfo* Actors::findCharacter(std::string_view id) const {
    auto it = data->charInfoById.find(std::string(id));
    return it == data->charInfoById.end() ? nullptr : &data->characterInfos[it->second];
}

std::span<const std::byte> Actors::meshes() const { return data->meshes; }
std::span<const ActorBody> Actors::bodies() const { return data->crowd.bodies; }
std::span<const glm::mat3x4> Actors::palette() const { return data->crowd.palette; }
std::span<const uint32_t> Actors::indices() const { return std::span{data->indices}.first(data->indexCount); }
uint64_t Actors::indexRevision() const { return data->indexRevision; }
std::span<const std::byte> Actors::textures() const { return data->tiles; }
uint32_t Actors::maxVertices() const { return data->maxVertices; }
uint32_t Actors::maxIndices() const { return uint32_t(data->indices.size()); }
}
