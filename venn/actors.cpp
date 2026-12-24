#include "actors.hpp"
#include "motion.hpp"
#include "occurrence.hpp"
#include "ragdoll.hpp"

#include <glm/geometric.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/mat2x3.hpp>
#include <glm/matrix.hpp>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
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
constexpr int Roam = -1; // No lugar de um clipe, a base de movimento: parado, andando, virando, mancando.
constexpr int Fallen = -2; // No lugar de um clipe, a queda física.
constexpr uint8_t KindCharacter = 0;
constexpr uint8_t KindCreature = 1;
constexpr uint8_t KindPlayer = 2;
constexpr size_t TileBytes = [] {
    size_t bytes = 0;
    for (uint32_t side = Actors::textureSide; side; side /= 2) bytes += size_t((side + 3) / 4) * ((side + 3) / 4) * 16;
    return bytes;
}();
constexpr size_t Shapes = size_t(Shape::Count);
constexpr uint8_t SurfaceEye = 2; // LayerInfo::surface; as demais só interessam a flesh.slang.
constexpr float EyeRadius = .012f;
constexpr size_t MaxPackageBytes = 512u * 1024u * 1024u;
constexpr float Tau = 2 * std::numbers::pi_v<float>;
constexpr float HalfPi = std::numbers::pi_v<float> * .5f;
constexpr vec3 Up{0, 1, 0}, Forward{0, 0, 1}, Right{1, 0, 0};
constexpr size_t LargestCreatures = 4; // Quantas da maior espécie cabem de perto ao mesmo tempo.
constexpr float Settle = .1f; // Segundos em que uma troca de pose fica pela metade.
constexpr float Give = .04f;  // Metros que o quadril desce, no plano, para um pé apoiado alcançar o chão.
constexpr float Reach = .975f; // Parte da perna esticada que um pé apoiado usa.
constexpr float Lame = .12f;  // Ferimento a partir do qual o corpo manca.
constexpr float Leap = 1.5f;  // Acima disto o corpo foi posto em outro lugar, e não se moveu até lá.

enum ResidentClip : uint32_t {
    RIdle, RCarried, RClean, RDie, RDrink, REat, RFall, RFear, RLie, RPain, RShock, RSit, RSleep, RStand, RTalk,
    RTurn, RWake, ResidentClipCount
};
enum BaneClip : uint32_t {
    BIdle, BRaise, BRecoil, BPump, BReload1, BReload2, BReload3, BReload4, BStrike, BCarry, BaneClipCount
};
static_assert(uint32_t(ResidentMotion::Wake) - uint32_t(ResidentMotion::Idle) == RWake &&
              uint32_t(BaneMotion::Carry) == BaneClipCount);
// Nomes no pacote, na ordem dos enums acima.
constexpr std::array<std::string_view, ResidentClipCount> ResidentClips{
    "idle", "Carried", "Clean", "Die", "Drink", "Eat", "Fall", "Fear", "Lie", "Pain", "Shock", "Sit", "Sleep",
    "Stand", "Talk", "Turn", "Wake"
};
constexpr std::array<std::string_view, BaneClipCount> BaneClips{
    "idle", "raise", "recoil", "pump", "reload1", "reload2", "reload3", "reload4", "strike", "Bane_Carry"
};

struct LayerInfo {
    uint8_t cutoff{};       // 0 = opaco (modelColor.a = roughness); >0 = recorte (modelColor.a = alpha)
    uint8_t shadowCutoff{}; // 0 = não projeta sombra cutout; >0 = limiar na sombra
    uint8_t roughness{};    // rugosidade constante usada quando cutoff > 0
    uint8_t surface{};      // 0 comum, 1 pele, 2 olho, 3 cabelo
};

struct MeshVertex {
    vec3 position, normal;
    vec2 uv;
    uint32_t layer;
    float occlusion;
    std::array<uint8_t, 4> joint, weight;
    float thin; // Quanto a luz de trás atravessa a pele.
};
struct Delta { vec3 position, normal; };
struct Morph {
    uint32_t index;
    std::array<Delta, Shapes> delta;
};
struct Sample { vec3 origin; vec4 rotation; }; // Quaternion xyzw do GLB.
using Stretch = glm::mat2x3; // Matriz simétrica: a diagonal e xy, xz, yz.
const Stretch Unstretched{vec3{1.f}, vec3{0.f}};
// Uma malha em repouso, na ordem em que deform.comp.slang a lê.
struct Rest {
    std::vector<MeshVertex> vertices;
    std::vector<Morph> morphs;
};
struct Lod {
    uint32_t source{}, count{}; // Vértices em meshes().
    std::vector<uint32_t> indices; // Agrupados por faixa: opacos | cutout c/ sombra | cutout s/ sombra.
    std::array<uint32_t, 3> bands{}; // Índices de cada faixa.
    std::vector<Bounds> reach; // O que cada junta move, com qualquer expressão; half negativo: nada.
};
struct Pose { vec3 origin; quat rotation; };
using Skeleton = std::array<Pose, MaxChannels>;
struct Transform { mat3 basis; vec3 origin; };
struct Bone { int32_t parent; Transform bind; };
using JointSet = std::array<uint32_t, 8>; // Um bit por junta.
static_assert(MaxBones < 32 * std::tuple_size_v<JointSet>);
// Uma parte do corpo de gente em repouso: por onde corre, o que uma marca nela alcança e o que é só dela.
struct Site { vec3 from, to; JointSet near, only; };
// Uma marca como deform.comp.slang a lê, em duas posições de Crowd::palette.
struct Marking {
    enum : uint32_t { Spot, Band, Whole };
    vec3 at; float radius;
    vec3 toward; float amount;
    uint32_t kind, shape; float age; uint32_t spare;
    vec3 middle; float scale;
    JointSet joints;
};
static_assert(sizeof(Marking) == 2 * sizeof(glm::mat3x4));
// Coxa, canela e pé, ou braço, antebraço e mão.
struct Limb {
    std::array<uint32_t, 3> joints{};
    std::array<std::vector<uint32_t>, 3> moves; // Cada junta e tudo o que ela leva junto.
};
struct Leg {
    Limb limb;
    float length{};
    std::array<vec3, 2> sole{};
    quat rest{1.f, 0.f, 0.f, 0.f};
};
struct Clip {
    enum : uint32_t { Loops = 1, Stretches = 4, Expressions = 8, Known = Loops | Stretches | Expressions };
    std::string name;
    uint32_t frames{}, flags{};
    float duration{}, stride{};
    std::vector<Sample> samples;
    std::vector<std::array<float, 2>> contact; // Quanto cada pé se apoia em cada quadro.
    std::vector<Stretch> stretch;              // Deformação de cada junta; vazio quando só giram e andam.
    std::vector<Expression> expression;
    bool loops() const { return (flags & Loops) != 0; }
};
// Parte de uma criatura. Fora do corpo, cada junta dela se recolhe à junta-âncora.
struct Part {
    struct Joint { uint8_t joint, anchor; };
    std::string id;
    std::vector<Joint> joints;
};
// O que separa a pose exibida da que a fonte dá, e com que rapidez isso muda.
struct Drift { vec3 place, placeRate, turn, turnRate; };
// Um pé no mundo. Apoiado, o ponto da sola que toca o chão não sai do lugar: a diferença para a pose se acumula
// em `gap` e `turn`, e se desfaz com o pé no ar.
struct Foothold {
    bool held{}, touching{};
    float plant{};
    float ground{}, level{}; // Altura do piso onde o pé pisa, no mundo, e a que o pé já alcançou.
    float step = -1.f; // Avanço do passo que reposiciona o pé, de 0 a 1; negativo sem passo.
    vec2 gap{}, gapRate{};
    float turn{}, turnRate{}, heading{};
    float away{}; // Do quadril ao pé apoiado, no plano.
    std::array<vec2, 2> sole{}; // Onde a pose punha o calcanhar e a ponta no último quadro.
};
// Para onde alguém olha. Os ângulos são de guinada e de elevação, em radianos.
struct Attention {
    vec2 head{}, headRate{}; // Quanto o pescoço e a cabeça se viram além da pose.
    vec2 eyes{}, glance{};   // Os olhos na cabeça e o desvio do momento.
    float wait{};
    uint32_t turns{};
};
// O que um corpo em cena leva de um quadro para o outro.
struct Motion {
    std::array<float, MaxClips> clipTime{};
    float walkPhase{}, voicePhase{}, move{}, wound{}, talk{}, blink{}, blinkClock{};
    float upperWeight{}, upperTime{}, carryWeight{}, carryTime{}, grip{}, armed{}, low{}, posed{};
    int upperClip = -1;
    motion::Mover mover;
    const motion::Profile* profile{};
    uint32_t profileRevision{};
    // Velocidade medida entre quadros, em duas etapas: a simulação pode andar a outro passo que o do desenho.
    std::array<vec3, 2> velocity{}; // x e z no mundo; em y, o giro.
    // Troca de fonte da pose: a diferença some aos poucos, pela metade a cada `half` segundos.
    int source = Roam;
    bool changed{}, jumped{};
    float since{}, half = Settle, step{};
    std::vector<Pose> shown, before;
    std::vector<Drift> drift;
    std::vector<Stretch> stretched, stretchGap;
    Expression expression{}, expressionGap{};
    std::array<float, 5> mood{}; // Por Mood.
    Attention attention;
    std::optional<vec3> sight; // Meio dos olhos no mundo, na última pose.
    vec3 at{}, feet{}, feetGap{}; // Onde o corpo está, e onde se vê.
    float facing{}, yaw{}, yawGap{};
    std::array<Foothold, 2> footholds{};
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
    std::array<std::vector<uint32_t>, 2> nape; // O pescoço e a cabeça, cada um com tudo o que leva.
    std::optional<vec3> eyes; // Meio dos olhos a partir da junta da cabeça, em repouso; vazio sem olhos na malha.
    // Só no personagem jogável: a arma, o que se move nela e os braços, o de apoio primeiro.
    uint32_t weapon{};
    std::vector<uint8_t> weaponMask;
    std::vector<float> sway; // Quanto do balanço da captura chega a cada junta do tronco com a arma nas mãos.
    std::array<Limb, 2> arms;
    std::vector<Bone> bones;
    std::vector<uint32_t> order;
    std::array<Leg, 2> legs; // Esquerda e direita.
    std::vector<uint8_t> spineMask;
    std::vector<motion::Bind> binds; // Vazio em quem não tem corpo de gente.
    std::array<std::optional<Site>, size_t(BodyPart::Count)> sites; // Vazios em quem não tem corpo de gente.
    vec3 toRight = Right, middle{}; // O lado direito do corpo e o meio da caixa dele em repouso.
    float scale = 1.f;              // Leva essa caixa ao tamanho da de um adulto.
    std::optional<motion::Mapping> mapping;
    std::vector<Pose> rest;
    std::vector<Clip> clips;
    // Só na criatura. O primeiro clipe dela é a pose de repouso.
    float stride{};
    bool stretches{};
    std::vector<Part> parts;
    ragdoll::Rig rig;
    Motion motion;
    int lod{};
};

// As estruturas lidas em bloco têm o layout escalar de actors.py, não Vertex.
static_assert(std::endian::native == std::endian::little && std::numeric_limits<float>::is_iec559);
static_assert(sizeof(LayerInfo) == 4 && sizeof(MeshVertex) == 52 && sizeof(Morph) == 4 + 24 * Shapes &&
              sizeof(Sample) == 28);
static_assert(sizeof(std::array<float, 2>) == 8 && sizeof(vec3) == 12 && sizeof(Stretch) == 24 &&
              sizeof(Part::Joint) == 2);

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
    void text(std::string& out) {
        const uint16_t size = get<uint16_t>();
        require(size <= left, "texto fora do arquivo");
        out.resize(size);
        read(std::as_writable_bytes(std::span{out}));
    }
    void skip(size_t bytes) {
        require(bytes <= left && stream.seekg(std::streamoff(bytes), std::ios::cur), "arquivo truncado");
        left -= bytes;
    }
    size_t remaining() const { return left; }
    uint64_t position() { return uint64_t(stream.tellg()); }

private:
    std::filesystem::path path;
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
    if (!joints) {
        input.require(!nv && !ni && !nm, "malha sem juntas");
        return;
    }
    input.require(nv > 0 && nv <= 260000 && ni >= 3 && ni <= 1500000 && ni % 3 == 0 && nm <= nv,
                  "contagens inválidas no LOD");
    auto& [vertices, morphs] = rest;
    input.block(vertices, nv);
    input.block(lod.indices, ni);
    input.block(morphs, nm);
    for (const auto& v : vertices) {
        const float norm = lengthSquared(v.normal);
        input.require(finite(v.position) && finite(v.normal) && finite(v.uv) && norm > .5f && norm < 1.5f &&
                      v.layer < layerInfo.size() && v.occlusion >= 0.f && v.occlusion <= 1.f && v.thin >= 0.f &&
                      v.thin <= 1.f, "vértice incompatível");
        unsigned weight = 0;
        bool padded = false;
        for (size_t k = 0; k < 4; ++k) {
            input.require(!v.weight[k] || (!padded && v.joint[k] < joints), "influência de pele inválida");
            padded |= !v.weight[k];
            weight += v.weight[k];
        }
        input.require(weight == 255u, "pesos fora da faixa normalizada");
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

    std::vector<std::array<vec3, 2>> limits(joints,
        {vec3{std::numeric_limits<float>::max()}, vec3{std::numeric_limits<float>::lowest()}});
    size_t next = 0;
    for (uint32_t i = 0; i < nv; ++i) {
        const auto& v = vertices[i];
        vec3 low = v.position, high = v.position;
        if (next < morphs.size() && morphs[next].index == i)
            for (const auto& value : morphs[next++].delta) {
                low += glm::min(value.position, vec3{0.f});
                high += glm::max(value.position, vec3{0.f});
            }
        for (size_t k = 0; k < 4 && v.weight[k]; ++k) {
            auto& [from, to] = limits[v.joint[k]];
            from = glm::min(from, low);
            to = glm::max(to, high);
        }
    }
    for (const auto& [low, high] : limits)
        lod.reach.push_back(low.x <= high.x ? Bounds{(low + high) * .5f, (high - low) * .5f} : Bounds{{}, vec3{-1.f}});
    lod.count = nv;
}

