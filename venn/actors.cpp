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
#include <utility>
#include <vector>

namespace venn {
namespace {
using glm::mat3;
using glm::quat;
using glm::vec2;
using glm::vec3;
using glm::vec4;
constexpr uint32_t MaxBones = 255;
constexpr uint32_t MaxChannels = MaxBones + 2; // Depois das juntas, a pegada de cada mão na arma.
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
constexpr float Settle = .3f; // Segundos para uma troca de pose se completar.
constexpr float Leap = 1.5f;  // Acima disto o corpo foi posto em outro lugar, e não se moveu até lá.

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
using Skeleton = std::array<Pose, MaxChannels>;
struct Transform { mat3 basis; vec3 origin; };
struct Bone { int32_t parent; Transform bind; };
// Coxa, canela e pé, ou braço, antebraço e mão.
struct Limb {
    std::array<uint32_t, 3> joints{};
    std::array<std::vector<uint32_t>, 3> moves; // Cada junta e tudo o que ela leva junto.
};
struct Leg {
    Limb limb;
    std::array<vec3, 2> sole{};
    quat rest{1.f, 0.f, 0.f, 0.f};
};
struct Clip {
    uint32_t frames{}, flags{};
    float duration{}, stride{};
    std::vector<Sample> samples;
    std::vector<std::array<float, 2>> contact; // Quanto cada pé se apoia em cada quadro.
    float lead{}; // Parcela do ciclo em que o primeiro pé está no meio do apoio.
    bool loops() const { return (flags & 1u) != 0; }
};
// O que um corpo em cena leva de um quadro para o outro.
struct Motion {
    std::array<float, MaxClips> clipTime{}, clipWeight{};
    float walkPhase{}, voicePhase{}, move{}, wound{}, talk{}, blink{}, blinkClock{};
    float upperWeight{}, upperTime{}, carryWeight{}, carryTime{}, armed{}, posed{};
    int upperClip = -1, action = -1;
    // Troca de fonte da pose: o que separava a última pose exibida da nova se desfaz em `span` segundos.
    int source = -1;
    bool changed{};
    float left{}, span = Settle;
    std::vector<Pose> shown, gap;
    vec3 feet{}, feetGap{};
    float yaw{}, yawGap{};
    // Apoio dos pés: altura do piso sob cada um, descida do quadril e quanto a correção vale.
    std::array<float, 2> tread{};
    float sink{}, footing{};
    bool seen{};
};
struct Model {
    uint8_t kind = KindCharacter;
    std::string id, name;
    float height = 1.7f, radius = 0.25f;
    std::array<Lod, 2> lods;
    float floor{};
    uint32_t joints{}, channels{}, hips{}, spine{}, chest{}, head{};
    // Só no personagem jogável: a arma, o que se move nela e os braços, o de apoio primeiro.
    uint32_t weapon{};
    std::vector<uint8_t> weaponMask;
    std::array<Limb, 2> arms;
    std::vector<Bone> bones;
    std::vector<uint32_t> order;
    std::array<Leg, 2> legs;
    std::vector<uint8_t> spineMask;
    std::vector<Clip> clips;
    Motion motion;
    int lod{};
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

void readClip(Reader& input, Clip& clip, uint32_t joints, bool gait) {
    clip.frames = input.get<uint32_t>();
    clip.flags = input.get<uint32_t>();
    clip.duration = input.get<float>();
    clip.stride = input.get<float>();
    input.require(clip.frames >= 2 && clip.frames <= 100000 && (clip.flags & ~1u) == 0 &&
                  std::isfinite(clip.duration) && clip.duration > 0.f && clip.duration <= 3600.f &&
                  std::isfinite(clip.stride), "clipe de animação inválido");
    input.require(gait ? clip.stride > .01f && clip.stride < 10.f : clip.stride == 0.f,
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

Limb limbOf(const std::vector<Bone>& bones, std::array<uint32_t, 3> joints) {
    Limb limb{joints, {}};
    for (uint32_t j = 0; j < bones.size(); ++j)
        for (size_t part = 0; part < joints.size(); ++part)
            for (int32_t p = int32_t(j); p >= 0; p = bones[p].parent)
                if (p == int32_t(joints[part])) { limb.moves[part].push_back(j); break; }
    return limb;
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
        leg.limb.joints = input.get<std::array<uint32_t, 3>>();
        leg.sole = input.get<std::array<vec3, 2>>();
        input.require(std::ranges::all_of(leg.limb.joints, [&](uint32_t j) { return j < n; }) &&
                      finite(leg.sole[0]) && finite(leg.sole[1]), "referências do pé inválidas");
    }
    input.require(model.legs[0].limb.joints[0] != model.legs[1].limb.joints[0], "cadeia de locomoção duplicada");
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
    model.channels = model.kind == KindPlayer ? n + uint32_t(model.arms.size()) : n;
    model.spineMask.assign(model.channels, 1); // A pegada segue as camadas do tronco.
    std::fill_n(model.spineMask.begin(), n, uint8_t(0));
    for (uint32_t j = 0; j < n; ++j)
        for (int32_t p = int32_t(j); p >= 0; p = model.bones[p].parent)
            if (p == int32_t(model.spine)) { model.spineMask[j] = 1; break; }
    if (model.kind == KindPlayer) {
        // O empacotador acrescenta a telha como última junta, filha da arma.
        const int32_t weapon = model.bones[n - 1].parent;
        input.require(weapon >= 0 && model.spineMask[weapon], "arma fora do tronco do personagem");
        model.weapon = uint32_t(weapon);
        model.weaponMask.assign(n, 0);
        for (uint32_t j = 0; j < n; ++j)
            for (int32_t p = int32_t(j); p >= 0; p = model.bones[p].parent)
                if (p == weapon) { model.weaponMask[j] = 1; break; }
        // Clavícula, braço, antebraço e mão. No GLB nativo o lado direito fica em +X
        // (o glTFast espelha X), e é a mão direita que apoia a arma.
        auto bindX = [&](uint32_t j) {
            const auto& b = model.bones[j];
            return -(glm::transpose(b.bind.basis) * b.bind.origin).x;
        };
        std::vector<uint32_t> load(n);
        for (auto j = model.order.rbegin(); j != model.order.rend(); ++j)
            if (const int32_t p = model.bones[*j].parent; p >= 0) load[p] += load[*j] + 1;
        for (size_t i = 0; i < model.arms.size(); ++i) {
            const float side = i ? -1.f : 1.f;
            auto next = [&](int32_t parent, auto rank) {
                int32_t best = -1;
                for (uint32_t j = 0; j < n; ++j)
                    if (model.bones[j].parent == parent && (best < 0 || rank(j) > rank(uint32_t(best)))) best = int32_t(j);
                input.require(best >= 0 && bindX(uint32_t(best)) * side > 0.f, "braço do personagem incompleto");
                return best;
            };
            auto outward = [&](uint32_t j) { return bindX(j) * side; };
            auto heaviest = [&](uint32_t j) { return load[j]; }; // As juntas de torção não levam nada.
            const int32_t clavicle = next(int32_t(model.chest), outward), upper = next(clavicle, outward);
            const int32_t lower = next(upper, heaviest), hand = next(lower, heaviest);
            model.arms[i] = limbOf(model.bones, {uint32_t(upper), uint32_t(lower), uint32_t(hand)});
        }
    }
    for (auto& leg : model.legs) {
        const auto [thigh, shin, foot] = leg.limb.joints;
        input.require(model.bones[shin].parent == int32_t(thigh) && model.bones[foot].parent == int32_t(shin),
                      "coxa, canela e pé fora de sequência");
        leg.limb = limbOf(model.bones, leg.limb.joints);
    }
    const uint32_t expected = model.kind == KindPlayer ? uint32_t(BaneClipCount) : uint32_t(ResidentClipCount);
    const uint32_t count = input.get<uint32_t>();
    input.require(count == expected, "quantidade de clipes incompatível");
    model.clips.resize(count);
    for (uint32_t c = 0; c < count; ++c)
        readClip(input, model.clips[c], n, model.kind == KindPlayer ? c >= BWalk && c <= BRight : c == RWalk);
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
void sampleLocal(const Model& model, const Clip& clip, float time, Skeleton& local) {
    const Cursor c = cursor(clip, time);
    for (uint32_t j = 0; j < model.channels; ++j) local[j] = sample(clip, c, j, model.channels);
}
void composeWeighted(const Model& model, const Motion& m, Skeleton& local) {
    std::array<Cursor, MaxClips> cursors{};
    float total = 0.f;
    for (uint32_t c = 0; c < model.clips.size(); ++c)
        if (m.clipWeight[c] > 1e-4f) {
            cursors[c] = cursor(model.clips[c], m.clipTime[c]);
            total += m.clipWeight[c];
        }
    if (!(total > 0.f)) {
        sampleLocal(model, model.clips[0], 0.f, local);
        return;
    }
    for (uint32_t j = 0; j < model.channels; ++j) {
        vec3 position{0.f};
        quat rotation{1.f, 0.f, 0.f, 0.f};
        float accumulated = 0.f;
        for (uint32_t c = 0; c < model.clips.size(); ++c) {
            if (m.clipWeight[c] <= 1e-4f) continue;
            const float w = m.clipWeight[c] / total;
            const Pose p = sample(model.clips[c], cursors[c], j, model.channels);
            position += p.origin * w;
            rotation = accumulated == 0.f ? p.rotation : blend(rotation, p.rotation, w / (accumulated + w));
            accumulated += w;
        }
        local[j] = {position * (1.f / accumulated), glm::normalize(rotation)};
    }
}
void solveWorld(const Model& model, const Skeleton& local, Skeleton& world) {
    for (uint32_t j : model.order) {
        Pose p = local[j];
        if (const int parent = model.bones[j].parent; parent >= 0) {
            const auto& up = world[parent];
            p = {up.origin + up.rotation * p.origin, up.rotation * p.rotation};
        }
        world[j] = p;
    }
}
float bottom(const Leg& leg, const Pose& foot) {
    return foot.origin.y + std::min((foot.rotation * leg.sole[0]).y, (foot.rotation * leg.sole[1]).y);
}
// O que só se sabe com o corpo montado: a pegada das mãos na arma e o apoio dos pés em cada quadro.
void prepare(Model& model) {
    Skeleton local{}, world{};
    for (auto& clip : model.clips) {
        const auto source = std::exchange(clip.samples, {});
        clip.samples.reserve(size_t(clip.frames) * model.channels);
        const bool derive = clip.contact.empty();
        for (uint32_t f = 0; f < clip.frames; ++f) {
            const auto frame = std::span{source}.subspan(size_t(f) * model.joints, model.joints);
            for (uint32_t j = 0; j < model.joints; ++j) local[j] = {frame[j].origin, unpack(frame[j])};
            solveWorld(model, local, world);
            if (&clip == model.clips.data() && f == 0)
                for (auto& leg : model.legs) leg.rest = world[leg.limb.joints[2]].rotation;
            clip.samples.insert(clip.samples.end(), frame.begin(), frame.end());
            for (uint32_t i = 0; i < model.channels - model.joints; ++i) {
                const Pose& weapon = world[model.weapon];
                const Pose& hand = world[model.arms[i].joints[2]];
                const quat inverse = glm::conjugate(weapon.rotation), grip = glm::normalize(inverse * hand.rotation);
                clip.samples.push_back({inverse * (hand.origin - weapon.origin), {grip.x, grip.y, grip.z, grip.w}});
            }
            if (!derive) continue;
            // Sem passada, apoia-se o pé mais baixo e o que estiver quase à altura dele.
            std::array<float, 2> height{};
            for (size_t i = 0; i < height.size(); ++i)
                height[i] = bottom(model.legs[i], world[model.legs[i].limb.joints[2]]);
            const float lowest = std::min(height[0], height[1]);
            clip.contact.push_back({1.f - smooth(.03f, .1f, height[0] - lowest),
                                    1.f - smooth(.03f, .1f, height[1] - lowest)});
        }
        if (derive) continue;
        vec2 cycle{};
        for (uint32_t f = 0; f + 1 < clip.frames; ++f) {
            const float angle = Tau * float(f) / float(clip.frames - 1);
            cycle += (clip.contact[f][0] - clip.contact[f][1]) * vec2{std::cos(angle), std::sin(angle)};
        }
        clip.lead = wrap(std::atan2(cycle.y, cycle.x) / Tau);
    }
}
void smoothWeights(const Model& model, Motion& m, const std::array<float, MaxClips>& target, float dt, bool snap,
                   float rate) {
    const float amount = approach(dt, rate, snap);
    for (uint32_t c = 0; c < model.clips.size(); ++c) {
        float value = m.clipWeight[c] + (target[c] - m.clipWeight[c]) * amount;
        if (std::abs(value - target[c]) < 1e-4f) value = target[c];
        m.clipWeight[c] = value;
    }
}
// Quanto o pé `leg` se apoia na mistura atual.
float planted(const Model& model, const Motion& m, size_t leg) {
    float sum = 0.f, total = 0.f;
    for (uint32_t c = 0; c < model.clips.size(); ++c) {
        if (m.clipWeight[c] <= 1e-4f) continue;
        const auto& clip = model.clips[c];
        const Cursor at = cursor(clip, m.clipTime[c]);
        sum += m.clipWeight[c] * std::lerp(clip.contact[at.frame][leg], clip.contact[at.frame + 1][leg], at.amount);
        total += m.clipWeight[c];
    }
    return total > 0.f ? sum / total : 1.f;
}
// Em pé, quem sustenta o corpo é o chão; nas demais, um assento, a cama ou outra pessoa.
bool standing(int clip) {
    switch (clip) {
    case RCarried: case RDie: case RFall: case RLie: case RSit: case RSleep: case RStand: case RTurn: case RWake:
        return false;
    default:
        return true;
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
// O que um morador faz neste quadro.
struct Cue {
    Actor actor;
    int imposed = -1;     // Clipe posto por quem chama; -1 deixa a escolha para fala, ferimento e locomoção.
    float seconds = -1.f; // Instante do clipe imposto; negativo corre sozinho.
    float distance{};     // Metros andados desde o último quadro.
    bool seat{};          // Sentado, `feet` é o assento, e não o chão diante dele.
};
// O corpo surge pronto quando entra em cena ou é posto em outro lugar.
bool appears(const Motion& m, vec3 feet) { return !m.seen || lengthSquared(feet - m.feet) > Leap * Leap; }

// Os andares seguem a distância percorrida, todos no mesmo ponto do ciclo; os demais clipes, o relógio.
void advanceClips(const Model& model, Motion& m, float dt, float distance) {
    float stride = 0.f, total = 0.f;
    for (uint32_t c = 0; c < model.clips.size(); ++c) {
        if (m.clipWeight[c] <= 1e-4f || !(model.clips[c].stride > 0.f)) continue;
        stride += m.clipWeight[c] * model.clips[c].stride;
        total += m.clipWeight[c];
    }
    if (total > 0.f) m.walkPhase = wrap(m.walkPhase + distance * total / stride);
    for (uint32_t c = 0; c < model.clips.size(); ++c) {
        const auto& clip = model.clips[c];
        float& time = m.clipTime[c];
        if (clip.stride > 0.f) time = wrap(m.walkPhase + clip.lead) * clip.duration;
        else if (m.clipWeight[c] <= 1e-4f) continue;
        else if (clip.loops()) time = std::fmod(time + dt, clip.duration);
        else time = std::min(time + dt, clip.duration);
    }
}
void advanceResident(const Model& model, Motion& m, const Cue& cue, uint32_t seed, float dt, bool snap) {
    const Actor& actor = cue.actor;
    const float response = approach(dt, 11.f, snap);
    const float targetWound = scalar(actor.hurt);
    const float speed = motionOf(actor);
    m.wound += (targetWound - m.wound) * response;
    m.talk += (scalar(actor.talk) - m.talk) * approach(dt, 19.f, snap);
    // A entrada do jogo prevalece; quando zerada, pisca espontaneamente.
    const float autoBlink = spontaneousBlink(m.blinkClock, seed, dt);
    m.blink = std::max(scalar(actor.blink), autoBlink);
    m.voicePhase = std::fmod(m.voicePhase + dt, 100.f);
    m.changed = cue.imposed != m.source || (cue.seconds >= 0.f && cue.seconds + .02f < m.posed);
    if (m.changed) m.span = standing(cue.imposed) && standing(m.source) ? Settle : 2.f * Settle;
    m.source = cue.imposed;
    m.posed = cue.seconds;
    std::array<float, MaxClips> target{};
    int action = cue.imposed;
    if (action < 0) {
        const bool hurt = m.wound > .12f || targetWound > .12f;
        if (speed > .025f) action = hurt ? int(RLimp) : -1;
        else if (m.talk > .08f) action = RTalk;
        else if (hurt) action = RPain;
    }
    if (action != m.action) {
        // Sentar no banco, estados recém-carregados e quem já estava no chão começam na pose final.
        const bool down = m.action == RFall || m.action == RDie || m.action == RCarried || m.action == RSit ||
                          m.action == RSleep;
        const bool settled = snap || action == RSit || (down && (action == RFall || action == RDie));
        if (action >= 0) m.clipTime[action] = settled ? model.clips[action].duration : 0.f;
        m.action = action;
    }
    if (action >= 0) {
        target[action] = 1.f;
    } else {
        const float locomotion = smooth(.025f, .64f, speed);
        m.move += (locomotion - m.move) * response;
        target[RIdle] = 1.f - m.move;
        target[RWalk] = m.move;
    }
    // Misturar em pé com deitado ou carregado deformaria o corpo: o estado troca a pose de uma vez, e
    // settle() leva o corpo de uma à outra.
    smoothWeights(model, m, target, dt, snap || m.changed || cue.imposed >= 0, 17.f);
    advanceClips(model, m, dt, cue.distance);
    if (action >= 0 && cue.seconds >= 0.f) m.clipTime[action] = cue.seconds; // cursor() limita ao clipe.
}
void advanceParasite(Motion& m, const Actor& actor, float dt, bool snap) {
    const float speed = motionOf(actor);
    const float response = approach(dt, 11.f, snap);
    m.move = std::lerp(m.move, smooth(.025f, .64f, speed), response);
    m.wound = std::lerp(m.wound, scalar(actor.hurt), response);
    m.walkPhase = wrap(m.walkPhase + dt * speed / .30f);
}
void advanceBane(const Model& model, Motion& m, const BanePose& pose, float dt, bool snap) {
    m.blink = spontaneousBlink(m.blinkClock, 99u, dt);
    const vec2 travel = finite(pose.travel) ? pose.travel : vec2{0.f};
    const float distance = glm::length(travel);
    const bool moving = distance > .001f;
    const bool gesture = pose.action >= BaneMotion::Raise && pose.action <= BaneMotion::Reload4;
    const float aimTime = seconds(pose.aimTime);
    m.changed = false;
    if (gesture || aimTime > 0.f) {
        const int clip = gesture ? int(pose.action) - 1 : int(BRaise);
        const float time = gesture ? seconds(pose.seconds) : aimTime;
        m.changed = clip != m.upperClip || (gesture && time + .02f < m.upperTime);
        m.span = .5f * Settle; // O recuo do tiro precisa aparecer.
        m.upperClip = clip;
        m.upperTime = time;
        m.upperWeight = snap ? 1.f : moveToward(m.upperWeight, 1.f, dt * 9.f);
    } else {
        m.upperWeight = snap ? 0.f : moveToward(m.upperWeight, 0.f, dt * 9.f);
    }
    if (m.carryWeight <= 0.f) m.carryTime = 0.f;
    m.carryTime = std::fmod(m.carryTime + dt, model.clips[BCarry].duration);
    m.carryWeight = snap ? float(pose.carrying) : moveToward(m.carryWeight, float(pose.carrying), dt * 5.f);
    m.armed = snap ? float(pose.armed) : moveToward(m.armed, float(pose.armed), dt * 6.f);
    uint32_t gait = BIdle;
    if (moving) {
        if (std::abs(travel.x) > std::abs(travel.y)) gait = travel.x < 0.f ? BLeft : BRight;
        else if (travel.y < 0.f) gait = BRetreat;
        else if (pose.cautious) gait = BQuiet;
        else if (pose.sprint && !pose.carrying) gait = BRun;
        else gait = BWalk;
    }
    m.move = snap ? float(moving) : moveToward(m.move, float(moving), dt * 7.f);
    std::array<float, MaxClips> target{};
    target[BIdle] = 1.f - m.move;
    target[gait] += m.move;
    smoothWeights(model, m, target, dt, snap, 8.f);
    advanceClips(model, m, dt, distance);
}

// Leva a pose exibida até a nova fonte sem salto. `feet` e `yaw` entram com o lugar do corpo e saem com o exibido.
void settle(Motion& m, std::span<Pose> local, vec3& feet, float& yaw, float dt, bool snap) {
    if (snap) {
        m.left = 0.f;
    } else if (m.changed) {
        m.gap.resize(local.size());
        for (size_t j = 0; j < local.size(); ++j)
            m.gap[j] = {m.shown[j].origin - local[j].origin, m.shown[j].rotation * glm::conjugate(local[j].rotation)};
        m.feetGap = m.feet - feet;
        m.yawGap = std::remainder(m.yaw - yaw, Tau);
        m.left = m.span;
    }
    if (m.left > 0.f) {
        m.left = std::max(0.f, m.left - dt);
        const float w = smooth(0.f, m.span, m.left);
        for (size_t j = 0; j < local.size(); ++j)
            local[j] = {local[j].origin + m.gap[j].origin * w,
                        blend(quat{1.f, 0.f, 0.f, 0.f}, m.gap[j].rotation, w) * local[j].rotation};
        feet += m.feetGap * w;
        yaw += m.yawGap * w;
    }
    m.shown.assign(local.begin(), local.end());
    m.feet = feet;
    m.yaw = yaw;
    m.seen = true;
}
quat turn(vec3 from, vec3 to) {
    from = unit(from, Forward);
    to = unit(to, Forward);
    const float dot = glm::dot(from, to);
    if (dot < -.9999f)
        return {0.f, unit(glm::cross(from, std::abs(from.y) < .9f ? Up : Right), Forward)};
    return glm::normalize(quat(1.f + dot, glm::cross(from, to)));
}

// Leva a ponta do membro ao alvo. A junta do meio fica do lado em que já estava, nunca oposto a `fold`:
// com o membro esticado, um nada de diferença a jogaria de um lado para o outro.
void reach(const Limb& limb, std::span<Pose> world, const Pose& target, vec3 fold) {
    const auto [top, middle, tip] = limb.joints;
    auto swing = [&](size_t part, vec3 pivot, quat delta, vec3 place) {
        for (uint32_t j : limb.moves[part])
            world[j] = {place + delta * (world[j].origin - pivot), glm::normalize(delta * world[j].rotation)};
    };
    const vec3 root = world[top].origin;
    const vec3 upper = world[middle].origin - root;
    const float a = glm::length(upper), b = glm::length(world[tip].origin - world[middle].origin);
    const vec3 away = unit(target.origin - root, -Up);
    const float distance = std::clamp(glm::length(target.origin - root), std::abs(a - b) + 1e-5f, a + b - 1e-5f);
    const float along = (distance * distance + a * a - b * b) / (2.f * distance);
    const float bend = std::sqrt(std::max(0.f, a * a - along * along));
    const vec3 side = fold - glm::dot(fold, away) * away;
    vec3 out = (upper - glm::dot(upper, away) * away) / a;
    if (const float against = glm::dot(out, side); against < 0.f) out -= against / lengthSquared(side) * side;
    const vec3 pole = unit(out + .1f * side, unit(side, Right));
    const vec3 knee = root + along * away + bend * pole, end = root + distance * away;
    swing(0, root, turn(upper, knee - root), root);
    const vec3 elbow = world[middle].origin;
    swing(1, elbow, turn(world[tip].origin - elbow, end - elbow), elbow);
    swing(2, world[tip].origin, target.rotation * glm::conjugate(world[tip].rotation), end);
}
// O pé assentado no plano, sem mudar para onde aponta.
quat level(quat foot, quat rest) {
    const quat delta = foot * glm::conjugate(rest);
    const float n = delta.w * delta.w + delta.y * delta.y;
    return n > 1e-6f ? quat{delta.w / std::sqrt(n), 0.f, delta.y / std::sqrt(n), 0.f} * rest : rest;
}
// Apoia cada pé no piso que há sob ele e desce o quadril até o pé mais baixo alcançar.
void stand(const Model& model, Motion& m, std::span<Pose> world, vec3 feet, float yaw, const Ground& ground,
           bool upright, float dt, bool snap) {
    m.footing = snap ? float(upright) : moveToward(m.footing, float(upright), dt / Settle);
    if (m.footing <= 0.f) {
        m.tread = {};
        m.sink = 0.f;
        return;
    }
    const quat facing = glm::angleAxis(yaw, Up);
    std::array<Pose, 2> target{};
    float sink = 0.f;
    for (size_t i = 0; i < model.legs.size(); ++i) {
        const auto& leg = model.legs[i];
        const Pose& foot = world[leg.limb.joints[2]];
        const vec3 under = feet + facing * vec3{foot.origin.x, 0.f, foot.origin.z};
        const float tread = ground ? ground(under) - feet.y : 0.f;
        m.tread[i] += (tread - m.tread[i]) * approach(dt, 16.f, snap);
        const float plant = planted(model, m, i);
        target[i] = {foot.origin, blend(foot.rotation, level(foot.rotation, leg.rest), plant * m.footing)};
        const float clearance = bottom(leg, target[i]) - model.floor;
        // Em balanço a ponta não atravessa o piso; apoiado, o pé encosta nele.
        const float lift = m.footing * (m.tread[i] - (clearance > 0.f ? clearance * plant : clearance));
        target[i].origin.y += lift;
        sink = std::min(sink, lift * plant);
    }
    m.sink += (std::max(sink, -.25f) - m.sink) * approach(dt, 12.f, snap);
    for (uint32_t j = 0; j < model.joints; ++j) world[j].origin.y += m.sink;
    // O joelho dobra para a frente do quadril, inclusive com o corpo no chão.
    const vec3 front = world[model.hips].rotation * glm::quat_cast(model.bones[model.hips].bind.basis) * Forward;
    for (size_t i = 0; i < model.legs.size(); ++i) reach(model.legs[i].limb, world, target[i], front);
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

void drawParasite(const Model& model, const Motion& m, const Actor& actor, const Lod& mesh, Crowd& out) {
    const mat3 yaw = glm::mat3_cast(glm::angleAxis(std::isfinite(actor.yaw) ? actor.yaw : 0.f, Up));
    auto origin = finite(actor.feet) ? actor.feet : vec3{0.f};
    const float stroke = std::sin(Tau * m.walkPhase) * m.move;
    const float retraction = m.wound;
    const float reach = actor.alive ? std::max(0.f, stroke) * (1.f - retraction) : 0.f;
    const float pull = actor.alive ? std::lerp(std::max(0.f, -stroke), .94f, retraction) : .72f;
    const float height = actor.alive ? 1.f : .28f;
    origin.y -= model.floor * height;
    out.add(mesh, {reach, pull, 0.f}, origin, std::array{Transform{yaw, vec3{0.f}}}, height);
}

// Sentar, deitar e levantar trazem só a pose, sem mover a pelve: o corpo desce até o que o sustenta.
void lower(const Model& model, int clip, bool seat, Skeleton& local) {
    if (standing(clip) || clip == RCarried || clip == RDie || clip == RFall) return;
    Skeleton world{};
    solveWorld(model, local, world);
    // Quem dorme deita de costas sobre `feet`; quem senta num assento apoia nele o quadril.
    const quat turned = clip == RSleep ? glm::angleAxis(-HalfPi, Right) : quat{1.f, 0.f, 0.f, 0.f};
    vec3 from{0.f}, to{0.f, model.floor, 0.f};
    if (clip == RSleep || seat) {
        from = world[model.hips].origin;
        to.y += (from.y - model.floor) * .12f;
    } else {
        from.y = std::min(bottom(model.legs[0], world[model.legs[0].limb.joints[2]]),
                          bottom(model.legs[1], world[model.legs[1].limb.joints[2]]));
    }
    for (uint32_t j = 0; j < model.joints; ++j)
        if (model.bones[j].parent < 0) local[j] = {to + turned * (local[j].origin - from), turned * local[j].rotation};
}
void drawResident(const Model& model, Motion& m, const Cue& cue, const Ground& ground, const Lod& mesh, Crowd& out,
                  float dt, bool snap) {
    const Actor& actor = cue.actor;
    Skeleton local{}, world{};
    composeWeighted(model, m, local);
    lower(model, m.source, cue.seat, local);
    vec3 feet = actor.feet;
    float yaw = actor.yaw;
    settle(m, std::span{local}.first(model.channels), feet, yaw, dt, snap);
    solveWorld(model, local, world);
    stand(model, m, world, feet, yaw, ground, standing(m.source), dt, snap);
    const mat3 facing = glm::mat3_cast(glm::angleAxis(yaw, Up));
    std::array<Transform, MaxBones> transforms{};
    for (uint32_t j = 0; j < model.joints; ++j)
        transforms[j] = skinTransform(world[j], model.bones[j].bind, facing);
    vec3 expression{};
    if (actor.alive) {
        // Envelope silábico suave guiado por talk, evitando boca travada aberta.
        const float t = m.voicePhase;
        const float env = std::clamp(0.5f + 0.35f * std::sin(t * 13.7f) +
                                     0.25f * std::sin(t * 21.3f + 1.3f), 0.f, 1.f);
        const float speech = m.talk * (0.25f + 0.75f * env);
        expression = {speech, std::max(m.blink, .28f * m.wound), m.wound};
    } else {
        expression = {0.f, .88f, 0.f};
    }
    out.add(mesh, expression, feet - Up * model.floor, std::span{transforms}.first(model.joints));
}

void drawBane(const Model& model, Motion& m, const BanePose& bane, const Ground& ground, const Lod& mesh, Crowd& out,
              float dt, bool snap) {
    Skeleton local{}, overlay{}, world{};
    composeWeighted(model, m, local);
    if (m.upperWeight > 1e-4f) {
        sampleLocal(model, model.clips[m.upperClip], m.upperTime, overlay);
        for (uint32_t j = 0; j < model.channels; ++j)
            if (model.spineMask[j]) local[j] = blendPose(local[j], overlay[j], m.upperWeight); // A arma desliza no tronco.
    }
    if (m.carryWeight > 1e-4f) {
        const auto& clip = model.clips[BCarry];
        const uint32_t arm = model.arms[0].joints[0];
        const Pose pair = sample(clip, cursor(clip, m.carryTime), arm, model.channels);
        local[arm].rotation = blend(local[arm].rotation, pair.rotation, m.carryWeight);
    }
    vec3 feet = finite(bane.feet) ? bane.feet : vec3{0.f};
    float yaw = std::isfinite(bane.yaw) ? bane.yaw : 0.f;
    m.feet = feet; // A câmera acompanha o corpo: só a pose se ajeita aos poucos, não o lugar.
    m.yaw = yaw;
    settle(m, std::span{local}.first(model.channels), feet, yaw, dt, snap);
    solveWorld(model, local, world);
    const float aimFactor = std::min(seconds(bane.aimTime) / .55f, 1.f);
    const float pitch = std::isfinite(bane.pitch) ? std::clamp(bane.pitch, -HalfPi, HalfPi) * aimFactor : 0.f;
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
    stand(model, m, world, feet, yaw, ground, true, dt, snap);
    // As misturas afastam as mãos da arma; cada uma volta à pegada que os clipes dão a ela.
    const Pose weapon = world[model.weapon];
    for (size_t i = 0; i < model.arms.size(); ++i) {
        const Pose& grip = local[model.joints + i];
        const Pose held{weapon.origin + weapon.rotation * grip.origin, weapon.rotation * grip.rotation};
        const float hold = i ? 1.f : 1.f - m.carryWeight; // O braço de apoio solta a arma para carregar.
        reach(model.arms[i], world, blendPose(world[model.arms[i].joints[2]], held, hold), -Up);
    }
    const mat3 facing = glm::mat3_cast(glm::angleAxis(yaw, Up));
    const vec3 chest = facing * world[model.chest].origin;
    std::array<Transform, MaxBones> transforms{};
    for (uint32_t j = 0; j < model.joints; ++j) {
        transforms[j] = skinTransform(world[j], model.bones[j].bind, facing);
        // Sem a arma, a malha dela se recolhe a um ponto dentro do tronco e não gera fragmento nem sombra.
        if (model.weaponMask[j])
            transforms[j] = {transforms[j].basis * m.armed, glm::mix(chest, transforms[j].origin, m.armed)};
    }
    out.add(mesh, {0.f, m.blink, 0.f}, feet - Up * model.floor, std::span{transforms}.first(model.joints));
}
// Cada corpo respira, fala e pisca fora de compasso com os outros.
Motion enter(const Model& model, size_t index) {
    Motion m;
    if (!model.clips.empty()) m.clipTime[RIdle] = std::fmod(.17f * float(index), 1.f) * model.clips[RIdle].duration;
    m.voicePhase = .23f * float(index);
    m.blinkClock = .75f * float(index);
    return m;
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
    // Personagens postos no editor: o mesmo modelo pode aparecer várias vezes.
    struct Placed { size_t model; uint32_t seed; Motion motion; };
    std::unordered_map<std::string, Placed> placed;
    Ground ground;
    std::vector<std::byte> meshes;
    std::vector<uint32_t> indices;
    Crowd crowd;
    std::vector<const Lod*> posed, layout; // Malhas do quadro atual e as que geraram `indices`.
    std::vector<std::byte> tiles;
    uint32_t maxVertices{}, indexCount{};
    uint64_t indexRevision{};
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
        if (model.joints) prepare(model);
        if (model.kind == KindCharacter) {
            data->charInfoById.emplace(model.id, data->characterInfos.size());
            data->characterInfos.push_back({model.id, model.name, model.height, model.radius});
            data->characterModels.push_back(i);
            model.motion = enter(model, charOffset++);
        } else if (model.kind == KindCreature) {
            data->creatureModel = i;
        } else if (model.kind == KindPlayer) {
            data->playerModel = i;
            model.motion = enter(model, i);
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

void Actors::setGround(Ground ground) { data->ground = std::move(ground); }

void Actors::animate(const GameState& state, vec3 viewer, float dt, const BanePose& bane) {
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
        auto& m = model.motion;
        if (!isPlayer && !isCreature && slot >= size_t(Parasite)) {
            m.seen = false;
            continue;
        }
        const bool visible = isPlayer ? bane.visible : state.actors[slot].visible;
        const vec3 feet = isPlayer ? (finite(bane.feet) ? bane.feet : vec3{0.f})
                                   : (finite(state.actors[slot].feet) ? state.actors[slot].feet : vec3{0.f});
        if (!visible) {
            m.seen = false;
            continue;
        }
        const float distance = lengthSquared(feet - viewer);
        const float split = isCreature ? 4.6f : 6.5f;
        const float threshold = split + (model.lod == 1 ? -.4f : .4f);
        model.lod = distance > threshold * threshold ? 1 : 0;
        const bool snap = appears(m, feet);
        const auto& geometry = model.lods[model.lod];
        if (isPlayer) {
            advanceBane(model, m, bane, dt, snap);
            drawBane(model, m, bane, data->ground, geometry, data->crowd, dt, snap);
        } else if (isCreature) {
            const auto& actor = state.actors[slot];
            advanceParasite(m, actor, dt, snap);
            m.feet = feet;
            m.seen = true;
            drawParasite(model, m, actor, geometry, data->crowd);
        } else {
            Cue cue{state.actors[slot], stateClip(state, int(slot))};
            cue.actor.feet = feet;
            if (!std::isfinite(cue.actor.yaw)) cue.actor.yaw = 0.f;
            if (slot == Daren && state.critical) cue.actor.hurt = std::max(scalar(cue.actor.hurt), .68f);
            cue.distance = dt * motionOf(cue.actor);
            cue.seat = cue.imposed == RSit;
            advanceResident(model, m, cue, uint32_t(slot), dt, snap);
            drawResident(model, m, cue, data->ground, geometry, data->crowd, dt, snap);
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
    Model* player = bane.visible && data->playerModel ? &data->models[*data->playerModel] : nullptr;
    for (auto& model : data->models)
        if (&model != player) model.motion.seen = false;

    struct Candidate {
        const EditorPose* pose;
        size_t modelIndex;
        vec3 feet;
        float dist2;
        int lod; // -1 = fora do orçamento
    };
    std::vector<Candidate> list;
    list.reserve(poses.size());
    for (const auto& pose : poses) {
        auto it = data->byId.find(pose.modelId);
        if (it == data->byId.end()) continue;
        const vec3 feet = finite(pose.feet) ? pose.feet : vec3{0.f};
        list.push_back({&pose, it->second, feet, lengthSquared(feet - viewer), -1});
    }
    std::erase_if(data->placed, [&](const auto& entry) {
        return std::ranges::none_of(list, [&](const Candidate& c) {
            return c.pose->id == entry.first && c.modelIndex == entry.second.model;
        });
    });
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
        const auto& pose = *c.pose;
        const auto& model = data->models[c.modelIndex];
        const float yawAngle = std::isfinite(pose.yaw) ? pose.yaw : 0.f;
        if (c.lod < 0) {
            data->placed.erase(pose.id);
            continue;
        }
        const auto& mesh = model.lods[c.lod];
        if (model.kind == KindCharacter) {
            const auto count = uint32_t(data->placed.size());
            auto& [_, seed, m] =
                data->placed.try_emplace(pose.id, c.modelIndex, count, enter(model, count)).first->second;
            const bool snap = appears(m, c.feet);
            Cue cue;
            cue.actor.feet = c.feet;
            cue.actor.yaw = yawAngle;
            cue.actor.talk = pose.talk;
            cue.actor.alive = true;
            if (pose.motion != ResidentMotion::Auto) {
                cue.imposed = int(pose.motion) - 1;
                cue.seconds = seconds(pose.seconds);
            } else if (pose.walking) {
                // O passo da simulação não é o do desenho: a passada segue os pés, e o ritmo só diz que ele anda.
                cue.actor.speed = 1.f;
                if (!snap) cue.distance = glm::distance(vec2{c.feet.x, c.feet.z}, vec2{m.feet.x, m.feet.z});
            }
            advanceResident(model, m, cue, seed, dt, snap);
            drawResident(model, m, cue, data->ground, mesh, data->crowd, dt, snap);
        } else {
            const mat3 yaw = glm::mat3_cast(glm::angleAxis(yawAngle, Up));
            vec3 origin = c.feet;
            origin.y -= model.floor;
            data->crowd.add(mesh, vec3{0.f}, origin, std::array{Transform{yaw, vec3{0.f}}});
        }
        data->posed.push_back(&mesh);
    }
    if (player) {
        const auto& mesh = player->lods[0];
        const bool snap = appears(player->motion, finite(bane.feet) ? bane.feet : vec3{0.f});
        advanceBane(*player, player->motion, bane, dt, snap);
        drawBane(*player, player->motion, bane, data->ground, mesh, data->crowd, dt, snap);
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