void readClip(Reader& input, Clip& clip, uint32_t joints) {
    input.text(clip.name);
    clip.frames = input.get<uint32_t>();
    clip.flags = input.get<uint32_t>();
    clip.duration = input.get<float>();
    clip.stride = input.get<float>();
    input.require(clip.frames >= 2 && clip.frames <= 100000 && !(clip.flags & ~Clip::Known) &&
                  std::isfinite(clip.duration) && clip.duration > 0.f && clip.duration <= 3600.f &&
                  std::isfinite(clip.stride) && clip.stride >= 0.f, "clipe de animação inválido");
    input.block(clip.samples, size_t(clip.frames) * joints);
    if (clip.flags & Clip::Stretches) input.block(clip.stretch, size_t(clip.frames) * joints);
    if (clip.flags & Clip::Expressions) input.block(clip.expression, clip.frames);
    for (const auto& sample : clip.samples) {
        const float norm = glm::dot(sample.rotation, sample.rotation);
        input.require(finite(sample.origin) && std::isfinite(norm) && std::abs(norm - 1.f) < .002f,
                      "quadro de animação inválido");
    }
    for (const auto& stretch : clip.stretch)
        input.require(finite(stretch[0]) && finite(stretch[1]), "deformação de junta inválida");
    for (const auto& expression : clip.expression)
        input.require(std::ranges::all_of(expression, [](float v) { return v >= 0.f && v <= 1.f; }),
                      "expressão fora da faixa");
}
void readClips(Reader& input, Model& model) {
    const uint32_t count = input.get<uint32_t>();
    input.require(count >= 1 && count <= MaxClips, "quantidade de clipes inválida");
    model.clips.resize(count);
    for (auto& clip : model.clips) readClip(input, clip, model.joints);
}
// Deixa em `model.clips` os clipes que o código usa, na ordem do enum deles.
void pickClips(Reader& input, Model& model, std::span<const std::string_view> names) {
    std::vector<Clip> picked;
    picked.reserve(names.size());
    for (auto name : names) {
        const auto found = std::ranges::find(model.clips, name, &Clip::name);
        if (found == model.clips.end())
            input.require(false, "\"" + model.id + "\" não tem o clipe \"" + std::string(name) + "\"");
        picked.push_back(std::move(*found));
    }
    model.clips = std::move(picked);
}

// Os pontos extremos da malha que cada junta mais move, em 26 direções.
std::vector<std::vector<vec3>> fleshOf(std::span<const MeshVertex> vertices, uint32_t joints) {
    std::array<vec3, 26> ways;
    size_t count = 0;
    for (int x = -1; x <= 1; ++x)
        for (int y = -1; y <= 1; ++y)
            for (int z = -1; z <= 1; ++z)
                if (x || y || z) ways[count++] = glm::normalize(vec3{float(x), float(y), float(z)});
    struct Edge { float far = std::numeric_limits<float>::lowest(); vec3 at{}; };
    std::vector<std::array<Edge, 26>> edges(joints);
    for (const auto& v : vertices) {
        const size_t most = size_t(std::ranges::max_element(v.weight) - v.weight.begin());
        auto& own = edges[v.joint[most]];
        for (size_t w = 0; w < ways.size(); ++w)
            if (const float far = glm::dot(ways[w], v.position); far > own[w].far) own[w] = {far, v.position};
    }
    std::vector<std::vector<vec3>> flesh(joints);
    for (uint32_t j = 0; j < joints; ++j)
        for (const auto& [far, at] : edges[j])
            if (far > std::numeric_limits<float>::lowest() && std::ranges::find(flesh[j], at) == flesh[j].end())
                flesh[j].push_back(at);
    return flesh;
}

Limb limbOf(const std::vector<Bone>& bones, std::array<uint32_t, 3> joints) {
    Limb limb{joints, {}};
    for (uint32_t j = 0; j < bones.size(); ++j)
        for (size_t part = 0; part < joints.size(); ++part)
            for (int32_t p = int32_t(j); p >= 0; p = bones[p].parent)
                if (p == int32_t(joints[part])) { limb.moves[part].push_back(j); break; }
    return limb;
}

void readBones(Reader& input, Model& model) {
    const uint32_t n = model.joints;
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
    model.channels = n;
}
void readCreature(Reader& input, Model& model) {
    model.stride = input.get<float>();
    input.require(std::isfinite(model.stride) && model.stride > 0.f, "passada da criatura inválida");
    const uint32_t count = input.get<uint32_t>();
    input.require(count <= input.remaining(), "quantidade de partes inválida");
    model.parts.resize(count);
    for (auto& part : model.parts) {
        input.text(part.id);
        input.block(part.joints, input.get<uint32_t>());
        input.require(!part.id.empty() && !part.joints.empty() &&
                      std::ranges::all_of(part.joints, [&](Part::Joint p) {
                          return p.joint < model.joints && p.anchor < model.joints;
                      }), "parte da criatura inválida");
    }
    readClips(input, model);
    model.stretches = std::ranges::any_of(model.clips, [](const Clip& clip) { return !clip.stretch.empty(); });
}
void readHumanoid(Reader& input, Model& model) {
    const uint32_t n = model.joints;
    model.hips = input.get<uint32_t>();
    model.spine = input.get<uint32_t>();
    model.chest = input.get<uint32_t>();
    model.head = input.get<uint32_t>();
    input.require(model.hips < n && model.spine < n && model.chest < n && model.head < n, "marcos do rig inválidos");
    const std::array<int32_t, 2> crown{model.bones[model.head].parent, int32_t(model.head)};
    for (size_t part = 0; part < crown.size(); ++part)
        for (uint32_t j = 0; j < n && crown[part] >= 0; ++j)
            for (int32_t p = int32_t(j); p >= 0; p = model.bones[p].parent)
                if (p == crown[part]) { model.nape[part].push_back(j); break; }
    if (crown[0] == int32_t(model.chest)) model.nape[0].clear(); // Sem pescoço, só a cabeça se vira.
    for (auto& leg : model.legs) {
        leg.limb.joints = input.get<std::array<uint32_t, 3>>();
        leg.sole = input.get<std::array<vec3, 2>>();
        input.require(std::ranges::all_of(leg.limb.joints, [&](uint32_t j) { return j < n; }) &&
                      finite(leg.sole[0]) && finite(leg.sole[1]), "referências do pé inválidas");
    }
    input.require(model.legs[0].limb.joints[0] != model.legs[1].limb.joints[0], "cadeia de locomoção duplicada");
    model.binds.resize(n);
    model.sway.assign(n, 0.f);
    std::array<uint32_t, motion::Joints> bones;
    for (uint32_t c = 0; c < motion::Joints; ++c) {
        const auto j = bones[c] = input.get<uint32_t>();
        const auto q = input.get<vec4>();
        if (j == motion::None) continue;
        input.require(j < n && model.binds[j].joint == motion::None && std::abs(glm::dot(q, q) - 1.f) < .002f,
                      "mapa de movimento inválido");
        model.binds[j] = {c, {q.w, q.x, q.y, q.z}};
        // O quadril balança inteiro; daí até a cabeça, cada vez menos, para a arma não acompanhar o passo.
        if (c >= motion::Chest && c <= motion::Head) model.sway[j] = .7f - .1f * float(c - motion::Chest);
    }
    model.rig.roles = bones;
    if (bones[motion::LeftAnkle] == model.legs[1].limb.joints[2]) std::swap(model.legs[0], model.legs[1]);
    input.require(bones[motion::Hips] == model.hips && bones[motion::LeftAnkle] == model.legs[0].limb.joints[2] &&
                  bones[motion::RightAnkle] == model.legs[1].limb.joints[2], "o mapa de movimento não chega às pernas");
    if (model.kind == KindPlayer) model.channels += uint32_t(model.arms.size());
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
}

// Um arquivo de personagens. As texturas ficam por ler até se saber quais modelos valem.
struct Package {
    Package(const std::filesystem::path& path, bool creatures) : input(path) {
        const auto magic = input.get<std::array<char, 4>>();
        const auto [version, count, layers] = input.get<std::array<uint32_t, 3>>();
        input.require(magic == std::array{'V', 'A', 'C', 'T'} && version == 7 && count >= 1 && count <= input.remaining() &&
                      layers <= MaxLayers, "cabeçalho ou versão incompatível (esperado VACT v7)");
        input.block(looks, layers);
        used.resize(layers);
        models.resize(count);
        rests.resize(count);
        for (size_t i = 0; i < models.size(); ++i) {
            auto& model = models[i];
            model.kind = input.get<uint8_t>();
            input.require(model.kind <= KindPlayer, "tipo de modelo inválido");
            input.require(!creatures || model.kind == KindCreature, "o pacote de uma espécie só pode ter criaturas");
            input.text(model.id);
            input.text(model.name);
            model.height = input.get<float>();
            model.radius = input.get<float>();
            input.require(!model.id.empty() && !model.name.empty() &&
                          std::isfinite(model.height) && model.height > 0.f &&
                          std::isfinite(model.radius) && model.radius > 0.f,
                          "metadados do modelo inválidos");
            model.joints = input.get<uint32_t>();
            model.floor = input.get<float>();
            // Criatura sem juntas é espécie sem modelo.
            input.require(std::isfinite(model.floor) && model.joints <= MaxBones &&
                          (model.joints || model.kind == KindCreature), "rig do modelo incompatível");
            if (model.joints) {
                readBones(input, model);
                const bool humanoid = input.get<uint8_t>() != 0;
                input.require(humanoid || model.kind == KindCreature, "personagem sem mapa de movimento");
                if (humanoid) readHumanoid(input, model);
                else model.rig.roles.fill(motion::None);
                if (model.kind == KindCreature) readCreature(input, model);
                else {
                    readClips(input, model);
                    if (model.kind == KindPlayer) pickClips(input, model, BaneClips);
                    else pickClips(input, model, ResidentClips);
                }
            }
            for (size_t k = 0; k < 2; ++k) readLod(input, model.lods[k], model.joints, looks, rests[i][k]);
            const auto& [near, far] = model.lods;
            input.require(far.count <= near.count && far.indices.size() <= near.indices.size(), "LOD maior que o próximo");
        }
        input.require(input.remaining() == size_t(2) * layers * TileBytes, "bloco de texturas incompatível");
        textures = input.position();
    }

    Reader input;
    std::vector<LayerInfo> looks;
    std::vector<uint8_t> used; // Camadas de algum modelo que ficou.
    uint64_t textures{};       // Onde elas começam no arquivo.
    std::vector<Model> models;
    std::vector<std::array<Rest, 2>> rests;
};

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
// Onde as marcas podem ficar no corpo em repouso.
void locate(Model& model) {
    vec3 low{std::numeric_limits<float>::max()}, high{std::numeric_limits<float>::lowest()};
    const auto& reach = model.lods[0].reach;
    for (const auto& [center, half] : reach)
        if (half.x >= 0.f) {
            low = glm::min(low, center - half);
            high = glm::max(high, center + half);
        }
    if (low.x > high.x) return;
    const vec3 size = high - low;
    model.middle = .5f * (low + high);
    model.scale = 1.7f / std::max({size.x, size.y, size.z, 1e-3f});
    if (model.binds.empty()) return;

    std::array<int32_t, motion::Joints> bones;
    bones.fill(-1);
    for (uint32_t j = 0; j < model.joints; ++j)
        if (model.binds[j].joint != motion::None) bones[model.binds[j].joint] = int32_t(j);
    const auto first = [&](std::initializer_list<uint32_t> names) {
        for (const uint32_t name : names)
            if (bones[name] >= 0) return bones[name];
        return -1;
    };
    const auto place = [&](int32_t j) {
        const auto& bind = model.bones[size_t(j)].bind;
        return -(glm::transpose(bind.basis) * bind.origin);
    };
    const auto below = [&](int32_t root) {
        JointSet set{};
        for (uint32_t j = 0; root >= 0 && j < model.joints; ++j)
            for (int32_t p = int32_t(j); p >= 0; p = model.bones[size_t(p)].parent)
                if (p == root) { set[j / 32] |= 1u << j % 32; break; }
        return set;
    };
    const auto without = [](JointSet set, const JointSet& taken) {
        for (size_t i = 0; i < set.size(); ++i) set[i] &= ~taken[i];
        return set;
    };
    // A arma está na mão, mas não é corpo.
    JointSet all{};
    for (uint32_t j = 0; j < model.joints; ++j)
        if (model.weaponMask.empty() || !model.weaponMask[j]) all[j / 32] |= 1u << j % 32;
    const std::array roots{bones[motion::LeftShoulder], bones[motion::RightShoulder], bones[motion::LeftHip],
                           bones[motion::RightHip]};
    std::array<JointSet, 4> limbs;
    for (size_t i = 0; i < limbs.size(); ++i) limbs[i] = below(roots[i]);

    // As juntas do tronco e da cabeça correm junto às costas; a marca parte do meio do corpo.
    const auto centered = [&](vec3 at, const JointSet& joints) {
        vec3 near{std::numeric_limits<float>::max()}, far{std::numeric_limits<float>::lowest()};
        for (uint32_t j = 0; j < model.joints; ++j)
            if ((joints[j / 32] >> j % 32 & 1u) && reach[j].half.x >= 0.f) {
                near = glm::min(near, reach[j].center - reach[j].half);
                far = glm::max(far, reach[j].center + reach[j].half);
            }
        return near.x <= far.x ? vec3{.5f * (near.x + far.x), at.y, .5f * (near.z + far.z)} : at;
    };
    const auto set = [&](BodyPart part, vec3 from, vec3 to, const JointSet& near, const JointSet& only) {
        model.sites[size_t(part)] = Site{from, to, near, without(only, without(only, all))};
    };
    if (const int32_t head = bones[motion::Head]; head >= 0) {
        const vec3 from = centered(place(head), below(head));
        const auto& [center, half] = reach[size_t(head)];
        set(BodyPart::Head, from, {from.x, half.x >= 0.f ? center.y + half.y : from.y + .13f * size.y, from.z}, all,
            below(head));
    }
    if (const int32_t top = first({motion::Neck, motion::Head}); top >= 0 && bones[motion::Hips] >= 0) {
        JointSet trunk = without(all, below(top));
        for (const auto& limb : limbs) trunk = without(trunk, limb);
        set(BodyPart::Torso, centered(place(bones[motion::Hips]), trunk), centered(place(top), trunk), all, trunk);
    }
    // Sem a junta do meio, o membro é uma parte só.
    const auto limb = [&](size_t which, BodyPart upper, BodyPart lower, int32_t middle, int32_t end) {
        const int32_t root = roots[which];
        if (root < 0 || (middle < 0 && end < 0)) return;
        JointSet near = all;
        for (size_t i = 0; i < limbs.size(); ++i)
            if (i != which) near = without(near, limbs[i]);
        set(upper, place(root), place(middle >= 0 ? middle : end), near, limbs[which]);
        if (middle >= 0 && end >= 0) set(lower, place(middle), place(end), near, limbs[which]);
        else model.sites[size_t(lower)] = model.sites[size_t(upper)];
    };
    limb(0, BodyPart::LeftArm, BodyPart::LeftForearm, bones[motion::LeftElbow], bones[motion::LeftWrist]);
    limb(1, BodyPart::RightArm, BodyPart::RightForearm, bones[motion::RightElbow], bones[motion::RightWrist]);
    limb(2, BodyPart::LeftLeg, BodyPart::LeftShin, bones[motion::LeftKnee], bones[motion::LeftAnkle]);
    limb(3, BodyPart::RightLeg, BodyPart::RightShin, bones[motion::RightKnee], bones[motion::RightAnkle]);
    if (roots[2] >= 0 && roots[3] >= 0) {
        const vec3 across = place(roots[3]) - place(roots[2]);
        model.toRight = unit({across.x, 0.f, across.z}, Right);
    }
}

// Mede o corpo em repouso e o veste com o mapa.
void fit(Model& model, const motion::Library& library) {
    Skeleton local{}, world{};
    for (uint32_t j = 0; j < model.joints; ++j) {
        const Sample& rest = model.clips.front().samples[j];
        local[j] = {rest.origin, unpack(rest)};
    }
    solveWorld(model, local, world);
    model.rest.assign(local.begin(), local.begin() + model.joints);
    motion::Build build;
    for (auto& leg : model.legs) {
        const auto [thigh, shin, foot] = leg.limb.joints;
        leg.rest = world[foot].rotation;
        leg.length = glm::distance(world[thigh].origin, world[shin].origin) +
                     glm::distance(world[shin].origin, world[foot].origin);
        build.leg += .5f * leg.length;
        build.drop += .5f * (world[model.hips].origin.y - world[thigh].origin.y);
        build.ankle += .5f * (world[foot].origin.y - bottom(leg, world[foot]) + model.floor);
    }
    std::vector<int32_t> parents;
    std::vector<quat> rotations;
    for (uint32_t j = 0; j < model.joints; ++j) {
        parents.push_back(model.bones[j].parent);
        rotations.push_back(local[j].rotation);
    }
    model.mapping.emplace(library, std::move(model.binds), std::move(parents), model.order, std::move(rotations), build);
}
// O que só se sabe com o corpo montado: a pegada das mãos na arma e o apoio dos pés em cada quadro.
void prepare(Model& model) {
    Skeleton local{}, world{};
    for (auto& clip : model.clips) {
        const auto source = std::exchange(clip.samples, {});
        clip.samples.reserve(size_t(clip.frames) * model.channels);
        for (uint32_t f = 0; f < clip.frames; ++f) {
            const auto frame = std::span{source}.subspan(size_t(f) * model.joints, model.joints);
            for (uint32_t j = 0; j < model.joints; ++j) local[j] = {frame[j].origin, unpack(frame[j])};
            solveWorld(model, local, world);
            clip.samples.insert(clip.samples.end(), frame.begin(), frame.end());
            for (uint32_t i = 0; i < model.channels - model.joints; ++i) {
                const Pose& weapon = world[model.weapon];
                const Pose& hand = world[model.arms[i].joints[2]];
                const quat inverse = glm::conjugate(weapon.rotation), grip = glm::normalize(inverse * hand.rotation);
                clip.samples.push_back({inverse * (hand.origin - weapon.origin), {grip.x, grip.y, grip.z, grip.w}});
            }
            // Apoia-se o pé mais baixo e o que estiver quase à altura dele.
            std::array<float, 2> height{};
            for (size_t i = 0; i < height.size(); ++i)
                height[i] = bottom(model.legs[i], world[model.legs[i].limb.joints[2]]);
            const float lowest = std::min(height[0], height[1]);
            clip.contact.push_back({1.f - smooth(.03f, .1f, height[0] - lowest),
                                    1.f - smooth(.03f, .1f, height[1] - lowest)});
        }
    }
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

// Clipe imposto pelo estado do morador; Roam deixa a escolha para fala, ferimento e locomoção.
int stateClip(const GameState& state, int id) {
    if (state.carried == id) return RCarried;
    if (state.support[id] == 0) return RSit;
    if (state.support[id] > 0) return RSleep;
    if (!state.actors[id].alive) return RDie;
    if (state.physical[id] == Physical::Critical) return RFall;
    if (state.physical[id] == Physical::Stabilized) return RSleep;
    return Roam;
}
// O que um morador faz neste quadro.
struct Cue {
    Actor actor;
    int imposed = Roam;   // Clipe posto por quem chama; Roam deixa a escolha para fala, ferimento e locomoção.
    float seconds = -1.f; // Instante do clipe imposto; negativo corre sozinho.
    bool seat{};          // Sentado, `feet` é o assento, e não o chão diante dele.
    float march{};        // Metros por segundo de quem anda sem sair do lugar.
    motion::Tag posture = motion::Tag::Idle;
    Face face;
    std::optional<vec3> target; // Para onde olhar, no mundo.
};
// O corpo surge pronto quando entra em cena ou é posto em outro lugar.
bool appears(const Motion& m, vec3 feet) { return !m.seen || lengthSquared(feet - m.feet) > Leap * Leap; }

// O que o corpo faz de fato, medido por onde ele passou, no referencial dele.
motion::Intent measure(Motion& m, vec3 feet, float yaw, float dt, bool snap) {
    if (snap) {
        m.velocity = {};
        m.mover = {};
        m.source = Roam;
    } else if (dt > 0.f) {
        vec3 rate = (feet - m.at) / dt;
        rate.y = 0.f;
        // Um tranco de centímetros num quadro é correção de posição, e não corrida.
        if (const float speed = glm::length(rate); speed > 8.f) rate *= 8.f / speed;
        rate.y = std::clamp(std::remainder(yaw - m.facing, Tau) / dt, -8.f, 8.f);
        const float amount = approach(dt, 30.f, false);
        m.velocity[0] += (rate - m.velocity[0]) * amount;
        m.velocity[1] += (m.velocity[0] - m.velocity[1]) * amount;
    }
    m.at = feet;
    m.facing = yaw;
    const auto& v = m.velocity[1];
    const float s = std::sin(yaw), c = std::cos(yaw);
    return {{v.z * s - v.x * c, v.x * s + v.z * c}, v.y, motion::Tag::Idle};
}
// A base de movimento e os perfis de quem está em cena.
struct Captures {
    motion::Library library;
    motion::Profiles profiles;
    explicit Captures(const std::filesystem::path& path) : library(path), profiles(library) {}

    void advance(const Model& model, Motion& m, const motion::Intent& intent, std::string_view instance, float dt) {
        if (m.profileRevision != profiles.revision()) {
            m.profile = &profiles.find(instance, model.id);
            m.profileRevision = profiles.revision();
        }
        const float depth = intent.tag == motion::Tag::Crouch ? m.profile->depth : 0.f;
        m.low += (depth - m.low) * approach(dt, 9.f, !m.seen);
        m.jumped = m.mover.advance(library, *m.profile, intent, model.mapping->scale(), dt);
    }
};

void advanceResident(const Model& model, Motion& m, const Cue& cue, std::string_view id, Captures& captures,
                     uint32_t seed, float dt, bool snap) {
    const Actor& actor = cue.actor;
    const float response = approach(dt, 11.f, snap);
    const float targetWound = scalar(actor.hurt);
    motion::Intent intent = measure(m, actor.feet, actor.yaw, dt, snap);
    const float speed = glm::length(intent.velocity);
    m.wound += (targetWound - m.wound) * response;
    m.talk += (scalar(actor.talk) - m.talk) * approach(dt, 19.f, snap);
    // A entrada do jogo prevalece; quando zerada, pisca espontaneamente.
    const float autoBlink = spontaneousBlink(m.blinkClock, seed, dt);
    m.blink = std::max(scalar(actor.blink), autoBlink);
    m.voicePhase = std::fmod(m.voicePhase + dt, 100.f);
    // Quem foge ou treme de medo mostra isso no rosto mesmo sem humor escolhido.
    const Mood mood = cue.face.mood != Mood::Neutral ? cue.face.mood
                    : cue.imposed == RFear || cue.imposed == RShock ? Mood::Fear : Mood::Neutral;
    for (size_t i = 0; i < m.mood.size(); ++i)
        m.mood[i] += (float(i == size_t(mood)) * scalar(cue.face.amount) - m.mood[i]) * approach(dt, 5.f, snap);
    const bool hurt = m.wound > Lame || targetWound > Lame;
    int source = cue.imposed;
    if (source == Roam && !cue.march && speed < (m.source == Roam ? .06f : .15f)) {
        if (m.talk > .08f) source = RTalk;
        else if (hurt) source = RPain;
    }
    m.changed = source != m.source || (source != Roam && cue.seconds >= 0.f && cue.seconds + .02f < m.posed);
    if (m.changed) m.half = standing(source) && standing(m.source) ? Settle : 2.f * Settle;
    if (source == Roam) {
        if (cue.march) intent.velocity = {0.f, cue.march};
        intent.tag = hurt ? motion::Tag::Limp : cue.posture;
        captures.advance(model, m, intent, id, dt);
    } else {
        const Clip& clip = model.clips[source];
        float& time = m.clipTime[source];
        if (source != m.source) {
            // Sentar no banco, estados recém-carregados e quem já estava no chão começam na pose final.
            const bool down = m.source == RFall || m.source == RDie || m.source == RCarried || m.source == RSit ||
                              m.source == RSleep;
            time = snap || source == RSit || (down && (source == RFall || source == RDie)) ? clip.duration : 0.f;
        }
        time = cue.seconds >= 0.f ? cue.seconds // cursor() limita ao clipe.
             : clip.loops()       ? std::fmod(time + dt, clip.duration)
                                  : std::min(time + dt, clip.duration);
    }
    m.source = source;
    m.posed = cue.seconds;
}
// Clipe da ação; sem ele, o de andar ou o de ficar parada e, por fim, o repouso.
int creatureClip(const Model& model, const CreaturePose& pose, bool moving) {
    const std::array<std::string_view, 3> wanted{
        !pose.alive ? "morte" : !pose.action.empty() ? pose.action : moving ? "andar" : "parado",
        moving ? "andar" : "parado", "parado"};
    for (auto name : std::span{wanted}.first(pose.alive ? wanted.size() : 1))
        if (const auto clip = std::ranges::find(model.clips, name, &Clip::name); clip != model.clips.end())
            return int(clip - model.clips.begin());
    return 0;
}
void advanceCreature(const Model& model, Motion& m, const CreaturePose& pose, float dt, bool snap) {
    const float speed = seconds(pose.speed);
    const float response = approach(dt, 11.f, snap);
    m.move = std::lerp(m.move, smooth(.025f, .64f, speed), response);
    m.wound = std::lerp(m.wound, scalar(pose.hurt), response);
    m.walkPhase = wrap(m.walkPhase + dt * speed / model.stride);
    const int source = creatureClip(model, pose, speed > .025f);
    const Clip& clip = model.clips[source];
    m.changed = source != m.source || (pose.seconds >= 0.f && pose.seconds + .02f < m.posed);
    m.half = clip.loops() ? Settle : .5f * Settle; // O que acontece uma vez só precisa aparecer inteiro.
    m.source = source;
    m.posed = pose.seconds;
    float& time = m.clipTime[source];
    if (clip.stride > 0.f) time = m.walkPhase * clip.duration;
    else if (pose.seconds >= 0.f) time = pose.seconds; // cursor() limita ao clipe.
    else if (m.changed) time = !snap ? 0.f : clip.loops() ? m.walkPhase * clip.duration : clip.duration;
    else if (clip.loops()) time = std::fmod(time + dt, clip.duration);
    else time = std::min(time + dt, clip.duration);
}
void advanceBane(const Model& model, Motion& m, const BanePose& pose, Captures& captures, float dt, bool snap) {
    m.blink = spontaneousBlink(m.blinkClock, 99u, dt);
    motion::Intent intent = measure(m, pose.feet, pose.yaw, dt, snap);
    intent.tag = scalar(pose.hurt) > Lame ? motion::Tag::Limp
               : pose.crouched            ? motion::Tag::Crouch
               : pose.aiming              ? motion::Tag::Armed
                                          : motion::Tag::Idle;
    captures.advance(model, m, intent, model.id, dt);
    m.half = Settle;
    float& idle = m.clipTime[BIdle];
    idle = std::fmod(idle + dt, model.clips[BIdle].duration);
    const bool gesture = pose.action >= BaneMotion::Raise && pose.action <= BaneMotion::Reload4;
    const float aimTime = seconds(pose.aimTime);
    m.changed = false;
    if (gesture || aimTime > 0.f) {
        const int clip = gesture ? int(pose.action) - 1 : int(BRaise);
        const float time = gesture ? seconds(pose.seconds) : aimTime;
        m.changed = clip != m.upperClip || (gesture && time + .02f < m.upperTime);
        if (m.changed) m.half = .5f * Settle; // O recuo do tiro precisa aparecer.
        m.upperClip = clip;
        m.upperTime = time;
        m.upperWeight = snap ? 1.f : moveToward(m.upperWeight, 1.f, dt * 9.f);
    } else {
        m.upperWeight = snap ? 0.f : moveToward(m.upperWeight, 0.f, dt * 9.f);
    }
    if (m.carryWeight <= 0.f) m.carryTime = 0.f;
    m.carryTime = std::fmod(m.carryTime + dt, model.clips[BCarry].duration);
    m.carryWeight = snap ? float(pose.carrying) : moveToward(m.carryWeight, float(pose.carrying), dt * 5.f);
    m.grip = snap ? float(pose.armed) : moveToward(m.grip, float(pose.armed), dt * 3.f);
    m.armed = smooth(0.f, 1.f, m.grip);
}

vec3 rotationOf(quat q) {
    if (q.w < 0.f) q = -q;
    const vec3 v{q.x, q.y, q.z};
    const float n = glm::length(v);
    return n > 1e-7f ? v * (2.f * std::atan2(n, q.w) / n) : 2.f * v;
}
quat rotate(vec3 v) {
    const float angle = glm::length(v);
    if (angle < 1e-6f) return glm::normalize(quat{1.f, .5f * v.x, .5f * v.y, .5f * v.z});
    const vec3 axis = v * (std::sin(.5f * angle) / angle);
    return {std::cos(.5f * angle), axis.x, axis.y, axis.z};
}
// Mola crítica que zera `value`: exata para qualquer `dt`, sem passar do ponto.
struct Spring {
    float rate, keep, dt;
    Spring(float half, float dt) : rate(2.f * std::numbers::ln2_v<float> / half), keep(std::exp(-rate * dt)), dt(dt) {}
    template<class T> void operator()(T& value, T& speed) const {
        const T pull = speed + value * rate;
        value = (value + pull * dt) * keep;
        speed = (speed - pull * (rate * dt)) * keep;
    }
};
// Leva a pose exibida até a nova fonte sem salto de posição nem de velocidade. `compose` dá a pose da fonte há
// tantos segundos. `feet` e `yaw` entram com o lugar do corpo e saem com o exibido. Devolve quanto da troca de
// fonte ainda aparece.
float settle(Motion& m, uint32_t count, auto&& compose, Skeleton& local, vec3& feet, float& yaw, float dt, bool snap) {
    compose(0.f, local);
    float left = 0.f;
    if (snap || m.shown.size() != count) {
        m.shown.assign(local.begin(), local.begin() + count);
        m.before = m.shown;
        m.drift.assign(count, {});
        m.feetGap = {};
        m.yawGap = 0.f;
        m.since = 1e3f;
    } else {
        if (m.changed || m.jumped) {
            Skeleton past;
            compose(dt, past);
            const float now = dt > 0.f ? 1.f / dt : 0.f, then = m.step > 0.f ? 1.f / m.step : 0.f;
            for (uint32_t j = 0; j < count; ++j) {
                const Pose &shown = m.shown[j], &before = m.before[j];
                m.drift[j] = {shown.origin - past[j].origin,
                              (shown.origin - before.origin) * then - (local[j].origin - past[j].origin) * now,
                              rotationOf(shown.rotation * glm::conjugate(past[j].rotation)),
                              rotationOf(shown.rotation * glm::conjugate(before.rotation)) * then -
                                  rotationOf(local[j].rotation * glm::conjugate(past[j].rotation)) * now};
            }
        }
        if (m.changed) {
            m.feetGap = m.feet - feet;
            m.yawGap = std::remainder(m.yaw - yaw, Tau);
            m.since = 0.f;
        }
        m.since += dt;
        const Spring spring(m.half, dt);
        for (uint32_t j = 0; j < count; ++j) {
            auto& drift = m.drift[j];
            spring(drift.place, drift.placeRate);
            spring(drift.turn, drift.turnRate);
            local[j] = {local[j].origin + drift.place, glm::normalize(rotate(drift.turn) * local[j].rotation)};
        }
        left = (1.f + spring.rate * m.since) * std::exp(-spring.rate * m.since);
        feet += m.feetGap * left;
        yaw += m.yawGap * left;
        if (dt > 0.f) {
            m.before.swap(m.shown);
            m.step = dt;
        }
        std::copy_n(local.begin(), count, m.shown.begin());
    }
    m.feet = feet;
    m.yaw = yaw;
    m.seen = true;
    return left;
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
vec3 frontOf(const Model& model, std::span<const Pose> world) {
    return world[model.hips].rotation * glm::quat_cast(model.bones[model.hips].bind.basis) * Forward;
}
// A pose da base `ago` segundos atrás, vestida no corpo e já com as pernas fechadas.
void roam(const Model& model, const motion::Library& library, const Motion& m, float ago, Skeleton& local,
          Skeleton& world) {
    motion::Pose pose;
    vec3 hips;
    m.mover.sample(library, ago, pose, hips);
    std::array<quat, MaxBones> turned;
    auto target = model.mapping->apply(library, pose, hips, m.mover.stretch(), m.mover.heading(), turned);
    target.hips.y -= m.low * model.mapping->scale();
    for (uint32_t j : model.order) {
        const int32_t parent = model.bones[j].parent;
        world[j] = {j == model.hips ? target.hips
                    : parent >= 0   ? world[parent].origin + world[parent].rotation * model.rest[j].origin
                                    : model.rest[j].origin, turned[j]};
    }
    const vec3 front = frontOf(model, world);
    for (size_t i = 0; i < model.legs.size(); ++i) {
        const auto& limb = model.legs[i].limb;
        reach(limb, world, {target.ankles[i], world[limb.joints[2]].rotation}, front);
    }
    for (uint32_t j = 0; j < model.joints; ++j) {
        const int32_t parent = model.bones[j].parent;
        if (parent < 0) { local[j] = world[j]; continue; }
        const quat inverse = glm::conjugate(world[parent].rotation);
        local[j] = {inverse * (world[j].origin - world[parent].origin), glm::normalize(inverse * world[j].rotation)};
    }
}
vec2 flat(vec3 v) { return {v.x, v.z}; }
// Perto da perna esticada, um nada de distância dobraria o joelho de repente: o fim do curso é gradual.
Pose within(const Leg& leg, vec3 hip, Pose foot) {
    const float from = .96f * leg.length, rest = .035f * leg.length;
    const vec3 along = foot.origin - hip;
    const float distance = glm::length(along);
    if (distance > from)
        foot.origin = hip + along * ((from - rest * std::expm1((from - distance) / rest)) / distance);
    return foot;
}
// Longe demais para o pé plano, o calcanhar sobe em torno da ponta, que não sai do lugar.
Pose tiptoe(const Leg& leg, vec3 hip, Pose foot, float amount) {
    const float excess = glm::distance(hip, foot.origin) - Reach * leg.length;
    if (amount <= 0.f || excess <= 0.f) return foot;
    const vec3 along = foot.rotation * glm::conjugate(leg.rest) * Forward;
    const vec3 axis = unit(glm::cross(Up, along), Right);
    // Só o pé que ficou para trás: no da frente, erguer o calcanhar afastaria o tornozelo do quadril.
    amount *= smooth(0.f, .25f * leg.length, glm::dot(hip - foot.origin, glm::cross(axis, Up)));
    // Com o pé já inclinado pela captura, sobra menos para subir.
    const float most = std::max(0.f, .8f - std::asin(std::clamp(-along.y, 0.f, 1.f)));
    const quat pitch = glm::angleAxis(amount * std::min(10.f * excess, most), axis);
    const vec3 toe = foot.origin + foot.rotation * leg.sole[1];
    return {toe + pitch * (foot.origin - toe), pitch * foot.rotation};
}
// Segura no mundo o ponto da sola que toca o chão. `foot` é a pose do pé no espaço do corpo e sai corrigida;
// `busy` diz que o outro pé está dando um passo; `alone`, que ele está no ar; `far`, quanto o pé pode se afastar da pose, e `reach`, do quadril.
// Devolve a altura do passo em curso.
float hold(const Leg& leg, Foothold& h, Pose& foot, vec3 feet, float yaw, vec3 hip, float far, float reach,
           bool contact, bool busy, bool alone, float dt, bool snap) {
    constexpr float Twisted = .6f, StepTime = .28f, StepHeight = .045f;
    constexpr float Landed = 2.f, Alone = 2.f; // m/s com que o pé já conta como pousado; folga de quem é o único apoio.
    const quat facing = glm::angleAxis(yaw, Up);
    const quat delta = foot.rotation * glm::conjugate(leg.rest);
    const float heading = yaw + 2.f * std::atan2(delta.y, delta.w);
    const float twist = std::remainder(heading - h.heading, Tau);
    h.heading = heading;
    if (h.held && !snap) h.turn -= twist;
    const auto place = [&] {
        const quat turned = facing * glm::angleAxis(h.turn, Up) * foot.rotation;
        const vec2 ankle = flat(feet + facing * foot.origin);
        return std::array{ankle + flat(turned * leg.sole[0]), ankle + flat(turned * leg.sole[1])};
    };
    const auto sole = place();
    const Spring spring(Settle, dt);
    // A captura dá o contato um instante antes de o pé parar: travá-lo ainda em movimento o deixaria para trás.
    const bool still = std::min(glm::distance(sole[0], h.sole[0]), glm::distance(sole[1], h.sole[1])) <= Landed * dt;
    if (snap) {
        h.held = contact;
        h.gap = h.gapRate = {};
        h.turn = h.turnRate = 0.f;
        h.step = -1.f;
    } else if (h.held) {
        // O apoio rola do calcanhar para a ponta: vale o ponto mais baixo, ou os dois com a sola plana.
        const float tilt = (foot.rotation * leg.sole[0]).y - (foot.rotation * leg.sole[1]).y;
        const float toe = smooth(-.012f, .012f, tilt);
        const vec2 slid = glm::mix(sole[0] - h.sole[0], sole[1] - h.sole[1], toe);
        const vec2 before = h.gap;
        h.gap -= slid;
        if (dt > 0.f) {
            h.gapRate = (h.gap - before) / dt;
            if (const float speed = glm::length(h.gapRate); speed > 1.f) h.gapRate /= speed;
            h.turnRate = std::clamp(-twist / dt, -3.f, 3.f);
        }
        if (alone) far *= Alone; // Sozinho no chão ele aguenta mais: um passo deixaria o corpo no ar.
        const bool strained = glm::dot(h.gap, h.gap) > far * far || std::abs(h.turn) > Twisted;
        // Fora do alcance da perna, o corpo já passou: o pé vai atrás dele, em vez de puxar o quadril para baixo.
        const float away = glm::length(flat(facing * (foot.origin - hip)) + h.gap);
        const bool late = away > reach && away > h.away;
        h.away = away;
        if (!contact || (late && busy)) h.held = false;
        else if (late || (strained && !busy)) {
            h.held = false;
            h.step = 0.f;
        }
    } else {
        spring(h.gap, h.gapRate);
        spring(h.turn, h.turnRate);
        const bool stepped = h.step >= 0.f && (h.step += dt / StepTime) >= 1.f;
        if (stepped) h.step = -1.f;
        if (contact && still && h.step < 0.f && (!h.touching || stepped || glm::dot(h.gap, h.gap) < 1e-4f)) {
            h.held = true;
            h.away = std::numeric_limits<float>::infinity();
        }
    }
    h.touching = contact && (h.touching || h.held);
    h.sole = place();
    foot.origin += glm::conjugate(facing) * vec3{h.gap.x, 0.f, h.gap.y};
    foot.rotation = glm::normalize(glm::angleAxis(h.turn, Up) * foot.rotation);
    return h.step >= 0.f ? StepHeight * std::sin(std::numbers::pi_v<float> * h.step) : 0.f;
}
// Trava os pés apoiados, assenta cada um no piso que há sob ele e desce o quadril até as pernas alcançarem.
// `anchored`: o corpo sai do lugar com os próprios pés.
void stand(const Model& model, Motion& m, std::span<Pose> world, vec3 feet, float yaw, const Ground& ground,
           bool upright, bool anchored, float dt, bool snap) {
    m.footing = snap ? float(upright) : moveToward(m.footing, float(upright), dt / (3.f * Settle));
    if (m.footing <= 0.f) {
        m.footholds = {};
        for (auto& h : m.footholds) h.ground = h.level = feet.y;
        m.sink = 0.f;
        return;
    }
    vec2 contact = m.mover.contact();
    if (m.source != Roam && !model.clips[m.source].contact.empty()) {
        const auto& clip = model.clips[m.source];
        const Cursor at = cursor(clip, m.clipTime[m.source]);
        const auto &a = clip.contact[at.frame], &b = clip.contact[at.frame + 1];
        contact = {std::lerp(a[0], b[0], at.amount), std::lerp(a[1], b[1], at.amount)};
    }
    std::array<Pose, 2> target{};
    float sink = 0.f;
    for (size_t i = 0; i < model.legs.size(); ++i) {
        const auto& leg = model.legs[i];
        auto& h = m.footholds[i];
        Pose& foot = target[i] = world[leg.limb.joints[2]];
        const bool down = anchored && upright && contact[int(i)] > .5f;
        h.plant += (contact[int(i)] - h.plant) * approach(dt, 30.f, snap);
        const float plant = h.plant;
        // O pé quase plano assenta; o que já rolou para a ponta ou chega de calcanhar conserva a inclinação.
        const quat sole = level(foot.rotation, leg.rest);
        const float tilt = 2.f * std::acos(std::min(1.f, std::abs(glm::dot(sole, foot.rotation))));
        foot.rotation = blend(foot.rotation, sole, plant * m.footing * (1.f - smooth(.2f, .5f, tilt)));
        const vec3 hip = world[leg.limb.joints[0]].origin;
        const float reachable = Reach * leg.length;
        // Quanto o quadril pode descer por causa deste pé: pouco no plano, e o desnível de um degrau.
        float tread = h.level - feet.y;
        const float give = Give - std::min(0.f, tread);
        const bool arrived = !h.held;
        const float raise = .6f * std::max(0.f, (leg.rest * leg.sole[1]).z); // O que o calcanhar erguido alcança a mais.
        const float tall = hip.y - give - raise - (foot.origin.y - bottom(leg, foot) + model.floor + tread);
        const float arc = hold(leg, h, foot, feet, yaw, hip, m.source == Roam ? .12f : .06f,
                               std::sqrt(std::max(0.f, reachable * reachable - tall * tall)), down,
                               m.footholds[1 - i].step >= 0.f, contact[int(1 - i)] <= .5f, dt, snap);
        // O piso é o da sola, não o do tornozelo, que avança com a ponta parada: num degrau, vale o ponto mais alto.
        const auto under = [&](vec2 p) { return ground({p.x, feet.y, p.y}); };
        if (!h.held || arrived || snap) h.ground = ground ? std::max(under(h.sole[0]), under(h.sole[1])) : feet.y;
        h.level += (h.ground - h.level) * approach(dt, 16.f, snap);
        tread = h.level - feet.y;
        const float clearance = bottom(leg, foot) - model.floor;
        // Em balanço a ponta não atravessa o piso; apoiado, o pé encosta nele.
        const float lift = m.footing * (tread + arc - (clearance > 0.f ? clearance * plant : clearance));
        foot.origin.y += lift;
        sink = std::min(sink, std::max(lift, -give) * plant);
        // Longe demais para a perna, o quadril desce.
        const float away = glm::distance(flat(hip), flat(foot.origin));
        const float height = std::sqrt(std::max(0.f, reachable * reachable - away * away));
        sink = std::min(sink, std::max(foot.origin.y + height - hip.y, -give) * plant * m.footing);
    }
    m.sink += (std::max(sink, -.25f) - m.sink) * approach(dt, 12.f, snap);
    for (uint32_t j = 0; j < model.joints; ++j) world[j].origin.y += m.sink;
    // O joelho dobra para a frente do quadril, inclusive com o corpo no chão.
    const vec3 front = frontOf(model, world);
    for (size_t i = 0; i < model.legs.size(); ++i) {
        const auto& leg = model.legs[i];
        const vec3 hip = world[leg.limb.joints[0]].origin;
        reach(leg.limb, world, within(leg, hip, tiptoe(leg, hip, target[i], m.footholds[i].plant * m.footing)), front);
    }
}

Transform stretched(const Stretch& value, const Transform& bind) {
    const vec3 d = value[0], s = value[1];
    const mat3 stretch{{d.x, s.x, s.y}, {s.x, d.y, s.z}, {s.y, s.z, d.z}};
    return {stretch * bind.basis, stretch * bind.origin};
}
Transform skinTransform(const Pose& world, const Transform& inverseBind, const mat3& actorRotation) {
    const mat3 basis = actorRotation * glm::mat3_cast(world.rotation);
    return {basis * inverseBind.basis, basis * inverseBind.origin + actorRotation * world.origin};
}

float draw(uint32_t value) { // Sorteio repetível de 0 a 1.
    value = value * 747796405u + 2891336453u;
    value = ((value >> ((value >> 28u) + 4u)) ^ value) * 277803737u;
    return float(((value >> 22u) ^ value) & 0xFFFFu) / 65535.f;
}
// Vira a cabeça e os olhos para `target`, no espaço do corpo; sem ele, os olhos passeiam. Devolve quanto a íris
// anda sobre o olho e põe as pálpebras em `face`.
vec3 look(const Model& model, Attention& a, std::span<Pose> world, std::optional<vec3> target, bool awake, uint32_t seed,
          Expression& face, float dt, bool snap) {
    constexpr vec2 Turned{.95f, .38f}, Rolled{.40f, .26f}; // Até onde vão a cabeça e os olhos.
    auto& head = world[model.head];
    const quat rest = glm::quat_cast(model.bones[model.head].bind.basis);
    const vec3 between = model.eyes.value_or(vec3{0.f});
    const auto bearing = [&](vec3 to) {
        const quat front = head.rotation * rest;
        const vec3 d = unit(glm::conjugate(front) * (to - head.origin - front * between), Forward);
        return vec2{std::atan2(d.x, d.z), std::asin(std::clamp(d.y, -1.f, 1.f))};
    };
    vec2 goal{};
    if (target) {
        const vec2 to = bearing(*target);
        // Quem está atrás não é visto; até o limite do pescoço, a cabeça faz a maior parte do giro.
        if (!awake || std::abs(to.x) > 1.9f) target.reset();
        else {
            const vec2 past = glm::max(glm::abs(to) - vec2{.10f, .06f}, 0.f);
            goal = glm::min(past * vec2{.8f, .65f}, Turned) * glm::sign(to);
        }
    }
    vec2 gap = snap ? vec2{} : a.head - goal;
    if (snap) a.headRate = {};
    else Spring(.15f, dt)(gap, a.headRate);
    a.head = goal + gap;
    if (glm::dot(a.head, a.head) > 1e-8f) {
        const float share = model.nape[0].empty() ? 1.f : .5f;
        for (size_t part = 0; part < model.nape.size(); ++part) {
            const auto& moved = model.nape[part];
            if (moved.empty()) continue;
            const quat front = head.rotation * rest;
            const quat turned = front * glm::angleAxis(a.head.x * share, Up) * glm::angleAxis(-a.head.y * share, Right) *
                                glm::conjugate(front);
            const vec3 pivot = world[part ? model.head : uint32_t(model.bones[model.head].parent)].origin;
            for (uint32_t j : moved)
                world[j] = {pivot + turned * (world[j].origin - pivot), glm::normalize(turned * world[j].rotation)};
        }
    }
    if (!model.eyes) return vec3{0.f};
    if ((a.wait -= dt) <= 0.f || snap) {
        const uint32_t turn = (++a.turns * 4u) ^ (seed * 7919u);
        const vec2 wide = target ? vec2{.035f, .02f} : vec2{.30f, .10f};
        a.glance = (vec2{draw(turn), draw(turn + 1)} * 2.f - 1.f) * wide;
        a.wait = target ? .35f + 1.1f * draw(turn + 2) : .9f + 2.4f * draw(turn + 2);
    }
    const vec2 aim = !awake ? vec2{} : glm::clamp((target ? bearing(*target) : vec2{}) + a.glance, -Rolled, Rolled);
    a.eyes += (aim - a.eyes) * approach(dt, 38.f, snap);
    face[size_t(Shape::LookUp)] = scalar(a.eyes.y / Rolled.y);
    face[size_t(Shape::LookDown)] = scalar(-a.eyes.y / Rolled.y);
    return head.rotation * rest * vec3{std::sin(a.eyes.x), std::sin(a.eyes.y), 0.f} * EyeRadius;
}

// A marca nas medidas do corpo; vazia se ele não tem onde a pôr.
std::optional<Marking> marked(const Model& model, const Mark& mark) {
    const float amount = scalar(mark.amount);
    if (amount == 0.f) return std::nullopt;
    Marking out{};
    out.radius = 1.f;
    out.amount = std::sqrt(amount);
    out.kind = uint32_t(mark.kind);
    out.shape = Marking::Whole;
    out.age = scalar(mark.age);
    out.middle = model.middle;
    out.scale = model.scale;
    if (!mark.species.empty()) {
        const auto part = std::ranges::find(model.parts, mark.species, &Part::id);
        if (part == model.parts.end()) return std::nullopt;
        for (const auto [joint, anchor] : part->joints) out.joints[joint / 32] |= 1u << joint % 32;
        return out;
    }
    const auto& site = model.sites[size_t(mark.part)];
    if (!site || !std::isfinite(mark.radius) || mark.radius <= 0.f) return std::nullopt;
    const vec3 axis = unit(site->to - site->from, Up);
    const bool band = mark.kind == MarkKind::Dressing;
    out.at = glm::mix(site->from, site->to, scalar(mark.along));
    out.radius = mark.radius;
    out.shape = band ? Marking::Band : Marking::Spot;
    out.joints = band ? site->only : site->near;
    // O lado vale com os braços caídos, qualquer que seja a pose de repouso.
    const bool upward = mark.part == BodyPart::Head || mark.part == BodyPart::Torso;
    const std::array sides{Forward, -Forward, -model.toRight, model.toRight};
    out.toward = band ? axis : turn(upward ? Up : -Up, axis) * sides[size_t(mark.side)];
    return out;
}

// Corpos do quadro, na ordem de desenho.
struct Crowd {
    std::vector<ActorBody> bodies;
    // As marcas de um corpo vêm antes das juntas dele.
    std::vector<glm::mat3x4> palette;
    uint32_t vertices{}, morphs{};

    void clear() {
        bodies.clear();
        palette.clear();
        vertices = 0;
    }
    void add(const Model& model, const void* id, const Lod& mesh, const Expression& expression, vec3 origin,
             std::span<const Transform> skin, std::span<const Mark> marks, float collapse = 1.f, vec3 gaze = {},
             vec3 surface = vec3{1.f}) {
        const auto byte = [](float v) { return uint32_t(std::lround(scalar(.5f * v) * 255.f)); };
        uint32_t count = 0;
        for (const auto& mark : marks.first(std::min(marks.size(), MaxMarks)))
            if (const auto marking = marked(model, mark)) {
                const size_t at = palette.size();
                palette.resize(at + 2);
                std::memcpy(&palette[at], &*marking, sizeof(Marking));
                ++count;
            }
        ActorBody body{{mesh.source, mesh.count, vertices, uint32_t(palette.size()), origin, collapse, gaze, morphs,
                        expression, byte(surface.x) | byte(surface.y) << 8u | byte(surface.z) << 16u | count << 24u},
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
        body.id = id;
        bodies.push_back(body);
        vertices += mesh.count;
    }
};

// Como o rosto cai: criatura mantém a expressão; gente fecha o olho de vez se morreu, aos poucos se não.
Expression fallenFace(const Model& model, Motion& m, bool dead, float dt) {
    if (model.kind == KindCreature) return m.expression;
    m.blink += ((dead ? .88f : .72f) - m.blink) * approach(dt, 8.f, false);
    Expression expression{};
    expression[size_t(Shape::Blink)] = m.blink;
    return expression;
}

// Recolhe as partes que saíram do corpo à âncora delas; `at` dá onde está uma junta.
void gather(const Model& model, std::span<const std::string_view> lost, std::span<Transform> transforms, auto&& at) {
    if (lost.empty()) return;
    // As juntas vêm do pai para o filho: entre duas partes perdidas, vale a âncora mais alta.
    std::array<uint8_t, MaxBones> anchor;
    anchor.fill(MaxBones);
    for (auto id : lost)
        if (const auto part = std::ranges::find(model.parts, id, &Part::id); part != model.parts.end())
            for (const auto [joint, to] : part->joints) anchor[joint] = std::min(anchor[joint], to);
    for (uint32_t j = 0; j < transforms.size(); ++j)
        if (anchor[j] != MaxBones) transforms[j] = {mat3{0.f}, at(anchor[j])};
}

// Transformação de repouso de uma junta, com o alongamento que ela tem agora.
Transform shownBind(const Model& model, const Motion& m, uint32_t j) {
    const Transform& bind = model.bones[j].bind;
    return m.stretched.size() == model.joints ? stretched(m.stretched[j], bind) : bind;
}

// Um corpo que a queda física conduz: a pose vem pronta, no mundo. Solto, volta à animação de onde está.
void drawFallen(const Model& model, Motion& m, std::span<const ragdoll::Pose> pose,
                std::span<const std::string_view> lost, vec3 feet, const quat& facing, float yaw,
                const Expression& expression, vec3 surface, std::span<const Mark> marks, const Lod& mesh, Crowd& out) {
    const vec3 origin = pose[model.mapping ? model.hips : model.order.front()].origin;
    std::array<Transform, MaxBones> transforms{};
    for (uint32_t j = 0; j < model.joints; ++j)
        transforms[j] = skinTransform({pose[j].origin - origin, pose[j].rotation}, shownBind(model, m, j), mat3{1.f});
    const auto skin = std::span{transforms}.first(model.joints);
    gather(model, lost, skin, [&](uint32_t j) { return pose[j].origin - origin; });
    const quat back = glm::conjugate(facing);
    const vec3 floor = feet - Up * model.floor;
    m.shown.assign(model.channels, {vec3{0.f}, quat{1.f, 0.f, 0.f, 0.f}});
    for (uint32_t j = 0; j < model.joints; ++j) {
        const int32_t parent = model.bones[j].parent;
        const quat inverse = parent < 0 ? back : glm::conjugate(pose[size_t(parent)].rotation);
        m.shown[j] = {inverse * (pose[j].origin - (parent < 0 ? floor : pose[size_t(parent)].origin)),
                      glm::normalize(inverse * pose[j].rotation)};
    }
    m.before = m.shown;
    m.drift.assign(model.channels, {});
    m.footholds = {};
    m.velocity = {};
    m.sink = m.footing = 0.f;
    m.source = Fallen;
    m.sight.reset();
    m.seen = true;
    m.at = m.feet = feet;
    m.facing = m.yaw = yaw;
    out.add(model, &m, mesh, expression, origin, skin, marks, 1.f, {}, surface);
}

void drawCreature(const Model& model, Motion& m, const CreaturePose& pose, vec3 feet, const motion::Library& library,
                  const Ground& ground, const Lod& mesh, Crowd& out, float dt, bool snap) {
    // Pela base de movimento, rosto e malha ficam como no repouso.
    const bool roams = m.source == Roam;
    const auto& clip = model.clips[roams ? 0 : m.source];
    const float time = roams ? 0.f : m.clipTime[m.source];
    const Cursor at = cursor(clip, time);
    Skeleton local{}, world{};
    Expression expression{};
    if (!clip.expression.empty())
        for (size_t i = 0; i < Shapes; ++i)
            expression[i] = std::lerp(clip.expression[at.frame][i], clip.expression[at.frame + 1][i], at.amount);
    float height = 1.f;
    if (m.source == 0) {
        // Sem clipe, as duas primeiras formas da malha esticam e recolhem o corpo.
        const float stroke = std::sin(Tau * m.walkPhase) * m.move;
        const float reach = pose.alive ? std::max(0.f, stroke) * (1.f - m.wound) : 0.f;
        const float pull = pose.alive ? std::lerp(std::max(0.f, -stroke), .94f, m.wound) : .72f;
        expression[0] = std::min(expression[0] + reach, 1.f);
        expression[1] = std::min(expression[1] + pull, 1.f);
        if (!pose.alive) height = .28f;
    }
    // Quem chama conduz o corpo: só a pose se ajeita aos poucos, não o lugar.
    m.feet = feet;
    m.yaw = 0.f;
    float yaw = 0.f;
    const float fresh = settle(m, model.joints, [&](float ago, Skeleton& out) {
        if (roams) roam(model, library, m, ago, out, world);
        else sampleLocal(model, clip, time - ago, out);
    }, local, feet, yaw, dt, snap);
    auto ease = [&]<class T>(T& shown, T& gap, T& value) {
        if (snap) gap = T{0.f};
        else if (m.changed) gap = shown - value;
        value += gap * fresh;
        shown = value;
    };
    for (size_t i = 0; i < Shapes; ++i) ease(m.expression[i], m.expressionGap[i], expression[i]);
    solveWorld(model, local, world);

    const float norm = glm::dot(pose.orientation, pose.orientation);
    const quat orientation = std::isfinite(norm) && norm > 1e-6f ? pose.orientation * (1.f / std::sqrt(norm))
                                                                 : quat{1.f, 0.f, 0.f, 0.f};
    if (model.mapping) {
        const vec3 front = orientation * Forward;
        stand(model, m, world, feet, std::atan2(front.x, front.z), ground, roams, true, dt, snap);
    }
    const mat3 facing = glm::mat3_cast(orientation);
    std::array<Transform, MaxBones> transforms{};
    if (model.stretches) {
        m.stretched.resize(model.joints, Unstretched);
        m.stretchGap.resize(model.joints, Stretch{0.f});
    }
    for (uint32_t j = 0; j < model.joints; ++j) {
        Transform bind = model.bones[j].bind;
        if (model.stretches) {
            Stretch value = Unstretched;
            if (!clip.stretch.empty()) {
                const auto* frame = &clip.stretch[at.frame * model.joints + j];
                value = frame[0] + (frame[model.joints] - frame[0]) * at.amount;
            }
            ease(m.stretched[j], m.stretchGap[j], value);
            bind = stretched(value, bind);
        }
        transforms[j] = skinTransform(world[j], bind, facing);
    }
    gather(model, pose.lost, std::span{transforms}.first(model.joints),
           [&](uint32_t j) { return facing * world[j].origin; });
    out.add(model, &m, mesh, expression, feet - facing * Up * (model.floor * height),
            std::span{transforms}.first(model.joints), pose.marks, height);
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
void drawResident(const Model& model, Motion& m, const Cue& cue, const motion::Library& library, const Ground& ground,
                  const Lod& mesh, Crowd& out, uint32_t seed, float dt, bool snap) {
    const Actor& actor = cue.actor;
    Skeleton local{}, world{};
    vec3 feet = actor.feet;
    float yaw = actor.yaw;
    settle(m, model.channels, [&](float ago, Skeleton& out) {
        if (m.source == Roam) return roam(model, library, m, ago, out, world);
        sampleLocal(model, model.clips[m.source], m.clipTime[m.source] - ago, out);
        lower(model, m.source, cue.seat, out);
    }, local, feet, yaw, dt, snap);
    solveWorld(model, local, world);
    stand(model, m, world, feet, yaw, ground, standing(m.source), !cue.march, dt, snap);
    const quat facing = glm::angleAxis(yaw, Up);
    const vec3 origin = feet - Up * model.floor;
    Expression expression{};
    // Dormindo, carregado ou caído, ninguém acompanha quem passa.
    const bool limp = m.source == RSleep || m.source == RCarried || m.source == RFall || m.source == RDie;
    std::optional<vec3> target;
    if (cue.target && cue.face.gaze != Gaze::Ahead) {
        const float distance = glm::distance(*cue.target, origin + facing * world[model.head].origin);
        const float range = cue.face.gaze == Gaze::Player ? 14.f : m.talk > .08f ? 6.f : 3.2f;
        if (distance > .25f && distance < range) target = glm::conjugate(facing) * (*cue.target - origin);
    }
    const vec3 gaze = facing * look(model, m.attention, world, target, actor.alive && !limp, seed, expression, dt, snap);
    m.sight.reset();
    if (model.eyes) {
        const auto& head = world[model.head];
        const quat front = head.rotation * glm::quat_cast(model.bones[model.head].bind.basis);
        m.sight = origin + facing * (head.origin + front * *model.eyes);
    }
    const mat3 turned = glm::mat3_cast(facing);
    std::array<Transform, MaxBones> transforms{};
    for (uint32_t j = 0; j < model.joints; ++j)
        transforms[j] = skinTransform(world[j], model.bones[j].bind, turned);
    const auto shape = [&](Shape s) -> float& { return expression[size_t(s)]; };
    if (actor.alive) {
        // Envelope silábico suave guiado por talk, evitando boca travada aberta.
        const float t = m.voicePhase;
        const float env = std::clamp(0.5f + 0.35f * std::sin(t * 13.7f) +
                                     0.25f * std::sin(t * 21.3f + 1.3f), 0.f, 1.f);
        shape(Shape::Talk) = m.talk * (.10f + .48f * env); // Aberta por inteiro, a boca parece gritar.
        shape(Shape::Round) = m.talk * (1.f - .8f * env) * scalar(.20f + .40f * std::sin(t * 8.3f + .7f));
        shape(Shape::Blink) = limp ? (m.source == RSleep ? 1.f : .72f) : std::max(m.blink, .28f * m.wound);
        shape(Shape::Pain) = std::max(m.wound, m.mood[size_t(Mood::Pain)]);
        shape(Shape::Fear) = m.mood[size_t(Mood::Fear)];
        shape(Shape::Anger) = m.mood[size_t(Mood::Anger)];
        shape(Shape::Joy) = m.mood[size_t(Mood::Joy)];
    } else {
        shape(Shape::Blink) = .88f;
    }
    out.add(model, &m, mesh, expression, origin, std::span{transforms}.first(model.joints), actor.marks, 1.f, gaze,
            cue.face.surface);
}

// Com a arma nas mãos, tronco e braços vêm do repouso ou do gesto, com um resto do balanço da captura; as pernas e o
// quadril são dela.
void arm(const Model& model, const Motion& m, float ago, Skeleton& local, const Skeleton& world) {
    Skeleton held, overlay, still;
    const auto& idle = model.clips[BIdle];
    sampleLocal(model, idle, m.clipTime[BIdle] - ago, held);
    if (m.upperWeight > 1e-4f) {
        sampleLocal(model, model.clips[m.upperClip], m.upperTime - ago, overlay);
        for (uint32_t j = 0; j < model.channels; ++j)
            held[j] = blendPose(held[j], overlay[j], m.upperWeight); // A arma desliza no tronco.
    }
    solveWorld(model, held, still);
    std::array<quat, MaxBones> turned;
    for (uint32_t j : model.order) {
        const int32_t parent = model.bones[j].parent;
        turned[j] = world[j].rotation;
        if (!model.spineMask[j] || parent < 0) continue;
        const float sway = model.sway[j] * (1.f - .8f * m.upperWeight);
        const bool trunk = model.sway[j] > 0.f || j == model.spine;
        const quat steady = trunk ? glm::conjugate(turned[parent]) * blend(still[j].rotation, world[j].rotation, sway)
                                  : held[j].rotation;
        local[j] = blendPose(local[j], {held[j].origin, steady}, m.armed);
        turned[j] = turned[parent] * local[j].rotation;
    }
    std::copy(held.begin() + model.joints, held.begin() + model.channels, local.begin() + model.joints);
    if (m.carryWeight > 1e-4f) {
        const auto& clip = model.clips[BCarry];
        const uint32_t j = model.arms[0].joints[0];
        const Pose pair = sample(clip, cursor(clip, m.carryTime - ago), j, model.channels);
        local[j].rotation = blend(local[j].rotation, pair.rotation, m.carryWeight);
    }
}
void drawBane(const Model& model, Motion& m, const BanePose& bane, const motion::Library& library, const Ground& ground,
              const Lod& mesh, Crowd& out, float dt, bool snap) {
    Skeleton local{}, world{};
    vec3 feet = bane.feet;
    float yaw = bane.yaw;
    m.feet = feet; // A câmera acompanha o corpo: só a pose se ajeita aos poucos, não o lugar.
    m.yaw = yaw;
    settle(m, model.channels, [&](float ago, Skeleton& out) {
        roam(model, library, m, ago, out, world);
        arm(model, m, ago, out, world);
    }, local, feet, yaw, dt, snap);
    solveWorld(model, local, world);
    const float aimFactor = std::min(seconds(bane.aimTime) / .55f, 1.f);
    const float pitch = std::isfinite(bane.pitch) ? std::clamp(bane.pitch, -HalfPi, HalfPi) * aimFactor : 0.f;
    const vec2 lean = std::isfinite(bane.lean.x + bane.lean.y) ? bane.lean : vec2{};
    if (pitch != 0.f || lean != vec2{}) {
        // Pitch do chamador é positivo para cima (convenção nativa de view.forward), escalado
        // pelo fator de mira; rotação mundial em torno do lado direito, após as camadas:
        // em GLB nativo +X é a direita e -pitch sobe a frente +Z.
        quat delta = glm::angleAxis(lean.y - pitch, Right);
        if (lean.x != 0.f) delta = delta * glm::angleAxis(-lean.x, Forward);
        delta = glm::normalize(delta);
        const vec3 pivot = world[model.spine].origin;
        for (uint32_t j = 0; j < model.joints; ++j) {
            if (!model.spineMask[j]) continue;
            auto& p = world[j];
            p.origin = pivot + delta * (p.origin - pivot);
            p.rotation = glm::normalize(delta * p.rotation);
        }
    }
    stand(model, m, world, feet, yaw, ground, true, true, dt, snap);
    // As misturas afastam as mãos da arma; cada uma volta à pegada que os clipes dão a ela.
    const Pose weapon = world[model.weapon];
    const vec3 elbows = -Up - .5f * frontOf(model, world); // Com o braço caído, só para baixo não diria o lado.
    for (size_t i = 0; i < model.arms.size(); ++i) {
        const Pose& grip = local[model.joints + i];
        const Pose held{weapon.origin + weapon.rotation * grip.origin, weapon.rotation * grip.rotation};
        // Ao empunhar, a mão só se prende à arma quando já está perto; o braço de apoio a solta para carregar.
        const float hold = smooth(.5f, 1.f, m.armed) * (i ? 1.f : 1.f - m.carryWeight);
        if (hold > 0.f) reach(model.arms[i], world, blendPose(world[model.arms[i].joints[2]], held, hold), elbows);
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
    Expression expression{};
    expression[size_t(Shape::Blink)] = m.blink;
    out.add(model, &m, mesh, expression, feet - Up * model.floor, std::span{transforms}.first(model.joints), bane.marks);
}
// Cada corpo respira, fala e pisca fora de compasso com os outros.
Motion enter(const Model& model, size_t index) {
    Motion m;
    if (model.kind == KindCreature) {
        m.walkPhase = wrap(.37f * float(index));
        return m;
    }
    m.voicePhase = .23f * float(index);
    m.blinkClock = .75f * float(index);
    return m;
}
}

struct Actors::Data {
    struct Hash : std::hash<std::string_view> { using is_transparent = void; };
    template<class T> using ById = std::unordered_map<std::string, T, Hash, std::equal_to<>>;

    std::vector<Model> models;
    std::vector<CharacterInfo> characterInfos;
    std::vector<size_t> characterModels;
    ById<size_t> byId;
    ById<size_t> charInfoById;
    std::optional<size_t> castCreature; // A que ocupa o slot da criatura no estado.
    std::optional<size_t> playerModel;
    std::optional<Captures> captures;
    // Personagens postos na planta e criaturas: o mesmo modelo pode aparecer várias vezes.
    struct Placed { size_t model; uint32_t seed; Motion motion; };
    ById<Placed> placed;
    Ground ground;
    const ragdoll::Falls* falls{};
    std::vector<std::byte> meshes;
    std::vector<uint32_t> indices;
    Crowd crowd;
    std::vector<const Lod*> posed, layout; // Malhas do quadro atual e as que geraram `indices`.
    struct Candidate {
        const PlacedActor* person; // Nulo em quem veio de `creatures`.
        CreaturePose creature;
        std::string_view id;
        size_t modelIndex;
        vec3 feet;
        float dist2;
        int lod; // -1 = fora do orçamento
    };
    std::vector<Candidate> list; // Quem disputa os buffers neste quadro.
    struct Textures { std::filesystem::path path; uint64_t start; std::vector<uint8_t> used; };
    std::vector<Textures> textures; // Um arquivo por pacote; só as camadas em uso vão para a GPU.
    uint32_t layers{};
    vec3 onlooker{}; // Os olhos de quem joga, no mundo.
    uint32_t maxVertices{}, indexCount{};
    uint64_t indexRevision{};
    // A pose da queda de `id`, vazia se ele não caiu ou se a pose não casa com o modelo.
    std::span<const ragdoll::Pose> fallen(std::string_view id, const Model& model) const {
        const auto pose = falls ? falls->pose(id) : std::span<const ragdoll::Pose>{};
        return pose.size() == model.joints ? pose : std::span<const ragdoll::Pose>{};
    }
    void perform(const GameState&, vec3 viewer, float dt);
    void perform(std::span<const PlacedActor>, std::span<const CreaturePose>, vec3 viewer, float dt,
                 size_t reservedVertices, size_t reservedIndices);
    void act(const Model&, Motion&, const CreaturePose&, std::string_view id, vec3 feet, const Lod&, float dt, bool snap);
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

Actors::Actors(const std::filesystem::path& package, std::span<const std::filesystem::path> species)
    : data(std::make_unique<Data>()) {
    std::vector<Package> packages;
    packages.reserve(1 + species.size());
    packages.emplace_back(package, false);
    for (const auto& path : species) packages.emplace_back(path, true);
    data->captures.emplace(package.parent_path() / "movimento.vig");
    struct Origin { Package* package; size_t index; };
    std::vector<Origin> origins;
    for (auto& from : packages)
        for (size_t i = 0; i < from.models.size(); ++i) {
            const auto [at, added] = data->byId.try_emplace(from.models[i].id, origins.size());
            if (added) {
                if (!data->castCreature && from.models[i].kind == KindCreature && &from == packages.data())
                    data->castCreature = origins.size();
                origins.push_back({&from, i});
                continue;
            }
            auto& origin = origins[at->second];
            from.input.require(origin.package != &from, "identificador de modelo duplicado");
            from.input.require(origin.package->models[origin.index].kind == KindCreature,
                               "a espécie usa o identificador de um personagem do elenco");
            origin = {&from, i};
        }

    size_t vertexCount = 0, morphCount = 0;
    for (const auto [from, index] : origins)
        for (const auto& rest : from->rests[index]) {
            vertexCount += rest.vertices.size();
            morphCount += rest.morphs.size();
            for (const auto& v : rest.vertices) from->used[v.layer] = 1;
        }
    size_t layers = 0;
    for (const auto& from : packages) layers += size_t(std::ranges::count(from.used, uint8_t(1)));
    if (layers > MaxLayers)
        throw std::runtime_error("As texturas do elenco e das espécies somam " + std::to_string(layers) +
                                 " camadas; o limite é " + std::to_string(MaxLayers) +
                                 ". Use menos espécies ou menos materiais por modelo.");

    // Cor e recorte por camada: r = rugosidade, g = cutoff na superfície, b = cutoff na sombra.
    std::array<uint32_t, MaxLayers> looks{};
    data->layers = uint32_t(layers);
    std::vector<std::vector<uint32_t>> slots(packages.size());
    uint32_t next = 0;
    for (size_t p = 0; p < packages.size(); ++p) {
        const auto& info = packages[p].looks;
        const auto& used = packages[p].used;
        for (size_t i = 0; i < info.size(); ++i) {
            slots[p].push_back(next);
            if (used[i])
                looks[next++] = uint32_t(info[i].roughness) | (uint32_t(info[i].cutoff) << 8u) |
                                (uint32_t(info[i].shadowCutoff) << 16u) | (uint32_t(info[i].surface) << 24u);
        }
        data->textures.push_back({p ? species[p - 1] : package, packages[p].textures, used});
    }

    auto append = [&](auto values) {
        const auto bytes = std::as_bytes(values);
        data->meshes.insert(data->meshes.end(), bytes.begin(), bytes.end());
    };
    data->meshes.reserve(sizeof(looks) + vertexCount * sizeof(MeshVertex) + morphCount * sizeof(Morph));
    append(std::span{looks});
    size_t indexLimit = 0, creatureVertices = 0, creatureIndices = 0, largestVertices = 0, largestIndices = 0;
    uint32_t source = 0, morphs = 0;
    data->models.reserve(origins.size());
    for (const auto [from, index] : origins) {
        const size_t i = data->models.size();
        auto& model = data->models.emplace_back(std::move(from->models[index]));
        const auto& slot = slots[size_t(from - packages.data())];
        if (!model.nape[1].empty()) {
            vec3 low{std::numeric_limits<float>::max()}, high{std::numeric_limits<float>::lowest()};
            for (const auto& v : from->rests[index][0].vertices)
                if (from->looks[v.layer].surface == SurfaceEye) {
                    low = glm::min(low, v.position);
                    high = glm::max(high, v.position);
                }
            const auto& bind = model.bones[model.head].bind;
            if (low.x <= high.x) model.eyes = .5f * (low + high) + glm::transpose(bind.basis) * bind.origin;
        }
        if (model.joints) {
            model.rig.model = model.id;
            model.rig.order = model.order;
            for (const auto& [parent, bind] : model.bones) {
                const quat turned = glm::normalize(glm::conjugate(glm::quat_cast(bind.basis)));
                model.rig.parents.push_back(parent);
                model.rig.rest.push_back({turned * -bind.origin, turned});
            }
            model.rig.flesh = fleshOf(from->rests[index][0].vertices, model.joints);
        }
        for (size_t k = 0; k < model.lods.size(); ++k) {
            auto& [vertices, deltas] = from->rests[index][k];
            for (auto& v : vertices) v.layer = slot[v.layer];
            // A partir do bit 7, `layer` leva a expressão do vértice.
            for (const auto& delta : deltas) vertices[delta.index].layer |= ++morphs * MaxLayers;
            model.lods[k].source = source;
            source += model.lods[k].count;
            append(std::span{vertices});
            vertices = {};
        }
        const auto& near = model.lods[0];
        if (model.joints) locate(model);
        if (!model.binds.empty()) fit(model, data->captures->library);
        if (model.kind == KindCreature) {
            creatureVertices += near.count;
            creatureIndices += near.indices.size();
            largestVertices = std::max(largestVertices, size_t(near.count));
            largestIndices = std::max(largestIndices, near.indices.size());
            continue;
        }
        data->maxVertices += near.count;
        indexLimit += near.indices.size();
        prepare(model);
        if (model.kind == KindCharacter) {
            model.motion = enter(model, data->characterInfos.size());
            data->charInfoById.emplace(model.id, data->characterInfos.size());
            data->characterInfos.push_back({model.id, model.name, model.height, model.radius});
            data->characterModels.push_back(i);
        } else {
            data->playerModel = i;
            model.motion = enter(model, i);
        }
    }
    data->crowd.morphs = uint32_t(data->meshes.size() / sizeof(uint32_t));
    for (const auto [from, index] : origins)
        for (const auto& rest : from->rests[index]) append(std::span{rest.morphs});
    data->maxVertices += uint32_t(std::max(creatureVertices, LargestCreatures * largestVertices));
    data->indices.resize(indexLimit + std::max(creatureIndices, LargestCreatures * largestIndices));
}

Actors::~Actors() = default;

void Actors::setGround(Ground ground) { data->ground = std::move(ground); }
void Actors::setMotion(const nlohmann::json& profiles) { data->captures->profiles.overlay(profiles); }
void Actors::setFalls(const ragdoll::Falls* falls) { data->falls = falls; }

// O esqueleto de cada junta no mundo, lido da paleta do último quadro; perdida, a junta vira só origem.
std::optional<ragdoll::Figure> Actors::figure(std::string_view id) const {
    const Motion* motion = nullptr;
    const Model* model = nullptr;
    const auto inPlan = data->placed.find(id);
    const auto inCast = data->byId.find(id);
    if (inPlan != data->placed.end()) {
        motion = &inPlan->second.motion;
        model = &data->models[inPlan->second.model];
    } else if (inCast != data->byId.end()) {
        model = &data->models[inCast->second];
        motion = &model->motion;
    } else {
        return std::nullopt;
    }
    const auto body = std::ranges::find_if(data->crowd.bodies, [motion](const ActorBody& b) { return b.id == motion; });
    if (body == data->crowd.bodies.end()) return std::nullopt;
    ragdoll::Figure result{&model->rig, std::vector<ragdoll::Pose>(model->joints), std::vector<uint8_t>(model->joints)};
    const auto& deformation = body->deformation;
    for (uint32_t j = 0; j < model->joints; ++j) {
        // A paleta guarda uma linha por linha da matriz: `rows[r][c]` é a componente (r, c) da transformação.
        const auto& rows = data->crowd.palette[deformation.palette + j];
        mat3 basis;
        vec3 origin;
        for (int r = 0; r < 3; ++r) {
            origin[r] = rows[r][3];
            for (int c = 0; c < 3; ++c) basis[c][r] = rows[r][c];
        }
        const float weight = glm::dot(basis[0], basis[0]) + glm::dot(basis[1], basis[1]) + glm::dot(basis[2], basis[2]);
        if (weight < 1e-6f) {
            result.lost[j] = 1;
            result.world[j] = {deformation.origin + origin, quat{1.f, 0.f, 0.f, 0.f}};
            continue;
        }
        const Transform bind = shownBind(*model, *motion, j);
        const mat3 turned = basis * glm::inverse(bind.basis);
        result.world[j] = {deformation.origin + origin - turned * bind.origin,
                           glm::normalize(glm::quat_cast(turned))};
    }
    const auto& v = motion->velocity[1]; // Sem o giro: x e z no mundo.
    result.velocity = {v.x, 0.f, v.z};
    return result;
}

// De pé, parado, na pose de repouso: a mesma conta de `figure(id)` com a pele assentada sobre o piso em `feet`.
std::optional<ragdoll::Figure> Actors::figure(std::string_view id, vec3 feet, quat orientation) const {
    const auto found = data->byId.find(id);
    if (found == data->byId.end() || !data->models[found->second].joints) return std::nullopt;
    const auto& model = data->models[found->second];
    Skeleton local{}, world{};
    sampleLocal(model, model.clips.front(), 0.f, local);
    solveWorld(model, local, world);
    ragdoll::Figure result{&model.rig, std::vector<ragdoll::Pose>(model.joints), std::vector<uint8_t>(model.joints)};
    const vec3 origin = feet - Up * model.floor;
    for (uint32_t j = 0; j < model.joints; ++j)
        result.world[j] = {origin + orientation * world[j].origin, glm::normalize(orientation * world[j].rotation)};
    return result;
}

const ragdoll::Rig* Actors::rig(std::string_view model) const {
    const auto found = data->byId.find(model);
    if (found == data->byId.end() || !data->models[found->second].joints) return nullptr;
    return &data->models[found->second].rig;
}
std::span<const motion::Style> Actors::motionStyles() const { return data->captures->library.styles(); }
std::vector<MotionBody> Actors::motionBodies() const {
    std::vector<MotionBody> result;
    for (const auto& model : data->models)
        if (model.mapping) result.push_back({model.id, model.name, model.kind == KindPlayer});
    return result;
}
nlohmann::json Actors::motionProfile(std::string_view instance, std::string_view model,
                                     const nlohmann::json& profiles) const {
    return data->captures->profiles.preview(profiles, instance, model);
}

// Distância a partir da qual o corpo troca para a malha simples.
float simplifies(const Model& model) { return model.kind == KindCreature ? std::max(4.6f, 4.f * model.height) : 6.5f; }

// Quem tem corpo de gente e perfil próprio anda pela base, enquanto está de pé e sem ação a cumprir.
void Actors::Data::act(const Model& model, Motion& m, const CreaturePose& pose, std::string_view id, vec3 feet,
                       const Lod& mesh, float dt, bool snap) {
    const vec3 front = pose.orientation * Forward;
    const auto intent = measure(m, feet, std::atan2(front.x, front.z), dt, snap);
    if (model.mapping && pose.alive && pose.action.empty() && (pose.orientation * Up).y > .97f &&
        captures->profiles.owns(id, model.id)) {
        m.wound = std::lerp(m.wound, scalar(pose.hurt), approach(dt, 11.f, snap));
        m.changed = m.source != Roam;
        m.half = Settle;
        m.source = Roam;
        captures->advance(model, m, {intent.velocity, intent.turn, m.wound > Lame ? motion::Tag::Limp : motion::Tag::Idle},
                          id, dt);
    } else {
        m.jumped = false;
        advanceCreature(model, m, pose, dt, snap);
    }
    drawCreature(model, m, pose, feet, captures->library, ground, mesh, crowd, dt, snap);
}

void Actors::Data::perform(const GameState& state, vec3 viewer, float dt) {
    // Só os quatro residentes ocupam slot de estado; extras do catálogo entram apenas pela planta.
    auto play = [&](size_t index, size_t slot) {
        auto& model = models[index];
        auto& m = model.motion;
        if (!state.actors[slot].visible) {
            m.seen = false;
            return;
        }
        const vec3 feet = finite(state.actors[slot].feet) ? state.actors[slot].feet : vec3{0.f};
        const float distance = lengthSquared(feet - viewer);
        const float threshold = simplifies(model) + (model.lod == 1 ? -.4f : .4f);
        model.lod = distance > threshold * threshold ? 1 : 0;
        const bool snap = appears(m, feet);
        const auto& geometry = model.lods[model.lod];
        const auto fall = fallen(model.id, model);
        if (!fall.empty()) {
            const float yaw = std::isfinite(state.actors[slot].yaw) ? state.actors[slot].yaw : 0.f;
            drawFallen(model, m, fall, {}, feet, glm::angleAxis(yaw, Up), yaw,
                       fallenFace(model, m, !state.actors[slot].alive, dt), vec3{1.f}, state.actors[slot].marks, geometry,
                       crowd);
        } else if (model.kind == KindCreature) {
            const auto& actor = state.actors[slot];
            CreaturePose pose;
            pose.orientation = glm::angleAxis(std::isfinite(actor.yaw) ? actor.yaw : 0.f, Up);
            pose.speed = actor.speed;
            pose.hurt = actor.hurt;
            pose.alive = actor.alive;
            pose.marks = actor.marks;
            act(model, m, pose, model.id, feet, geometry, dt, snap);
        } else {
            Cue cue{state.actors[slot], stateClip(state, int(slot))};
            cue.actor.feet = feet;
            if (!std::isfinite(cue.actor.yaw)) cue.actor.yaw = 0.f;
            if (slot == Daren && state.critical) cue.actor.hurt = std::max(scalar(cue.actor.hurt), .68f);
            cue.target = onlooker;
            cue.seat = cue.imposed == RSit;
            advanceResident(model, m, cue, model.id, *captures, uint32_t(slot), dt, snap);
            drawResident(model, m, cue, captures->library, ground, geometry, crowd, uint32_t(slot), dt, snap);
        }
        posed.push_back(&geometry);
    };
    for (size_t slot = 0; slot < std::min(characterModels.size(), size_t(Parasite)); ++slot)
        play(characterModels[slot], slot);
    if (castCreature && models[*castCreature].joints) play(*castCreature, Parasite);
}

void Actors::animate(vec3 viewer, float dt, const BanePose& bane, std::span<const PlacedActor> placed,
                     const GameState* cast, std::span<const CreaturePose> creatures) {
    dt = std::isfinite(dt) ? std::max(0.f, dt) : 0.f;
    data->posed.clear();
    data->crowd.clear();
    // Em terceira pessoa, quem olha para o jogador olha para o rosto dele, e não para a câmera.
    const float tall = data->playerModel ? data->models[*data->playerModel].height : 0.f;
    data->onlooker = bane.visible && tall > 0.f && finite(bane.feet)
        ? bane.feet + Up * (tall * (bane.crouched ? .68f : .93f)) : viewer;
    if (data->playerModel) {
        // O jogador fica sempre junto da câmera, no modelo próximo.
        auto& player = data->models[*data->playerModel];
        if (!bane.visible) player.motion.seen = false;
        else {
            BanePose pose = bane;
            if (!finite(pose.feet)) pose.feet = {};
            if (!std::isfinite(pose.yaw)) pose.yaw = 0.f;
            const bool snap = appears(player.motion, pose.feet);
            advanceBane(player, player.motion, pose, *data->captures, dt, snap);
            drawBane(player, player.motion, pose, data->captures->library, data->ground, player.lods[0], data->crowd, dt,
                     snap);
            data->posed.push_back(&player.lods[0]);
        }
    }
    if (cast) data->perform(*cast, viewer, dt);
    size_t vertices = 0, indices = 0;
    for (const auto* lod : data->posed) {
        vertices += lod->count;
        indices += lod->indices.size();
    }
    data->perform(placed, creatures, viewer, dt, vertices, indices);
    data->arrange();
}

float Actors::duration(BaneMotion motion) const {
    const auto clip = size_t(motion);
    if (!data->playerModel || !clip) return 0.f;
    const auto& clips = data->models[*data->playerModel].clips;
    return clip <= clips.size() ? clips[clip - 1].duration : 0.f;
}

// Os buffers da GPU têm tamanho fixo: criaturas e personagens postos dividem o que o jogador e o elenco deixaram.
void Actors::Data::perform(std::span<const PlacedActor> people, std::span<const CreaturePose> creatures, vec3 viewer,
                           float dt, size_t usedV, size_t usedI) {
    list.clear();
    auto enlist = [&](const PlacedActor* person, const CreaturePose& creature, std::string_view id,
                      std::string_view modelId, vec3 at) {
        const auto it = byId.find(modelId);
        if (it == byId.end() || !models[it->second].joints) return;
        const auto kind = models[it->second].kind;
        if (kind == KindPlayer || (kind == KindCharacter && !person)) return;
        const vec3 feet = finite(at) ? at : vec3{0.f};
        list.push_back({person, creature, id, it->second, feet, lengthSquared(feet - viewer), -1});
    };
    for (const auto& pose : creatures)
        if (pose.visible) enlist(nullptr, pose, pose.id, pose.species, pose.feet);
    for (const auto& pose : people) {
        CreaturePose creature; // Para quando o modelo posto na planta é o de uma criatura.
        creature.orientation = glm::angleAxis(std::isfinite(pose.yaw) ? pose.yaw : 0.f, Up);
        creature.speed = float(pose.walking);
        creature.marks = pose.marks;
        enlist(&pose, creature, pose.id, pose.modelId, pose.feet);
    }
    std::erase_if(placed, [&](const auto& entry) {
        return std::ranges::none_of(list, [&](const Candidate& c) {
            return c.id == entry.first && c.modelIndex == entry.second.model;
        });
    });
    // Uma criatura que age sem ser vista seria injusta: ela escolhe antes de quem só compõe a cena.
    std::ranges::sort(list, [](const Candidate& a, const Candidate& b) {
        return !a.person != !b.person ? !a.person : a.dist2 < b.dist2;
    });

    auto fits = [&](size_t v, size_t idx) { return v <= maxVertices && idx <= indices.size(); };
    // Passada 1: garante o máximo de instâncias próximas em LOD1 dentro do buffer GPU fixo.
    for (auto& c : list) {
        const auto& far = models[c.modelIndex].lods[1];
        if (fits(usedV + far.count, usedI + far.indices.size())) {
            c.lod = 1;
            usedV += far.count;
            usedI += far.indices.size();
        }
    }
    // Passada 2: promove para LOD0 da mais próxima à mais distante enquanto houver folga.
    for (auto& c : list) {
        const auto& model = models[c.modelIndex];
        const float near = simplifies(model);
        if (c.lod != 1 || c.dist2 > near * near) continue;
        const size_t dv = model.lods[0].count - model.lods[1].count;
        const size_t di = model.lods[0].indices.size() - model.lods[1].indices.size();
        if (fits(usedV + dv, usedI + di)) {
            c.lod = 0;
            usedV += dv;
            usedI += di;
        }
    }

    for (const auto& c : list) {
        const auto& model = models[c.modelIndex];
        auto found = placed.find(c.id);
        if (c.lod < 0) {
            if (found != placed.end()) placed.erase(found);
            continue;
        }
        if (found == placed.end()) {
            const auto count = uint32_t(placed.size());
            found = placed.emplace(c.id, Placed{c.modelIndex, count, enter(model, count)}).first;
        }
        auto& [_, seed, m] = found->second;
        const auto& mesh = model.lods[c.lod];
        const bool snap = appears(m, c.feet);
        const auto fall = fallen(c.id, model);
        if (!fall.empty()) {
            const quat facing = glm::normalize(c.creature.orientation);
            const vec3 front = facing * Forward;
            drawFallen(model, m, fall, c.creature.lost, c.feet, facing, std::atan2(front.x, front.z),
                       fallenFace(model, m, c.person && c.person->motion == ResidentMotion::Die, dt),
                       c.person ? c.person->face.surface : vec3{1.f}, c.creature.marks, mesh, crowd);
        } else if (model.kind == KindCreature) {
            act(model, m, c.creature, c.id, c.feet, mesh, dt, snap);
        } else {
            const auto& pose = *c.person;
            Cue cue;
            cue.actor.feet = c.feet;
            cue.actor.yaw = std::isfinite(pose.yaw) ? pose.yaw : 0.f;
            cue.actor.talk = pose.talk;
            cue.actor.marks = pose.marks;
            cue.actor.alive = true;
            cue.face = pose.face;
            cue.target = onlooker;
            constexpr std::array postures{motion::Tag::Idle, motion::Tag::Crouch, motion::Tag::Limp, motion::Tag::Armed};
            cue.posture = postures[size_t(pose.posture)];
            if (pose.motion == ResidentMotion::Walk) cue.march = 1.2f * model.mapping->scale();
            else if (pose.motion == ResidentMotion::Limp) {
                cue.march = .7f * model.mapping->scale();
                cue.posture = motion::Tag::Limp;
            } else if (pose.motion == ResidentMotion::Idle) cue.actor.talk = 0.f;
            else if (pose.motion != ResidentMotion::Auto) {
                cue.imposed = int(pose.motion) - int(ResidentMotion::Idle);
                cue.seconds = pose.seconds;
            }
            advanceResident(model, m, cue, c.id, *captures, seed, dt, snap);
            drawResident(model, m, cue, captures->library, ground, mesh, crowd, seed, dt, snap);
        }
        posed.push_back(&mesh);
    }
}

PlacedActor rehearse(std::string id, std::string modelId, vec3 center, Posture posture, float seconds) {
    constexpr float Pi = std::numbers::pi_v<float>;
    // Deslocamento de cada trecho no referencial do corpo, em metros, giro em radianos e duração; a curva é um
    // semicírculo. Somados, levam de volta ao começo.
    struct Leg { vec2 travel; float turn, time; };
    const bool brisk = posture == Posture::Normal || posture == Posture::Armed;
    const float walk = posture == Posture::Crouched ? .82f : brisk ? 1.4f : .9f;
    const float run = posture == Posture::Normal ? 3.4f : walk;
    const std::array<Leg, 8> circuit{{
        {{}, 0.f, 1.5f}, {{0.f, 2.6f}, 0.f, 2.6f / walk}, {{0.f, Pi}, Pi, Pi / walk}, {{0.f, 5.1f}, 0.f, 5.1f / run},
        {{}, 0.f, 1.2f}, {{0.f, -2.5f}, 0.f, 2.5f / (.8f * walk)}, {{-2.f, 0.f}, 0.f, 2.f / (.8f * walk)}, {{}, Pi, 1.4f}
    }};
    float lap = 0.f;
    for (const auto& leg : circuit) lap += leg.time;
    float left = std::isfinite(seconds) ? std::fmod(std::max(0.f, seconds), lap) : 0.f, yaw = 0.f;
    vec2 at{-1.f, -.55f}; // O circuito fica em torno do centro.
    for (const auto& leg : circuit) {
        const float part = std::min(1.f, left / leg.time), angle = leg.turn * part;
        const bool arc = leg.turn != 0.f && leg.travel.y != 0.f;
        const float radius = arc ? leg.travel.y / leg.turn : 0.f;
        const vec2 step = arc ? vec2{-radius * (1.f - std::cos(angle)), radius * std::sin(angle)} : leg.travel * part;
        const float s = std::sin(yaw), c = std::cos(yaw);
        at += vec2{-step.x * c + step.y * s, step.x * s + step.y * c};
        yaw += angle;
        if ((left -= leg.time) <= 0.f) break;
    }
    PlacedActor actor{std::move(id), std::move(modelId), center + vec3{at.x, 0.f, at.y}, std::remainder(yaw, Tau)};
    actor.posture = posture;
    return actor;
}

std::optional<ResidentMotion> residentMotion(std::string_view name) {
#define VENN_POSE(label, motion) if (name == label) return ResidentMotion::motion;
#include "poses.inc"
#undef VENN_POSE
    return std::nullopt;
}

std::optional<Mood> moodNamed(std::string_view name) {
#define VENN_MOOD(label, mood) if (name == label) return Mood::mood;
#include "moods.inc"
#undef VENN_MOOD
    return std::nullopt;
}

Face faceOf(const nlohmann::json& npc) {
    const auto gaze = npc.value("gaze", std::string{});
    return {moodNamed(npc.value("mood", std::string{})).value_or(Mood::Neutral), npc.value("mood_amount", 1.f),
            gaze == "jogador" ? Gaze::Player : gaze == "frente" ? Gaze::Ahead : Gaze::Free,
            {npc.value("skin", 1.f), npc.value("eyes", 1.f), npc.value("hair", 1.f)}};
}

std::span<const CharacterInfo> Actors::characters() const { return data->characterInfos; }
std::optional<vec3> Actors::eyes(std::string_view id) const {
    if (const auto at = data->placed.find(id); at != data->placed.end()) return at->second.motion.sight;
    for (const size_t index : data->characterModels)
        if (const auto& model = data->models[index]; model.id == id)
            return model.motion.seen ? model.motion.sight : std::nullopt;
    return std::nullopt;
}
const CharacterInfo* Actors::findCharacter(std::string_view id) const {
    auto it = data->charInfoById.find(std::string(id));
    return it == data->charInfoById.end() ? nullptr : &data->characterInfos[it->second];
}

std::vector<PartBounds> Actors::partBounds(std::string_view species) const {
    std::vector<PartBounds> result;
    const auto found = data->byId.find(species);
    if (found == data->byId.end()) return result;
    const auto& model = data->models[found->second];
    if (model.kind != KindCreature || !model.joints) return result;
    const auto& rest = model.clips.front();
    Skeleton local{}, world{};
    sampleLocal(model, rest, 0.f, local);
    solveWorld(model, local, world);
    for (const auto& part : model.parts) {
        vec3 low{std::numeric_limits<float>::max()}, high{std::numeric_limits<float>::lowest()};
        for (const auto [joint, anchor] : part.joints) {
            const auto& reach = model.lods[0].reach[joint];
            if (reach.half.x < 0.f) continue;
            Transform bind = model.bones[joint].bind;
            if (!rest.stretch.empty()) bind = stretched(rest.stretch[joint], bind);
            const auto [basis, origin] = skinTransform(world[joint], bind, mat3{1.f});
            const vec3 center = basis * reach.center + origin - Up * model.floor;
            const vec3 half = glm::abs(basis[0]) * reach.half.x + glm::abs(basis[1]) * reach.half.y +
                              glm::abs(basis[2]) * reach.half.z;
            low = glm::min(low, center - half);
            high = glm::max(high, center + half);
        }
        if (low.x <= high.x) result.push_back({part.id, low, high});
    }
    return result;
}

std::span<const std::byte> Actors::meshes() const { return data->meshes; }
std::span<const ActorBody> Actors::bodies() const { return data->crowd.bodies; }
std::span<const glm::mat3x4> Actors::palette() const { return data->crowd.palette; }
std::span<const uint32_t> Actors::indices() const { return std::span{data->indices}.first(data->indexCount); }
uint64_t Actors::indexRevision() const { return data->indexRevision; }
uint32_t Actors::textureLayers() const { return data->layers; }
size_t Actors::textureBytes() const { return 2 * data->layers * TileBytes; }
void Actors::readTextures(std::span<std::byte> out) const {
    std::array<size_t, 2> next{0, data->layers * TileBytes};
    for (const auto& [path, start, used] : data->textures) {
        std::ifstream file(path, std::ios::binary);
        for (size_t half = 0; half < 2; ++half)
            for (size_t i = 0; i < used.size(); ++i) {
                if (!used[i]) continue;
                file.seekg(std::streamoff(start + (half * used.size() + i) * TileBytes));
                if (!file.read(reinterpret_cast<char*>(out.data() + next[half]), std::streamsize(TileBytes)))
                    throw std::runtime_error("Falha lendo as texturas de " + path.string());
                next[half] += TileBytes;
            }
    }
}
uint32_t Actors::maxVertices() const { return data->maxVertices; }
uint32_t Actors::maxIndices() const { return uint32_t(data->indices.size()); }
}
