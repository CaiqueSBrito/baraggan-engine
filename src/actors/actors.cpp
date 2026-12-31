#include "actors.hpp"
#include "lod.hpp"
#include "../animation/gesture.hpp"
#include "../animation/motion.hpp"
#include "../gameplay/occurrence.hpp"
#include "../physics/ragdoll.hpp"
#include "../platform/parallel.hpp"

#include <glm/geometric.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/mat2x3.hpp>
#include <glm/matrix.hpp>
#include <meshoptimizer.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <deque>
#include <exception>
#include <fstream>
#include <limits>
#include <map>
#include <numeric>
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
constexpr uint8_t KindHeld = 3; // Aparelho na mão: uma junta com vínculo identidade, sem clipes nem movimento.
constexpr uint8_t KindView = 4; // Modelo de vista: juntas soltas com os clipes já no referencial da câmera.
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
// Mínimo do espaço total: elenco pequeno ainda enche a cena, cerca de doze corpos livres de perto.
constexpr uint32_t RoomVertices = 400'000;
constexpr size_t RoomIndices = 2'000'000;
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
enum ViewClip : uint32_t { VIdle, VRaise, VFire, VPump, VReload, VEmpty, VRescue, VCarry, VWalk, VRun, ViewClipCount };
constexpr std::array<std::string_view, ViewClipCount> ViewClips{
    "idle", "raise", "fire", "pump", "reload", "empty", "rescue", "carry", "walk", "run"
};
constexpr std::string_view ViewSuffix = ".vista"; // O modelo de vista de um jogador é o id dele com isto.
constexpr float ViewShrink = .6f; // Encolhida rumo à câmera, a vista fica igual na tela e entra menos nas paredes.
constexpr float ViewStowed = .45f; // Metros que ela desce para sair do quadro.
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
    float thin; // Na pele, quanto a luz de trás atravessa; negativo, ruga: -(zona + força). No cabelo, quanto o fio balança.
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
// Onde começam os vértices de uma parte que pode ser arrancada; os do corpo vêm antes de todos.
struct Cut { uint32_t part, first; };
constexpr uint32_t CutShift = 24; // Bits de `layer` com a parte do vértice mais um; só no pacote.

struct Lod {
    uint32_t source{}, count{}; // Vértices em readMeshes().
    std::vector<uint32_t> indices; // Agrupados por faixa: opacos | cutout c/ sombra | cutout s/ sombra.
    std::array<uint32_t, 3> bands{}; // Índices de cada faixa.
    uint32_t morphs{}; // Onde as expressões começam em readMeshes(), em palavras de 32 bits.
    std::array<uint32_t, 3> upper{}; // No fim de cada faixa: os da cabeça e do pescoço, que a câmera do próprio corpo não vê.
    std::vector<Cut> cuts; // Na ordem das partes; vazio na malha que não se parte.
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
// Uma mão em repouso, no referencial da junta dela: a base com +Y na palma e +Z nos dedos, e onde ela toca.
struct Palm {
    quat frame{1.f, 0.f, 0.f, 0.f};
    vec3 middle{}, tip{};
    float length{}; // Do punho à ponta dos dedos; zero em quem não tem mão.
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
// Um membro que sustenta o corpo e pode ser arrancado, em repouso no espaço da malha.
struct Support { uint32_t part, root, foot; vec2 at; float hip; };
// Pose congelada para Dead Blending e sua velocidade (translação em m/s, rotação em rad/s axis-angle).
struct Frozen { vec3 origin{}, rate{}, angular{}; quat rotation{1.f, 0.f, 0.f, 0.f}; };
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
// O que o rosto faz sem ninguém mandar: pálpebras, gestos pequenos, a ênfase da voz e a respiração.
struct Liveliness {
    float blinkWait{}, blinkAge = 1.f; // Segundos até a próxima piscada e desde a última.
    float gestureWait{}, goal{};
    size_t gesture{};
    std::array<float, 5> gestures{}; // Por LittleGestures.
    float stress{}, stressRate{}, clock{}, breath{};
    uint32_t turns{};
};
// Ponta solta do cabelo: uma mola pouco amortecida presa à cabeça. `fresh` vale até o primeiro quadro andado.
struct Dangle {
    vec3 away{}, rate{}, anchor{}, pace{};
    bool fresh = true;
};
// O que as mãos de um NPC fazem: o gesto do momento e, por cima, o objeto que ele pega.
struct Gesturing {
    Gesture now = Gesture::None, last = Gesture::None;
    float age{}, lasts{}, rest{}; // Segundos no gesto, os que faltam dele e os de descanso.
    uint32_t turns{};
    std::array<Pose, 2> hands{};  // Punhos no espaço do corpo, já suavizados.
    std::array<float, 2> weight{}, grasp{}; // De cada mão no gesto e em `held`.
    std::array<float, 2> above{};           // Folga de cada mão à frente do peito.
    std::array<vec3, 2> pole{};             // Polo do cotovelo de cada braço, suavizado; zero: ainda sem valor.
    HandTarget held;              // O que ele pega, no espaço do corpo.
    size_t side{};
};
// O que um corpo em cena leva de um quadro para o outro.
struct Motion {
    std::array<float, MaxClips> clipTime{};
    float walkPhase{}, voicePhase{}, move{}, wound{}, talk{}, blink{};
    float strain{}; // Medo e dor, de 0 a 1, que apressam o corpo.
    float upperWeight{}, upperTime{}, carryWeight{}, carryTime{}, grip{}, armed{}, low{}, posed{};
    int upperClip = -1;
    motion::Mover mover;
    const motion::Profile* profile{};
    uint32_t profileRevision{};
    // Velocidade medida entre quadros, em duas etapas: a simulação pode andar a outro passo que o do desenho.
    std::array<vec3, 2> velocity{}; // x e z no mundo; em y, o giro.
    // Troca de fonte da pose: a pose anterior desacelera até parar e mistura na nova, pela metade a cada `half` segundos.
    int source = Roam;
    bool changed{}, jumped{};
    float since{}, changeHalf = Settle, blendSince{}, blendHalf = Settle, half = Settle, step{};
    std::vector<Pose> shown, before;
    std::vector<Frozen> frozen;
    std::vector<Stretch> stretched, stretchGap;
    Expression expression{}, expressionGap{};
    std::array<float, 5> mood{}; // Por Mood.
    Liveliness lively;
    Dangle hair;
    vec4 mouth{}; // Abertura, redonda, esticada, fechada.
    Attention attention;
    std::optional<vec3> sight; // Meio dos olhos no mundo, na última pose.
    vec3 at{}, feet{}, feetGap{}; // Onde o corpo está, e onde se vê.
    float facing{}, yaw{}, yawGap{};
    std::array<Foothold, 2> footholds{};
    float sink{}, footing{};
    Gesturing gesturing;
    std::array<vec3, 2> palms{}; // Onde cada mão toca, no mundo.
    HandTarget embrace; // Onde a mão esquerda segura quem ele carrega, no espaço do corpo; peso 0 antes da primeira vez.
    bool rising{}; // Levanta do assento antes de fazer outra coisa.
    JointSet lost{}; // Juntas que já não estão no corpo.
    vec3 slump{};    // Por falta de apoios: quanto o corpo desce, e a inclinação em x e em z.
    vec2 shift{};  // Quanto o tronco se deslocou para os olhos ficarem na câmera.
    bool seen{};
};
struct Finger { uint32_t joint; vec3 axis; float turn; }; // Eixo na própria junta, em espaço local, e quanto ela dobra com a mão fechada.

struct Model {
    uint8_t kind = KindCharacter;
    std::string id, name;
    float height = 1.7f, radius = 0.25f;
    std::array<Lod, 3> lods; // De perto, de longe e, só em gente, o figurante da rua, tirado do segundo.
    float floor{};
    uint32_t joints{}, channels{}, hips{}, spine{}, chest{}, head{};
    std::array<std::vector<uint32_t>, 2> nape; // O pescoço e a cabeça, cada um com tudo o que leva.
    std::optional<vec3> eyes; // Meio dos olhos a partir da junta da cabeça, em repouso; vazio sem olhos na malha.
    std::array<Limb, 2> arms;  // De gente: o esquerdo, em +X, e o direito.
    std::array<Palm, 2> palms;
    std::array<std::vector<Finger>, 2> fingers; // Só de gente: os dedos de cada mão.
    float shoulder{};          // Altura dos ombros, do piso.
    float viewFov{};           // Só no modelo de vista: o campo vertical em que ele foi enquadrado, em radianos.
    float bust{};              // Quanto o peito passa à frente dos ombros.
    // Só no personagem jogável: a arma, que o braço esquerdo apoia, e o que se move nela.
    uint32_t weapon{};
    std::vector<uint8_t> weaponMask;
    std::vector<float> sway; // Quanto do balanço da captura chega a cada junta do tronco com a arma nas mãos.
    std::vector<Bone> bones;
    std::vector<uint32_t> order;
    std::array<Leg, 2> legs; // Esquerda e direita.
    std::vector<uint8_t> spineMask;
    std::vector<motion::Bind> binds; // Vazio em quem não tem corpo de gente.
    std::array<std::optional<Site>, size_t(BodyPart::Count)> sites; // Vazios em quem não tem corpo de gente.
    vec3 toRight = Right, middle{}; // O lado direito do corpo e o meio da caixa dele em repouso.
    float scale = 1.f;              // Leva essa caixa ao tamanho da de um adulto.
    float span = 0.f;               // A maior medida dessa caixa; zero sem juntas.
    std::optional<motion::Mapping> mapping;
    std::vector<Pose> rest;
    std::vector<Clip> clips;
    // Só na criatura. O primeiro clipe dela é a pose de repouso.
    float stride{};
    bool stretches{};
    std::vector<Part> parts;
    std::vector<Support> supports;
    std::map<uint64_t, Lod> partials; // Malhas de quem perdeu partes, e das peças; ver partial().
    HeldInfo held; // Só no aparelho: a mão, o ponto e as pegas.
    ragdoll::Rig rig;
    Motion motion;
    int lod{};

    // A parte tem corte na malha; as outras somem recolhidas à âncora.
    bool severs(size_t part) const {
        return std::ranges::find(lods[0].cuts, uint32_t(part), &Cut::part) != lods[0].cuts.end();
    }
};

// As estruturas lidas em bloco têm o layout escalar de actors.py, não Vertex.
static_assert(std::endian::native == std::endian::little && std::numeric_limits<float>::is_iec559);
static_assert(sizeof(LayerInfo) == 4 && sizeof(MeshVertex) == 52 && sizeof(Morph) == 4 + 24 * Shapes &&
              sizeof(Sample) == 28);
static_assert(sizeof(std::array<float, 2>) == 8 && sizeof(vec3) == 12 && sizeof(Stretch) == 24 &&
              sizeof(Part::Joint) == 2);

// Lê os arquivos em sequência, como se fossem um só.
class Reader {
public:
    explicit Reader(std::span<const std::filesystem::path> parts) : files(parts.begin(), parts.end()) {
        for (const auto& file : files) {
            std::error_code missing;
            const auto size = std::filesystem::file_size(file, missing);
            if (missing || size > MaxPackageBytes - total)
                throw std::runtime_error("Pacote de elenco " + file.string() + ": tamanho inválido ou arquivo ausente");
            sizes.push_back(size_t(size));
            total += size_t(size);
        }
        left = total;
    }
    void require(bool valid, std::string_view why) const {
        if (!valid) throw std::runtime_error("Pacote de elenco " + files[opened ? opened - 1 : 0].string() + ": " + std::string(why));
    }
    template<class T, size_t Extent> void read(std::span<T, Extent> out) {
        static_assert(std::is_trivially_copyable_v<T>);
        std::span<std::byte> bytes = std::as_writable_bytes(out);
        require(bytes.size() <= left, "arquivo truncado");
        left -= bytes.size();
        while (!bytes.empty()) {
            while (!here) next();
            const size_t count = std::min(bytes.size(), here);
            require(bool(stream.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(count))),
                    "falha de leitura");
            here -= count;
            bytes = bytes.subspan(count);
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
    size_t remaining() const { return left; }
    uint64_t position() const { return total - left; }
    void seek(uint64_t at) { // Só com um arquivo.
        require(at <= total, "arquivo truncado");
        if (!opened) next();
        require(bool(stream.seekg(std::streamoff(at))), "falha de leitura");
        left = here = total - size_t(at);
    }

private:
    void next() {
        stream = std::ifstream(files[opened], std::ios::binary);
        here = sizes[opened++];
    }

    std::vector<std::filesystem::path> files;
    std::vector<size_t> sizes;
    std::ifstream stream;
    size_t opened{}, here{}, left{}, total{}; // Arquivos já abertos e o que falta ler do último e de todos.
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

float draw(uint32_t value) { // Sorteio repetível de 0 a 1.
    value = value * 747796405u + 2891336453u;
    value = ((value >> ((value >> 28u) + 4u)) ^ value) * 277803737u;
    return float(((value >> 22u) ^ value) & 0xFFFFu) / 65535.f;
}

// A pálpebra desce depressa, para um instante e sobe devagar.
float eyelid(float age) { return age < .10f ? smooth(0.f, .07f, age) : 1.f - smooth(.10f, .27f, age); }

// Gestos pequenos do rosto, cada um com a intensidade máxima que pode atingir.
constexpr std::array<std::pair<Shape, float>, 5> LittleGestures{{
    {Shape::Brow, .34f}, {Shape::Anger, .22f}, {Shape::Joy, .20f}, {Shape::Wide, .22f}, {Shape::Shut, .40f}}};

// `stress` é a ênfase da voz; `strain`, de 0 a 1, o quanto medo ou dor apressam o corpo.
void enliven(Liveliness& l, bool talking, float stress, float strain, uint32_t seed, float dt, bool snap) {
    const auto next = [&] { return draw(++l.turns * 2654435761u ^ (seed + 1u) * 7919u); };
    if (snap) {
        l = {};
        l.turns = seed * 31u;
        l.clock = 40.f * next();
        l.blinkWait = .4f + 3.f * next();
        l.gestureWait = .6f + 2.f * next();
    }
    l.clock = std::fmod(l.clock + dt, 1000.f);
    l.blinkAge = std::min(l.blinkAge + dt, 1.f);
    if ((l.blinkWait -= dt) <= 0.f) {
        l.blinkAge = 0.f;
        // Às vezes pisca duas vezes seguidas; falando ou assustado, pisca mais.
        l.blinkWait = next() < .13f ? .34f : (1.3f + 4.6f * next()) * (talking ? .75f : 1.f) * (1.f - .35f * strain);
    }
    if ((l.gestureWait -= dt) <= 0.f) {
        if (l.goal > 0.f) {
            l.goal = 0.f;
            l.gestureWait = .7f + 2.8f * next();
        } else {
            l.gesture = std::min(size_t(next() * float(LittleGestures.size())), LittleGestures.size() - 1);
            l.goal = LittleGestures[l.gesture].second * (.4f + .6f * next());
            l.gestureWait = .35f + 1.1f * next();
        }
    }
    for (size_t i = 0; i < l.gestures.size(); ++i)
        l.gestures[i] += ((i == l.gesture ? l.goal : 0.f) - l.gestures[i]) * approach(dt, 7.f, snap);
    float gap = snap ? 0.f : l.stress - stress; // A cabeça acompanha a voz com um pequeno atraso.
    if (!snap) Spring(.075f, dt)(gap, l.stressRate);
    l.stress = stress + gap;
    l.breath = wrap(l.breath + dt * std::lerp(.23f, .46f, strain));
}

// Empurra a mola pelo quanto a cabeça mudou de velocidade; em passos curtos, estável com qualquer `dt`.
vec3 dangle(Dangle& d, vec3 anchor, float dt, bool snap) {
    if (snap || glm::dot(anchor - d.anchor, anchor - d.anchor) > .25f) {
        d = {.anchor = anchor};
        return vec3{0.f};
    }
    if (dt <= 0.f) return d.away;
    const vec3 pace = (anchor - d.anchor) / dt;
    if (d.fresh) { // Primeiro quadro depois do reinício: grava a velocidade sem empurrar.
        d.fresh = false;
        d.pace = pace;
        d.anchor = anchor;
        return d.away;
    }
    constexpr float Pull = 15.f, Damping = .24f, Most = .035f; // Por segundo; do amortecimento crítico; metros.
    d.rate -= .7f * (pace - d.pace);
    d.pace = pace;
    d.anchor = anchor;
    const int steps = std::clamp(int(std::ceil(dt / .008f)), 1, 14);
    const float h = dt / float(steps);
    for (int i = 0; i < steps; ++i) {
        d.rate -= (Pull * Pull * d.away + 2.f * Damping * Pull * d.rate) * h;
        d.away += d.rate * h;
    }
    const float reach = glm::length(d.away);
    if (reach > Most) d.away *= Most / reach;
    return d.away;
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

// Agrupa os triângulos por faixa, sem mudar a ordem dentro de cada uma; os da cabeça (`head`) vão por último.
void partition(Lod& lod, std::span<const MeshVertex> vertices, std::span<const LayerInfo> layerInfo,
               std::span<const uint32_t> head) {
    auto band = [&](size_t k) -> size_t {
        const auto& li = layerInfo[vertices[lod.indices[k]].layer];
        return li.cutoff == 0 ? 0 : li.shadowCutoff > 0 ? 1 : 2;
    };
    // Dois dos três vértices com mais da metade do peso nas juntas da cabeça.
    auto headed = [&](size_t k) {
        if (head.empty()) return false;
        int hits = 0;
        for (size_t c = 0; c < 3; ++c) {
            const auto& v = vertices[lod.indices[k + c]];
            unsigned weight = 0;
            for (size_t j = 0; j < 4; ++j)
                if (std::ranges::find(head, uint32_t(v.joint[j])) != head.end()) weight += v.weight[j];
            hits += weight > 127;
        }
        return hits >= 2;
    };
    std::vector<uint8_t> isHead(lod.indices.size() / 3);
    std::array<size_t, 3> heads{};
    for (size_t k = 0; k < lod.indices.size(); k += 3) {
        const size_t b = band(k);
        lod.bands[b] += 3;
        if (headed(k)) {
            isHead[k / 3] = 1;
            heads[b] += 3;
        }
    }
    std::array<size_t, 3> next{0, lod.bands[0], size_t(lod.bands[0]) + lod.bands[1]};
    std::array<size_t, 3> last{}; // Onde começa a cabeça em cada faixa.
    for (size_t b = 0; b < 3; ++b) last[b] = next[b] + lod.bands[b] - heads[b];
    std::vector<uint32_t> sorted(lod.indices.size());
    for (size_t k = 0; k < lod.indices.size(); k += 3) {
        const size_t b = band(k);
        auto& at = isHead[k / 3] ? last[b] : next[b];
        std::copy_n(lod.indices.begin() + k, 3, sorted.begin() + at);
        at += 3;
    }
    for (size_t b = 0; b < 3; ++b) lod.upper[b] = uint32_t(heads[b]);
    lod.indices = std::move(sorted);
}

// Malha de figurante: a de longe com um décimo dos triângulos e sem expressão. Devolve os vértices que sobraram.
std::vector<MeshVertex> thinned(const Lod& from, std::span<const MeshVertex> vertices, Lod& lod) {
    constexpr float kept = .1f, deviation = .03f; // Desvio em metros.
    constexpr size_t least = 3 * 64;
    std::vector<MeshVertex> result;
    std::vector<uint32_t> place(vertices.size(), ~0u), band;
    const float normals[3] = {.05f, .05f, .05f};
    size_t first = 0;
    for (size_t b = 0; b < from.bands.size(); ++b) {
        const std::span whole = std::span{from.indices}.subspan(first, from.bands[b]);
        first += from.bands[b];
        if (whole.empty()) continue;
        band.resize(whole.size());
        band.resize(meshopt_simplifyWithAttributes(band.data(), whole.data(), whole.size(), &vertices[0].position.x, vertices.size(),
            sizeof(MeshVertex), &vertices[0].normal.x, sizeof(MeshVertex), normals, 3, nullptr,
            std::max(least, size_t(kept * float(whole.size())) / 3 * 3), deviation,
            meshopt_SimplifyErrorAbsolute | meshopt_SimplifyPrune, nullptr));
        lod.bands[b] = uint32_t(band.size());
        for (const uint32_t i : band) {
            if (place[i] == ~0u) {
                place[i] = uint32_t(result.size());
                result.push_back(vertices[i]);
                result.back().layer %= MaxLayers;
            }
            lod.indices.push_back(place[i]);
        }
    }
    lod.count = uint32_t(result.size());
    lod.reach = from.reach;
    return result;
}

void readLod(Reader& input, Lod& lod, uint32_t joints, std::span<const LayerInfo> layerInfo, Rest& rest,
             std::span<const uint32_t> head) {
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
    for (uint32_t i = 0, last = 0; i < nv; ++i) {
        auto& layer = vertices[i].layer;
        const uint32_t tag = layer >> CutShift;
        layer &= (1u << CutShift) - 1;
        input.require(tag >= last, "cortes fora de ordem");
        if (tag > last) lod.cuts.push_back({tag - 1, i});
        last = tag;
    }
    for (const auto& v : vertices) {
        const float norm = lengthSquared(v.normal);
        input.require(finite(v.position) && finite(v.normal) && finite(v.uv) && norm > .5f && norm < 1.5f &&
                      v.layer < layerInfo.size() && v.occlusion >= 0.f && v.occlusion <= 1.f && v.thin > -4.f &&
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
    partition(lod, vertices, layerInfo, head);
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
// Clipe do elenco que o personagem não tem: a pose que o usaria cai na base de movimento.
bool has(const Model& model, int source) {
    if (model.kind != KindCharacter) return true; // Criatura e jogador têm outros clipes.
    return model.clips[size_t(source)].name == ResidentClips[size_t(source)];
}
// Deixa em `model.clips` os clipes que o código usa, na ordem do enum deles. Num personagem, clipe
// ausente vira vazio; o primeiro (idle) cai no repouso do pacote, que mantém o nome "repouso".
// Na vista, walk e run são opcionais: sem o clipe a passada usa apenas o balanço por código.
void pickClips(Reader& input, Model& model, std::span<const std::string_view> names) {
    const bool character = model.kind == KindCharacter;
    std::vector<Clip> picked;
    picked.reserve(names.size());
    for (size_t i = 0; i < names.size(); ++i) {
        const auto name = names[i];
        auto found = std::ranges::find(model.clips, name, &Clip::name);
        if (found != model.clips.end()) {
            picked.push_back(std::move(*found));
            continue;
        }
        input.require(character || (model.kind == KindView && (i == VWalk || i == VRun)),
                      "\"" + model.id + "\" não tem o clipe \"" + std::string(name) + "\"");
        if (i != 0) {
            picked.emplace_back();
            continue;
        }
        found = std::ranges::find(model.clips, std::string_view{"repouso"}, &Clip::name);
        input.require(found != model.clips.end(), "\"" + model.id + "\" não tem o clipe \"repouso\"");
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

// Aparelho: a mão que o leva, o ponto dele e as duas pegas. Sem humanoide, clipes nem mapa de movimento.
void readHeld(Reader& input, Model& model) {
    const auto& bind = model.bones[0].bind;
    input.require(model.bones[0].parent == -1 && glm::length(bind.origin) < .002f &&
                  glm::length(bind.basis[0] - Right) < .002f && glm::length(bind.basis[1] - Up) < .002f &&
                  glm::length(bind.basis[2] - Forward) < .002f, "aparelho com vínculo que não é a identidade");
    const uint8_t hand = input.get<uint8_t>();
    input.require(hand <= 1, "mão do aparelho inválida");
    const auto finiteClasp = [](const Clasp& c) {
        return finite(c.grip) && finite(c.palm) && finite(c.fingers) && std::isfinite(c.close);
    };
    model.held.left = hand == 0;
    model.held.at = input.get<vec3>();
    model.held.main = input.get<Clasp>();
    model.held.other = input.get<Clasp>();
    input.require(finite(model.held.at) && finiteClasp(model.held.main) && finiteClasp(model.held.other),
                  "aparelho com ponto ou pega não finitos");
}
struct Header {
    std::vector<LayerInfo> looks;
    uint32_t models{};
};
Header readHeader(Reader& input) {
    const auto magic = input.get<std::array<char, 4>>();
    const auto [version, count, layers] = input.get<std::array<uint32_t, 3>>();
    input.require(magic == std::array{'V', 'A', 'C', 'T'} && version == 8 && count >= 1 && count <= input.remaining() &&
                  layers <= MaxLayers, "cabeçalho ou versão incompatível (esperado VACT v8)");
    Header header{{}, count};
    input.block(header.looks, layers);
    return header;
}
// O que o catálogo sabe de um modelo sem lê-lo.
bool sound(const Model& model) {
    return model.kind <= KindView && !model.id.empty() && !model.name.empty() &&
           std::isfinite(model.height) && model.height > 0.f && std::isfinite(model.radius) && model.radius > 0.f;
}
void readIdentity(Reader& input, Model& model) {
    model.kind = input.get<uint8_t>();
    input.text(model.id);
    input.text(model.name);
    model.height = input.get<float>();
    model.radius = input.get<float>();
    input.require(sound(model), "tipo ou metadados do modelo inválidos");
}
void readModel(Reader& input, Model& model, std::array<Rest, 2>& rests, std::span<const LayerInfo> looks) {
    readIdentity(input, model);
    model.joints = input.get<uint32_t>();
    model.floor = input.get<float>();
    // Criatura sem juntas é espécie sem modelo.
    input.require(std::isfinite(model.floor) && model.joints <= MaxBones &&
                  (model.joints || model.kind == KindCreature) && (model.kind != KindHeld || model.joints == 1),
                  "rig do modelo incompatível");
    if (model.joints) {
        readBones(input, model);
        const bool humanoid = input.get<uint8_t>() != 0;
        input.require(humanoid || model.kind == KindCreature || model.kind == KindHeld || model.kind == KindView,
                      "personagem sem mapa de movimento");
        input.require(!humanoid || (model.kind != KindHeld && model.kind != KindView), "aparelho e vista não têm mapa de movimento");
        if (humanoid) readHumanoid(input, model);
        else model.rig.roles.fill(motion::None);
        if (model.kind == KindHeld) readHeld(input, model);
        else if (model.kind == KindCreature) readCreature(input, model);
        else {
            if (model.kind == KindView) {
                model.viewFov = input.get<float>();
                input.require(model.viewFov > .1f && model.viewFov < 3.f, "campo do modelo de vista inválido");
                // As palmas, a esquerda primeiro: é nelas que vão os aparelhos.
                for (size_t i = 0; i < model.palms.size(); ++i) {
                    const auto joint = input.get<uint32_t>();
                    const vec3 middle = input.get<vec3>();
                    input.require(joint < model.joints && finite(middle), "palma do modelo de vista inválida");
                    model.arms[i].joints[2] = joint;
                    model.palms[i].middle = middle;
                }
            }
            readClips(input, model);
            if (model.kind == KindView) pickClips(input, model, ViewClips);
            else if (model.kind == KindPlayer) pickClips(input, model, BaneClips);
            else pickClips(input, model, ResidentClips);
        }
    }
    const auto& nape = model.nape[0].empty() ? model.nape[1] : model.nape[0];
    const std::span<const uint32_t> head = model.kind == KindCharacter || model.kind == KindPlayer
        ? std::span{nape} : std::span<const uint32_t>{};
    for (size_t k = 0; k < 2; ++k) readLod(input, model.lods[k], model.joints, looks, rests[k], head);
    const auto &near = model.lods[0], &far = model.lods[1];
    input.require(std::ranges::equal(near.cuts, far.cuts, {}, &Cut::part, &Cut::part) && near.cuts.size() < 62 &&
                  (near.cuts.empty() || near.cuts.back().part < model.parts.size()), "cortes incompatíveis com as partes");
    input.require(far.count <= near.count && far.indices.size() <= near.indices.size(), "LOD maior que o próximo");
    // A ponta da frente do aparelho: o vértice mais à frente da malha de perto, a partir da pega.
    if (model.kind == KindHeld)
        for (const auto& v : rests[0].vertices)
            model.held.ahead = std::max(model.held.ahead, v.position.z - model.held.main.grip.z);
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
    model.span = std::max({size.x, size.y, size.z, 1e-3f});
    model.scale = 1.7f / model.span;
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

// Base ortonormal com +Y na palma e +Z nos dedos; a palma manda.
quat gripFrame(vec3 palm, vec3 fingers) {
    const vec3 y = unit(palm, Up), z = unit(fingers - glm::dot(fingers, y) * y, unit(glm::cross(Right, y), Forward));
    return glm::normalize(glm::quat_cast(mat3{glm::cross(y, z), y, z}));
}
// Acha os braços pelo mapa de movimento e mede as mãos em repouso.
void measureHands(Model& model) {
    std::array<int32_t, motion::Joints> bones;
    bones.fill(-1);
    for (uint32_t j = 0; j < model.joints; ++j)
        if (model.binds[j].joint != motion::None) bones[model.binds[j].joint] = int32_t(j);
    const auto place = [&](uint32_t j) {
        const auto& bind = model.bones[j].bind;
        return -(glm::transpose(bind.basis) * bind.origin);
    };
    for (size_t i = 0; i < model.arms.size(); ++i) {
        const uint32_t first = i ? motion::RightShoulder : motion::LeftShoulder; // Seguem o cotovelo e o punho.
        if (bones[first] < 0 || bones[first + 1] < 0 || bones[first + 2] < 0) continue;
        auto& arm = model.arms[i];
        if (model.kind != KindPlayer)
            arm = limbOf(model.bones, {uint32_t(bones[first]), uint32_t(bones[first + 1]), uint32_t(bones[first + 2])});
        const auto [top, middle, hand] = arm.joints;
        const vec3 wrist = place(hand), along = unit(wrist - place(middle), i ? -Right : Right);
        const vec3 palm = unit(i ? glm::cross(Forward, along) : glm::cross(along, Forward), -Up);
        auto& out = model.palms[i];
        for (uint32_t j : arm.moves[2]) {
            const auto& [center, half] = model.lods[0].reach[j];
            if (half.x < 0.f || (!model.weaponMask.empty() && model.weaponMask[j])) continue;
            out.length = std::max(out.length, glm::dot(center - wrist, along) + glm::dot(glm::abs(along), half));
        }
        const float thick = .012f * model.height / 1.75f;
        const quat inverse = glm::normalize(glm::quat_cast(model.bones[hand].bind.basis));
        out.frame = glm::normalize(inverse * gripFrame(palm, along));
        out.middle = inverse * (.45f * out.length * along + thick * palm);
        out.tip = inverse * (.92f * out.length * along + .5f * thick * palm);
        model.shoulder = place(top).y - model.floor;
        const auto& [core, coreHalf] = model.lods[0].reach[model.chest];
        model.bust = coreHalf.x < 0.f ? 0.f : std::max(0.f, core.z + coreHalf.z - place(top).z);
        if (model.kind == KindCharacter) {
            // Passos da junta até a mão e a primeira junta da cadeia; zero ou menos se ela não é da mão.
            const auto climb = [&](uint32_t j, uint32_t& root) {
                int steps = 0;
                for (int32_t p = int32_t(j); p != int32_t(hand); p = model.bones[p].parent) {
                    if (p < 0) return -1;
                    root = uint32_t(p);
                    ++steps;
                }
                return steps;
            };
            // Direção da junta à primeira filha; sem filha, do pai até a junta.
            const auto aim = [&](uint32_t j) {
                for (uint32_t c : arm.moves[2])
                    if (model.bones[c].parent == int32_t(j)) return unit(place(c) - place(j), Forward);
                return unit(place(j) - place(uint32_t(model.bones[j].parent)), Forward);
            };
            const quat Rh = glm::conjugate(glm::quat_cast(model.bones[hand].bind.basis));
            const vec3 normal = Rh * out.frame * Up, across = Rh * out.frame * Right;
            static constexpr float fingerTurn[] = {60.f, 80.f, 50.f}, thumbTurn[] = {35.f, 35.f, 40.f};
            for (uint32_t j : arm.moves[2]) {
                uint32_t root{};
                const int steps = climb(j, root);
                if (steps <= 0) continue;
                const int depth = steps - 1;
                const vec3 d = aim(j), d0 = aim(root);
                const bool thumb = std::abs(glm::dot(d0, across)) > .5f;
                // O polegar fecha por cima dos dedos, e não ao lado deles.
                const vec3 side = glm::dot(d0, across) < 0.f ? -across : across;
                const vec3 axis = unit(glm::cross(d, thumb ? .5f * normal - .85f * side : normal), Right);
                // conj(Rj) é a rotação da junta na pose de repouso, do espaço local para o do modelo.
                const quat toLocal = glm::quat_cast(model.bones[j].bind.basis);
                const float turn = depth > 2 ? 0.f : glm::radians(thumb ? thumbTurn[depth] : fingerTurn[depth]);
                model.fingers[i].push_back({j, toLocal * axis, turn});
            }
        }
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
    if (model.kind != KindCreature) measureHands(model);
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
        if (clip.frames == 0) continue; // Clipe que o pacote não tem.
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
    Gesture gesture{};
    std::optional<Grip> reach;  // O que ele pega, no mundo.
    bool speaking{}; // Tem a palavra, mesmo nas pausas da voz.
    float scale = 1.f; // Altura relativa de figurante; 1 é o modelo.
    uint32_t cloth = 0; // Cor da roupa do figurante, de 1 a 15; zero deixa a do modelo.
    std::string_view state;
    std::optional<vec2> wishVelocity; // m/s desejada no mundo XZ.
    animation::Playback controller;
    const Model* item{}; // Aparelho preso à mão; nulo: nada.
};
// O corpo surge pronto quando entra em cena ou é posto em outro lugar.
bool appears(const Motion& m, vec3 feet) { return !m.seen || lengthSquared(feet - m.feet) > Leap * Leap; }

// Converte uma velocidade no mundo XZ para o plano do corpo (x para a direita, y para a frente).
vec2 bodyVelocity(vec2 worldXZ, float yaw) {
    const float s = std::sin(yaw), c = std::cos(yaw);
    return {worldXZ.y * s - worldXZ.x * c, worldXZ.x * s + worldXZ.y * c};
}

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

    void advance(const Model& model, Motion& m, const motion::Intent& intent, std::string_view instance, float dt,
                 float stoop = 0.f, std::string_view state = {}) { // `stoop`: metros que o corpo ainda desce para alcançar algo.
        if (m.profileRevision != profiles.revision()) {
            m.profile = &profiles.find(instance, model.id);
            m.profileRevision = profiles.revision();
        }
        motion::Intent active = intent;
        if (!state.empty()) active.state = m.profile->findState(state);
        const float depth = std::max(active.state == motion::None && active.tag == motion::Tag::Crouch ? m.profile->depth : 0.f, stoop);
        m.low += (depth - m.low) * approach(dt, 9.f, !m.seen);
        m.jumped = m.mover.advance(library, *m.profile, active, model.mapping->scale(), dt);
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
    // Fase das sílabas inventadas, sem gravação.
    m.voicePhase = std::fmod(m.voicePhase + dt, 100.f);
    // Quem foge ou treme de medo mostra isso no rosto mesmo sem humor escolhido.
    const Mood mood = cue.face.mood != Mood::Neutral ? cue.face.mood
                    : cue.imposed == RFear || cue.imposed == RShock ? Mood::Fear : Mood::Neutral;
    for (size_t i = 0; i < m.mood.size(); ++i)
        m.mood[i] += (float(i == size_t(mood)) * scalar(cue.face.amount) - m.mood[i]) * approach(dt, 5.f, snap);
    // Ênfase, pálpebra e boca; medo e dor apressam o corpo, então vêm depois do humor.
    const bool speaking = scalar(actor.talk) > 0.f, recorded = speaking && actor.mouth.known;
    m.strain = std::max({m.wound, m.mood[size_t(Mood::Fear)], .6f * m.mood[size_t(Mood::Pain)]});
    enliven(m.lively, m.talk > .08f, recorded ? scalar(actor.mouth.stress) : 0.f, m.strain, seed, dt, snap);
    m.blink = std::max(scalar(actor.blink), eyelid(m.lively.blinkAge));
    // A boca segue a gravação da fala; sem ela, um movimento de sílabas inventado.
    vec4 mouth{};
    if (recorded) {
        const auto& voice = actor.mouth; // Aberta por inteiro, a boca parece gritar.
        mouth = {.50f * scalar(voice.open), .85f * scalar(voice.lips), .60f * scalar(-voice.lips), scalar(voice.shut)};
    } else if (speaking) {
        const float t = m.voicePhase;
        const float env = std::clamp(.5f + .35f * std::sin(t * 13.7f) + .25f * std::sin(t * 21.3f + 1.3f), 0.f, 1.f);
        mouth = {.10f + .48f * env, (1.f - .8f * env) * scalar(.20f + .40f * std::sin(t * 8.3f + .7f)), 0.f, 0.f};
    }
    m.mouth += (mouth - m.mouth) * approach(dt, speaking ? 55.f : 14.f, snap);
    const bool hurt = m.wound > Lame || targetWound > Lame;
    int source = cue.imposed;
    if (source == Roam && !cue.march && speed < (m.source == Roam ? .06f : .15f)) {
        if (m.talk > .08f) source = RTalk;
        else if (hurt && cue.state.empty()) source = RPain;
    }
    // Clipe que o personagem não tem: a base de movimento toma o lugar; `m.source` nunca aponta para vazio.
    if (source != Roam && !has(model, source)) source = Roam;
    // Quem estava sentado levanta antes de fazer outra coisa em pé, com o clipe de sentar de trás para a frente; sair andando corta a espera.
    const bool rose = m.rising;
    m.rising = !snap && !cue.march && speed < .15f && standing(source) && m.source == RSit && m.clipTime[RSit] > .6f;
    if (m.rising) source = RSit;
    const float given = m.rising ? -1.f : cue.seconds;
    m.changed = source != m.source || (m.rising && !rose) || (source != Roam && given >= 0.f && given + .02f < m.posed);
    if (m.changed) m.half = standing(source) && standing(m.source) ? Settle : 2.f * Settle;
    if (source == Roam) {
        if (cue.march) intent.velocity = {0.f, cue.march};
        else if (cue.wishVelocity && finite(*cue.wishVelocity))
            intent.wishVelocity = bodyVelocity(*cue.wishVelocity, actor.yaw);
        intent.tag = hurt ? motion::Tag::Limp : cue.posture;
        captures.advance(model, m, intent, id, dt, 0.f, cue.state);
    } else {
        m.jumped = false;
        const Clip& clip = model.clips[source];
        float& time = m.clipTime[source];
        if (source != m.source) {
            // Sentado num assento, estados recém-carregados e quem já estava no chão começam na pose final.
            const bool down = m.source == RFall || m.source == RDie || m.source == RCarried || m.source == RSit ||
                              m.source == RSleep;
            time = snap || (source == RSit && cue.seat) || (down && (source == RFall || source == RDie)) ? clip.duration : 0.f;
        }
        time = m.rising ? std::max(0.f, std::min(time, clip.duration) - 1.4f * dt)
             : given >= 0.f ? given // cursor() limita ao clipe.
             : clip.loops() ? std::fmod(time + dt, clip.duration)
                            : std::min(time + dt, clip.duration);
    }
    m.source = source;
    m.posed = given;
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
// Quanto o tronco desce para alcançar o que as mãos pegam; o que está baixo pede joelhos dobrados.
float stoopFor(const Model& model, const HandTargets& hands, float floor) {
    const float scale = model.mapping->scale();
    float stoop = 0.f;
    for (const auto& hand : hands)
        if (hand.weight > 0.f) {
            const float height = hand.point.y - floor;
            const float cap = .32f + .42f * kneel(height);
            stoop = std::max(stoop, std::clamp((model.shoulder - height) / scale - .62f, 0.f, cap) * hand.weight);
        }
    return stoop;
}
void advanceBane(const Model& model, Motion& m, const BanePose& pose, Captures& captures, float dt, bool snap) {
    // Ferimento apressa a respiração e a pisca, como nos moradores.
    m.strain = scalar(pose.hurt);
    enliven(m.lively, false, 0.f, m.strain, 99u, dt, snap);
    m.blink = eyelid(m.lively.blinkAge);
    // Sentado, quem anda é o veículo: o corpo não mede marcha.
    if (pose.ride) { m.at = pose.feet; m.facing = pose.yaw; }
    motion::Intent intent = measure(m, pose.feet, pose.yaw, dt, snap);
    if (pose.wishVelocity && finite(*pose.wishVelocity))
        intent.wishVelocity = bodyVelocity(*pose.wishVelocity, pose.yaw);
    intent.tag = scalar(pose.hurt) > Lame ? motion::Tag::Limp
               : pose.crouched            ? motion::Tag::Crouch
               : pose.aiming              ? motion::Tag::Armed
                                          : motion::Tag::Idle;
    captures.advance(model, m, intent, model.id, dt, pose.crouched ? 0.f : stoopFor(model, pose.hands, pose.feet.y),
                     pose.state);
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
// Leva a pose exibida até a nova fonte sem salto de posição nem de velocidade (Dead Blending): congela a pose exibida
// e sua velocidade com decaimento exponencial, evitando overshoot, e mistura na nova pose pela curva de mola crítica.
// `feet` e `yaw` entram com o lugar do corpo e saem com o exibido. Devolve quanto da troca de fonte ainda aparece.
float settle(Motion& m, uint32_t count, auto&& compose, Skeleton& local, vec3& feet, float& yaw, float dt, bool snap) {
    compose(local);
    float left = 0.f;
    if (snap || m.shown.size() != count) {
        m.shown.assign(local.begin(), local.begin() + count);
        m.before = m.shown;
        m.frozen.assign(count, {});
        m.feetGap = {};
        m.yawGap = 0.f;
        m.since = 1e3f;
        m.blendSince = 1e3f;
        m.changeHalf = m.blendHalf = Settle;
    } else {
        if (m.jumped && !m.changed) {
            const float poseCost = m.mover.trace().poseCost;
            m.half = std::clamp(.055f + .045f * std::sqrt(std::max(0.f, std::isfinite(poseCost) ? poseCost : 0.f)),
                                .055f, .14f);
        }
        if (m.changed || m.jumped) {
            constexpr float MaxLinear = 6.f, MaxAngular = 12.f;
            const float inv = m.step > 1e-4f ? 1.f / m.step : 0.f;
            m.frozen.resize(count);
            for (uint32_t j = 0; j < count; ++j) {
                const Pose &shown = m.shown[j], &before = m.before[j];
                vec3 rate = inv > 0.f ? (shown.origin - before.origin) * inv : vec3{0.f};
                if (!finite(rate)) rate = vec3{0.f};
                else if (const float s = glm::length(rate); s > MaxLinear) rate *= MaxLinear / s;
                vec3 angular = inv > 0.f ? rotationOf(shown.rotation * glm::conjugate(before.rotation)) * inv : vec3{0.f};
                if (!finite(angular)) angular = vec3{0.f};
                else if (const float s = glm::length(angular); s > MaxAngular) angular *= MaxAngular / s;
                m.frozen[j] = {shown.origin, rate, angular, shown.rotation};
            }
            m.blendSince = 0.f;
            m.blendHalf = std::max(m.half, 1e-3f);
        }
        if (m.changed) {
            m.feetGap = m.feet - feet;
            m.yawGap = std::remainder(m.yaw - yaw, Tau);
            m.since = 0.f;
            m.changeHalf = std::max(m.half, 1e-3f);
        }
        m.since += dt;
        m.blendSince += dt;
        const float w = 2.f * std::numbers::ln2_v<float> / std::max(m.blendHalf, 1e-3f);
        const float remain = (1.f + w * m.blendSince) * std::exp(-w * m.blendSince);
        if (remain > 1e-4f) {
            const float step = dt > 0.f ? -std::expm1(-w * dt) / w : 0.f;
            const float keep = dt > 0.f ? std::exp(-w * dt) : 1.f;
            const float alpha = 1.f - remain;
            for (uint32_t j = 0; j < count; ++j) {
                auto& f = m.frozen[j];
                if (dt > 0.f) {
                    f.origin += f.rate * step;
                    f.rotation = glm::normalize(rotate(f.angular * step) * f.rotation);
                    f.rate *= keep;
                    f.angular *= keep;
                }
                local[j] = {glm::mix(f.origin, local[j].origin, alpha),
                            glm::normalize(glm::slerp(f.rotation, local[j].rotation, alpha))};
            }
        }
        const float wc = 2.f * std::numbers::ln2_v<float> / std::max(m.changeHalf, 1e-3f);
        left = (1.f + wc * m.since) * std::exp(-wc * m.since);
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
// `plane`: quanto do desvio lateral se desfaz, levando a junta para o plano de `fold`.
void reach(const Limb& limb, std::span<Pose> world, const Pose& target, vec3 fold, float plane = 0.f) {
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
    if (const vec3 across = glm::cross(away, side); plane > 0.f && lengthSquared(across) > 1e-8f) {
        const vec3 lateral = glm::normalize(across);
        out -= plane * glm::dot(out, lateral) * lateral;
    }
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
// O joelho dobra para a frente da bacia, sem cair para dentro nem abrir para fora.
void reachLeg(const Leg& leg, std::span<Pose> world, const Pose& foot, vec3 front) {
    constexpr float Tracked = .85f;
    reach(leg.limb, world, foot, front, Tracked);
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
        const auto& leg = model.legs[i];
        reachLeg(leg, world, {target.ankles[i], world[leg.limb.joints[2]].rotation}, front);
    }
    for (uint32_t j = 0; j < model.joints; ++j) {
        const int32_t parent = model.bones[j].parent;
        if (parent < 0) { local[j] = world[j]; continue; }
        const quat inverse = glm::conjugate(world[parent].rotation);
        local[j] = {inverse * (world[j].origin - world[parent].origin), glm::normalize(inverse * world[j].rotation)};
    }
}
// Braço que não alcança o punho G. Dentro do alcance é o IK rígido; além dele, o IK vai ao ponto S+(G-S)/k, ainda
// ao alcance, e a afim A = I+(k-1)uuT em torno do ombro S leva o punho até G. A mão é rígida e só translada.
// A afim vai na pele dos ossos do braço (drawLead), não no `world`, que fica rígido.
struct ArmStretch {
    vec3 shoulder{};
    mat3 affine{1.f};
    bool on = false;
};
ArmStretch stretchArm(const Limb& limb, std::span<Pose> world, const Pose& wanted, vec3 fold) {
    const auto [top, middle, tip] = limb.joints;
    const vec3 root = world[top].origin;
    const float a = glm::length(world[middle].origin - root), b = glm::length(world[tip].origin - world[middle].origin);
    const float reachable = .97f * (a + b);
    const vec3 gap = wanted.origin - root;
    const float length = glm::length(gap);
    if (length <= reachable) {
        reach(limb, world, wanted, fold);
        return {};
    }
    const float k = length / reachable;
    const vec3 u = gap / length;
    reach(limb, world, {root + gap / k, wanted.rotation}, fold);
    const vec3 slide = wanted.origin - world[tip].origin;
    for (uint32_t j : limb.moves[2]) world[j].origin += slide;
    return {root, mat3{1.f} + (k - 1.f) * glm::outerProduct(u, u), true};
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
           bool upright, bool anchored, float dt, bool snap,
           const animation::Playback* rootPlay = nullptr, animation::RootFeet root = {}) {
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
    if (root.contactWeight > 0.f) contact = contact * (1.f - root.contactWeight) + root.contact;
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
        const auto under = [&](vec2 p) {
            if (rootPlay && rootPlay->rootGround)
                return rootPlay->rootGround(rootPlay->rootGroundContext, {p.x, feet.y, p.y});
            return ground ? ground({p.x, feet.y, p.y}) : feet.y;
        };
        if (!h.held || arrived || snap) h.ground = std::max(under(h.sole[0]), under(h.sole[1]));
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
        reachLeg(leg, world, within(leg, hip, tiptoe(leg, hip, target[i], m.footholds[i].plant * m.footing)), front);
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

// Vira a cabeça e os olhos para `target`, no espaço do corpo; sem ele, os olhos passeiam. Devolve quanto a íris
// anda sobre o olho e põe as pálpebras em `face`. `nod` é a guinada e a elevação que a fala soma ao olhar.
vec3 look(const Model& model, Attention& a, std::span<Pose> world, std::optional<vec3> target, bool awake, vec2 nod,
          uint32_t seed, Expression& face, float dt, bool snap) {
    constexpr vec2 Turned{.95f, .38f}, Rolled{.40f, .26f}; // Até onde vão a cabeça e os olhos.
    constexpr float Raised = .2f;
    // O pescoço ajuda no giro e quase não se ergue: erguido, ele sai da gola.
    constexpr std::array<vec2, 2> Shares{vec2{.4f, .15f}, vec2{.6f, .85f}};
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
            goal.y = std::min(goal.y, Raised); // O resto da altura fica com os olhos.
        }
    }
    vec2 gap = snap ? vec2{} : a.head - goal;
    if (snap) a.headRate = {};
    else Spring(.15f, dt)(gap, a.headRate);
    a.head = goal + gap;
    const vec2 aimed = a.head + nod;
    if (glm::dot(aimed, aimed) > 1e-8f) {
        for (size_t part = 0; part < model.nape.size(); ++part) {
            const auto& moved = model.nape[part];
            if (moved.empty()) continue;
            const vec2 share = model.nape[0].empty() ? vec2{1.f} : Shares[part];
            const quat front = head.rotation * rest;
            const quat turned = front * glm::angleAxis(aimed.x * share.x, Up) * glm::angleAxis(-aimed.y * share.y, Right) *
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
    uint32_t vertices{};

    void clear() {
        bodies.clear();
        palette.clear();
        vertices = 0;
    }
    void add(const Model& model, const void* id, const Lod& mesh, const Expression& expression, vec3 origin,
             std::span<const Transform> skin, std::span<const Mark> marks, float collapse = 1.f, vec3 gaze = {},
             vec3 surface = vec3{1.f}, vec3 sway = {}, float scale = 1.f, uint32_t cloth = 0) {
        const auto byte = [](float v) { return uint32_t(std::lround(scalar(.5f * v) * 255.f)); };
        uint32_t count = 0;
        for (const auto& mark : marks.first(std::min(marks.size(), MaxMarks)))
            if (const auto marking = marked(model, mark)) {
                const size_t at = palette.size();
                palette.resize(at + 2);
                std::memcpy(&palette[at], &*marking, sizeof(Marking));
                ++count;
            }
        ActorBody body{{mesh.source, mesh.count, vertices, uint32_t(palette.size()), origin, collapse, gaze, mesh.morphs,
                        expression, sway, byte(surface.x) | byte(surface.y) << 8u | byte(surface.z) << 16u | count << 24u | cloth << 28u},
                       mesh.bands};
        vec3 low{std::numeric_limits<float>::max()}, high{std::numeric_limits<float>::lowest()};
        for (size_t j = 0; j < skin.size(); ++j) {
            // Figurante maior ou menor: a transformação inteira cresce a partir da origem do corpo.
            const auto& [joint, at] = skin[j];
            const mat3 basis = scale * joint;
            const vec3 offset = scale * at;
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
        // A caixa cobre o balanço da ponta do cabelo.
        body.bounds = {origin + (low + high) * .5f, (high - low) * .5f + glm::abs(sway)};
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

// As juntas vêm do pai para o filho: entre duas partes perdidas, vale a âncora mais alta. Sem `severed`, só as que
// não têm corte na malha.
std::array<uint8_t, MaxBones> anchorsOf(const Model& model, std::span<const std::string_view> lost, bool severed = true) {
    std::array<uint8_t, MaxBones> anchor;
    anchor.fill(MaxBones);
    for (auto id : lost)
        if (const auto part = std::ranges::find(model.parts, id, &Part::id); part != model.parts.end() &&
            (severed || !model.severs(size_t(part - model.parts.begin()))))
            for (const auto [joint, to] : part->joints) anchor[joint] = std::min(anchor[joint], to);
    return anchor;
}

JointSet jointsOf(const Model& model, std::span<const std::string_view> lost) {
    JointSet set{};
    if (lost.empty()) return set;
    const auto anchor = anchorsOf(model, lost);
    for (uint32_t j = 0; j < model.joints; ++j) if (anchor[j] != MaxBones) set[j / 32] |= 1u << j % 32;
    return set;
}

// Se todas as juntas de `inner` são também de `outer`.
bool within(const Part& inner, const Part& outer) {
    return std::ranges::all_of(inner.joints, [&](Part::Joint own) {
        return std::ranges::find(outer.joints, own.joint, &Part::Joint::joint) != outer.joints.end();
    });
}

// A malha sem as partes com corte que saíram do corpo ou, com `piece`, só a dessa parte. Usa os mesmos vértices.
const Lod& partial(Model& model, size_t k, std::span<const std::string_view> lost, std::string_view piece) {
    const Lod& whole = model.lods[k];
    if (whole.cuts.empty() || (lost.empty() && piece.empty())) return whole;
    // O que leva `part` consigo ao sair do corpo.
    const auto takes = [&](std::string_view id, const Part& part) {
        const auto outer = std::ranges::find(model.parts, id, &Part::id);
        return outer != model.parts.end() && model.severs(size_t(outer - model.parts.begin())) && within(part, *outer);
    };
    uint64_t mask = piece.empty(); // Bit 0: o corpo; daí em diante, cada corte.
    for (size_t i = 0; i < whole.cuts.size(); ++i) {
        const Part& part = model.parts[whole.cuts[i].part];
        if (!piece.empty() && !takes(piece, part)) continue;
        const bool gone = std::ranges::any_of(lost, [&](std::string_view id) {
            if (id == piece || !takes(id, part)) return false;
            return piece.empty() || takes(piece, *std::ranges::find(model.parts, id, &Part::id));
        });
        if (!gone) mask |= uint64_t(2) << i;
    }
    if (mask == (uint64_t(2) << whole.cuts.size()) - 1) return whole;
    const auto [found, fresh] = model.partials.try_emplace(mask << 1 | k);
    Lod& out = found->second;
    if (!fresh) return out;

    const auto region = [&](uint32_t vertex) {
        const auto next = std::ranges::upper_bound(whole.cuts, vertex, {}, &Cut::first);
        return size_t(next - whole.cuts.begin());
    };
    const auto first = [&](size_t i) { return i == 0 ? 0u : i > whole.cuts.size() ? whole.count : whole.cuts[i - 1].first; };
    uint32_t low = whole.count, high = 0;
    for (size_t i = 0; i <= whole.cuts.size(); ++i)
        if (mask >> i & 1) low = std::min(low, first(i)), high = std::max(high, first(i + 1));
    if (low >= high) low = high = 0;
    out.source = whole.source + low;
    out.count = high - low;
    out.morphs = whole.morphs;
    const uint32_t* in = whole.indices.data();
    for (size_t band = 0; band < 3; ++band) {
        for (uint32_t t = 0; t < whole.bands[band]; t += 3) {
            if (!(mask >> region(in[t]) & 1)) continue;
            for (uint32_t c = 0; c < 3; ++c) out.indices.push_back(in[t + c] - low);
            out.bands[band] += 3;
        }
        in += whole.bands[band];
    }
    out.reach = whole.reach;
    if (!piece.empty())
        for (uint32_t j = 0; j < model.joints; ++j) {
            const auto& own = std::ranges::find(model.parts, piece, &Part::id)->joints;
            if (std::ranges::find(own, j, &Part::Joint::joint) == own.end()) out.reach[j] = {{}, vec3{-1.f}};
        }
    return out;
}

// Quem perdeu um apoio pende para o lado dele. Sem metade deles o corpo desce, e os que sobraram se abrem até o chão.
void slump(const Model& model, Motion& m, std::span<const std::string_view> lost, bool alive, Skeleton& world, float dt,
           bool snap) {
    if (model.supports.empty()) return;
    const auto gone = [&](const Support& s) {
        return std::ranges::find(lost, std::string_view{model.parts[s.part].id}) != lost.end();
    };
    vec2 middle{}, away{};
    float missing = 0.f, hip = 0.f;
    for (const auto& s : model.supports) middle += s.at / float(model.supports.size());
    for (const auto& s : model.supports) {
        hip += s.hip / float(model.supports.size());
        if (gone(s)) ++missing, away += s.at - middle;
    }
    vec3 want{};
    if (alive && missing > 0.f) {
        if (2.f * missing >= float(model.supports.size())) want.x = -.55f * hip;
        else {
            const float drop = .24f * hip;
            const vec2 lean = away * (-.6f * drop / std::max(glm::dot(away, away), 1e-4f));
            want = {-.4f * drop, lean.x, lean.y};
        }
    }
    m.slump += (want - m.slump) * approach(dt, 5.f, snap);
    if (glm::dot(m.slump, m.slump) < 1e-8f) return;
    const vec3 pivot{middle.x, model.floor, middle.y};
    const quat tilt = turn(Up, glm::normalize(vec3{-m.slump.y, 1.f, -m.slump.z}));
    std::array<float, MaxBones> before;
    for (uint32_t j = 0; j < model.joints; ++j) {
        auto& at = world[j];
        before[j] = at.origin.y;
        at = {pivot + tilt * (at.origin - pivot) + Up * m.slump.x, glm::normalize(tilt * at.rotation)};
    }
    for (const auto& s : model.supports) {
        const vec3 joint = world[s.root].origin, limb = world[s.foot].origin - joint;
        const float rise = before[s.foot] - world[s.foot].origin.y, reach = glm::length(limb);
        if (gone(s) || rise < .005f || reach < 1e-4f) continue;
        const vec3 out = unit(vec3{joint.x - pivot.x, 0.f, joint.z - pivot.z}, Right);
        const float to = std::asin(std::clamp((limb.y + rise) / reach, -1.f, .3f));
        const float by = std::clamp(to - std::atan2(limb.y, glm::dot(limb, out)), -1.5f, 1.5f);
        const quat open = glm::angleAxis(by, glm::cross(out, Up));
        for (const auto [j, anchor] : model.parts[s.part].joints)
            world[j] = {joint + open * (world[j].origin - joint), glm::normalize(open * world[j].rotation)};
    }
}

// Recolhe à âncora as partes sem corte que saíram do corpo; `at` dá onde está uma junta.
void gather(const Model& model, std::span<const std::string_view> lost, std::span<Transform> transforms, auto&& at) {
    if (lost.empty()) return;
    const auto anchor = anchorsOf(model, lost, false);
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
    m.frozen.assign(model.channels, {});
    m.since = 1e3f;
    m.blendSince = 1e3f;
    m.jumped = false;
    m.footholds = {};
    m.velocity = {};
    m.sink = m.footing = 0.f;
    m.source = Fallen;
    m.lost = jointsOf(model, lost);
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
    const float fresh = settle(m, model.joints, [&](Skeleton& out) {
        if (roams) roam(model, library, m, 0.f, out, world);
        else sampleLocal(model, clip, time, out);
    }, local, feet, yaw, dt, snap);
    auto ease = [&]<class T>(T& shown, T& gap, T& value) {
        if (snap) gap = T{0.f};
        else if (m.changed) gap = shown - value;
        value += gap * fresh;
        shown = value;
    };
    for (size_t i = 0; i < Shapes; ++i) ease(m.expression[i], m.expressionGap[i], expression[i]);
    solveWorld(model, local, world);
    m.lost = jointsOf(model, pose.lost);
    slump(model, m, pose.lost, pose.alive, world, dt, snap);

    const float norm = glm::dot(pose.orientation, pose.orientation);
    const quat orientation = std::isfinite(norm) && norm > 1e-6f ? pose.orientation * (1.f / std::sqrt(norm))
                                                                 : quat{1.f, 0.f, 0.f, 0.f};
    if (model.mapping) {
        const vec3 front = orientation * Forward;
        m.yaw = std::atan2(front.x, front.z);
        stand(model, m, world, feet, m.yaw, ground, roams, true, dt, snap);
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
// Dobra as juntas do tronco (spineMask) em torno da espinha, no mundo; a respiração e a mira usam.
void bendSpine(const Model& model, Skeleton& world, const quat& delta) {
    const vec3 pivot = world[model.spine].origin;
    for (uint32_t j = 0; j < model.joints; ++j) {
        if (!model.spineMask[j]) continue;
        auto& p = world[j];
        p.origin = pivot + delta * (p.origin - pivot);
        p.rotation = glm::normalize(delta * p.rotation);
    }
}
// Onde ficam os punhos para as mãos tocarem os alvos.
std::array<Pose, 2> wrists(const Model& model, const HandTargets& hands) {
    std::array<Pose, 2> out{};
    for (size_t i = 0; i < hands.size(); ++i) {
        const auto& palm = model.palms[i];
        const quat turned = glm::normalize(gripFrame(hands[i].palm, hands[i].fingers) * glm::conjugate(palm.frame));
        out[i] = {hands[i].point - turned * glm::mix(palm.middle, palm.tip, hands[i].tip), turned};
    }
    return out;
}
// O que os braços não alcançam, o tronco completa, até `most` radianos; o pescoço e a cabeça desfazem parte do giro.
void lean(const Model& model, Skeleton& world, const HandTargets& hands, const std::array<Pose, 2>& goal, float most) {
    vec3 bent{};
    for (int pass = 0; pass < 5; ++pass) {
        vec3 turned{};
        float count = 0.f;
        for (size_t i = 0; i < hands.size(); ++i) {
            if (hands[i].weight <= 0.f || model.palms[i].length <= 0.f) continue;
            count += 1.f;
            const auto [top, middle, tip] = model.arms[i].joints;
            const vec3 shoulder = world[top].origin, away = goal[i].origin - shoulder;
            const vec3 lever = shoulder - world[model.spine].origin;
            const float span = glm::distance(shoulder, world[middle].origin) +
                               glm::distance(world[middle].origin, world[tip].origin);
            const float lack = glm::length(away) - .97f * span;
            if (lack > 0.f)
                turned += hands[i].weight * lack / glm::length(lever) * unit(glm::cross(lever, away), Right);
        }
        if (lengthSquared(turned) < 1e-8f) break;
        turned /= count;
        if (const float whole = glm::length(bent + turned); whole > most) turned = (bent + turned) * (most / whole) - bent;
        bent += turned;
        bendSpine(model, world, rotate(turned));
    }
    if (bent == vec3{0.f}) return;
    const float share = model.nape[0].empty() ? .6f : .3f;
    for (size_t part = 0; part < model.nape.size(); ++part) {
        if (model.nape[part].empty()) continue;
        const quat back = rotate(-share * bent);
        const vec3 pivot = world[part ? model.head : uint32_t(model.bones[model.head].parent)].origin;
        for (uint32_t j : model.nape[part])
            world[j] = {pivot + back * (world[j].origin - pivot), glm::normalize(back * world[j].rotation)};
    }
}
// Fecha os braços nos alvos, por último, e guarda onde cada mão ficou. Com `first`, o braço que não alcança estica.
std::array<ArmStretch, 2> grasp(const Model& model, Motion& m, Skeleton& world, const HandTargets& hands,
                                const std::array<Pose, 2>& goal, vec3 origin, const quat& facing, bool first) {
    const vec3 front = frontOf(model, world);
    std::array<ArmStretch, 2> stretch{};
    for (size_t i = 0; i < hands.size(); ++i) {
        const auto& palm = model.palms[i];
        if (palm.length <= 0.f) continue;
        const auto& arm = model.arms[i];
        const Pose& hand = world[arm.joints[2]];
        const vec3 out = i ? -Right : Right;
        if (hands[i].weight > 0.f) {
            const Pose wanted = blendPose(hand, goal[i], std::min(hands[i].weight, 1.f));
            const vec3 fold = -Up - .5f * front + .35f * out;
            if (first) stretch[i] = stretchArm(arm, world, wanted, fold);
            else reach(arm, world, wanted, fold);
        }
        m.palms[i] = origin + facing * (hand.origin + hand.rotation * glm::mix(palm.middle, palm.tip, hands[i].tip));
    }
    return stretch;
}

// Os gestos que cada humor pede na fala, na ordem de Mood.
constexpr std::array<std::array<Gesture, 3>, 5> SpeechGestures{{
    {Gesture::Explain, Gesture::Refuse, Gesture::Explain}, {Gesture::Wring, Gesture::Refuse, Gesture::Head},
    {Gesture::Point, Gesture::Explain, Gesture::Crossed}, {Gesture::Explain, Gesture::Heart, Gesture::Wave},
    {Gesture::Heart, Gesture::Head, Gesture::Wring}}};
// O gesto do momento: o pedido vale sempre; no automático, só na fala, conforme o humor e com pausas.
void choose(Gesturing& g, Gesture asked, bool talking, const std::array<float, 5>& moods, uint32_t seed, float dt) {
    g.age += dt;
    const auto start = [&](Gesture next) {
        if (next == g.now) return;
        g.now = next;
        g.age = 0.f;
    };
    if (asked != Gesture::Auto) return start(asked);
    if (!talking) {
        g.lasts = 0.f;
        g.rest = .15f;
        return start(Gesture::None);
    }
    if ((g.lasts -= dt) > 0.f) return;
    const auto next = [&] { return draw(++g.turns * 2654435761u ^ (seed + 3u) * 7919u); };
    if (g.now != Gesture::None) {
        g.rest = .5f + .9f * next();
        return start(Gesture::None);
    }
    if ((g.rest -= dt) > 0.f) return;
    size_t mood = 0; // O neutro não tem peso próprio: vale quando nenhum outro aparece.
    for (size_t i = 1; i < moods.size(); ++i)
        if (moods[i] > .25f && (!mood || moods[i] > moods[mood])) mood = i;
    const auto& list = SpeechGestures[mood];
    size_t pick = std::min(size_t(next() * float(list.size())), list.size() - 1);
    if (list[pick] == g.last) pick = (pick + 1) % list.size();
    g.last = list[pick];
    g.lasts = 2.2f + 1.4f * next();
    start(g.last);
}
// As mãos de um NPC neste quadro: o gesto e, por cima, o objeto que ele pega.
void gesticulate(const Model& model, Motion& m, const Cue& cue, Skeleton& world, vec3 origin, const quat& facing,
                 uint32_t seed, float dt, bool snap) {
    auto& g = m.gesturing;
    if (snap) g = {.turns = seed * 31u};
    const bool able = cue.actor.alive && (m.source == Roam || m.source == RIdle || m.source == RStand ||
                                          m.source == RSit || m.source == RTalk);
    const bool still = able && glm::length(vec2{m.velocity[1].x, m.velocity[1].z}) < .8f;
    choose(g, still ? cue.gesture : Gesture::None, cue.speaking, m.mood, seed, dt);
    const auto wanted = gesturePose(g.now, g.age, scalar(m.lively.stress), seed);
    const vec3 front = frontOf(model, world);
    for (size_t i = 0; i < wanted.size(); ++i) {
        const auto& want = wanted[i];
        const auto& arm = model.arms[i];
        if (model.palms[i].length <= 0.f || (want.weight <= 0.f && g.weight[i] <= 0.f)) continue;
        const auto [top, middle, tip] = arm.joints;
        const vec3 shoulder = world[top].origin, mirror{i ? -1.f : 1.f, 1.f, 1.f};
        const float span = glm::distance(shoulder, world[middle].origin) +
                           glm::distance(world[middle].origin, world[tip].origin);
        if (want.weight > 0.f) {
            const Pose to{shoulder + span * mirror * want.point,
                          glm::normalize(gripFrame(mirror * want.palm, mirror * want.fingers) *
                                         glm::conjugate(model.palms[i].frame))};
            g.hands[i] = g.weight[i] > 0.f ? blendPose(g.hands[i], to, approach(dt, 12.f, false)) : to;
            // Folga à frente do peito, suavizada como a mão para não saltar ao sair do gesto.
            const float bust = model.bust + .12f * want.point.z * span;
            g.above[i] = g.weight[i] > 0.f ? g.above[i] + (bust - g.above[i]) * approach(dt, 12.f, false) : bust;
        }
        g.weight[i] = snap ? want.weight : moveToward(g.weight[i], want.weight, dt / (want.weight > 0.f ? .32f : .38f));
        Pose hand = blendPose(world[tip], g.hands[i], smooth(0.f, 1.f, g.weight[i]));
        // No caminho a mão contorna o tronco, em vez de cruzá-lo; `z` do gesto diz qual delas fica por cima.
        if (std::abs(hand.origin.x) < std::abs(shoulder.x) + .06f * span)
            hand.origin.z = std::max(hand.origin.z, shoulder.z + g.above[i]);
        const vec3 out = mirror.x * Right;
        // Com as mãos diante do peito, o cotovelo vai para a frente e para fora; fora do gesto, mantém o último polo.
        if (g.now != Gesture::None) {
            const bool folded = g.now == Gesture::Crossed || g.now == Gesture::Heart || g.now == Gesture::Wring;
            const vec3 aim = g.now == Gesture::Hips          ? out - .6f * front
                             : folded                        ? -.7f * Up + .45f * front + .75f * out
                                                             : -Up - .3f * front + .45f * out;
            auto& pole = g.pole[i];
            pole = pole == vec3{0.f} || g.weight[i] <= 0.f ? aim : pole + (aim - pole) * approach(dt, 8.f, false);
        }
        reach(arm, world, hand, g.pole[i]);
    }

    HandTargets hold{};
    if (cue.reach && able) {
        const quat inverse = glm::conjugate(facing);
        const vec3 at = inverse * (cue.reach->point - origin);
        if (g.grasp[0] <= 0.f && g.grasp[1] <= 0.f) g.side = at.x > 0.f ? 0 : 1;
        g.held = {.point = at, .palm = -(inverse * cue.reach->normal), .fingers = Up, .open = .15f};
    }
    for (size_t i = 0; i < hold.size(); ++i) {
        const bool holds = cue.reach && able && i == g.side;
        g.grasp[i] = moveToward(g.grasp[i], float(holds), dt / (holds ? .22f : .30f));
        if (g.grasp[i] <= 0.f) continue;
        hold[i] = g.held;
        hold[i].weight = smooth(0.f, 1.f, g.grasp[i]);
    }
    const auto goal = wrists(model, hold);
    lean(model, world, hold, goal, .55f);
    grasp(model, m, world, hold, goal, origin, facing, false);
}
// Um ponto na nuca, que gira com a cabeça, no mundo; a ponta solta do cabelo se prende a ele.
vec3 napePoint(const Model& model, const Pose& head, const quat& facing, vec3 origin) {
    const quat rest = glm::quat_cast(model.bones[model.head].bind.basis);
    return origin + facing * (head.origin + head.rotation * rest * vec3{0.f, .12f, -.07f});
}

// A máquina de estados sobre a pose da locomoção: cada camada entra com o peso dela; sem clipe, é a locomoção. A
// árvore de mistura vira uma pose só antes de entrar. O clipe é procurado uma vez por fonte, não por junta.
bool sameRig(const Model& model, const animation::ModelPoses& poses) {
    return std::ranges::equal(poses.parents, model.bones, {}, {}, &Bone::parent);
}
// A junta `j` de um clipe externo, entre os dois quadros do instante.
Pose clipJoint(const animation::ClipPoses::Span& at, uint32_t j) {
    const auto read = [](const float* v) { return Pose{{v[0], v[1], v[2]}, quat{v[6], v[3], v[4], v[5]}}; };
    const size_t first = size_t(j) * animation::ClipPoses::Stride;
    return blendPose(read(at.a + first), read(at.b + first), at.amount);
}
void blendStates(const Model& model, const animation::Playback& play, Skeleton& local) {
    if (!sameRig(model, *play.poses)) return; // Outro esqueleto.
    const Skeleton blended = animation::fold(
        play.sources,
        [&](const animation::Source& source) {
            Skeleton out = local;
            if (source.clip.empty()) return out;
            const auto found = play.poses->clips.find(source.clip);
            if (found == play.poses->clips.end()) return out; // Vínculo trocado antes do próximo passo.
            const auto at = found->second.at(!found->second.root.empty() && source.poseSeconds >= 0.f
                                                 ? source.poseSeconds : source.seconds, model.joints);
            for (uint32_t j = 0; j < model.joints; ++j) out[j] = clipJoint(at, j);
            return out;
        },
        [&](Skeleton a, const Skeleton& b, float weight) {
            for (uint32_t j = 0; j < model.joints; ++j) a[j] = blendPose(a[j], b[j], weight);
            return a;
        });
    local = blended;
}

// Fecha os dedos de uma mão, `amount` da pega inteira.
void curlHand(const Model& model, Skeleton& local, size_t side, float amount) {
    for (const auto& f : model.fingers[side])
        local[f.joint].rotation = glm::normalize(local[f.joint].rotation * glm::angleAxis(amount * f.turn, f.axis));
}
// Cada aparelho vai colado à mão que o leva. `id` o distingue entre um quadro e outro.
void drawClasped(const Model& model, const Model& item, const void* id, const Skeleton& world, const quat& facing,
                 vec3 origin, Crowd& out, float scale = 1.f) {
    const size_t side = item.held.left ? 0 : 1;
    const auto& clasp = item.held.main;
    const auto& palm = model.palms[side];
    const Pose& hand = world[model.arms[side].joints[2]];
    const quat held = hand.rotation * palm.frame * glm::conjugate(gripFrame(clasp.palm, clasp.fingers));
    const vec3 at = hand.origin + hand.rotation * palm.middle - held * clasp.grip;
    const Transform place{glm::mat3_cast(facing * held), facing * at};
    out.add(item, id, item.lods[0], {}, origin, std::span{&place, 1}, {}, 1.f, {}, vec3{1.f}, {}, scale);
}

// Peso de cada junta na máscara da camada, da região mais larga à mais específica. Nenhuma chega às pernas.
std::array<float, MaxChannels> maskOf(const Model& model, const animation::BoneLayer& layer) {
    using animation::Region;
    std::array<float, MaxChannels> out{};
    for (size_t r = 0; r < layer.mask.size(); ++r) {
        const float weight = layer.mask[r];
        if (weight < 0.f) continue;
        const auto paint = [&](std::span<const uint32_t> joints) {
            for (const uint32_t j : joints) out[j] = weight;
        };
        const auto region = Region(r);
        if (region == Region::Torso) {
            for (uint32_t j = 0; j < model.joints; ++j)
                if (model.spineMask[j]) out[j] = weight;
        } else if (region == Region::Head) {
            for (const auto& part : model.nape) paint(part);
        } else { // O braço inteiro ou só a mão, de um lado ou dos dois; arms[0] é o esquerdo.
            const size_t part = region >= Region::Hands ? 2 : 0;
            if (region != Region::RightArm && region != Region::RightHand) paint(model.arms[0].moves[part]);
            if (region != Region::LeftArm && region != Region::LeftHand) paint(model.arms[1].moves[part]);
        }
    }
    return out;
}
// As camadas autorais sobre a pose do estado, antes do apoio, das mãos e do olhar, cada uma nos ossos da máscara.
// A normal leva a pose ao clipe; a aditiva soma o que o clipe se afastou da referência, no referencial do pai.
void layerStates(const Model& model, const animation::Playback& play, Skeleton& local) {
    if (!sameRig(model, *play.poses)) return;
    for (const animation::BoneLayerState& state : play.boneLayers) {
        const animation::BoneLayer& layer = *state.spec;
        const auto found = play.poses->clips.find(layer.clip);
        if (state.weight <= 0.f || found == play.poses->clips.end()) continue;
        const auto at = found->second.at(state.seconds, model.joints);
        const auto mask = maskOf(model, layer);
        if (layer.mode == animation::LayerMode::Override) {
            for (uint32_t j = 0; j < model.joints; ++j)
                if (mask[j] > 0.f) local[j] = blendPose(local[j], clipJoint(at, j), state.weight * mask[j]);
            continue;
        }
        const auto reference = play.poses->clips.find(layer.reference);
        if (reference == play.poses->clips.end()) continue;
        const auto base = reference->second.at(layer.referenceSeconds, model.joints);
        for (uint32_t j = 0; j < model.joints; ++j) {
            const float weight = state.weight * mask[j];
            if (weight <= 0.f) continue;
            const Pose now = clipJoint(at, j), rest = clipJoint(base, j);
            local[j].origin += weight * (now.origin - rest.origin);
            const quat turned = now.rotation * glm::conjugate(rest.rotation);
            local[j].rotation = glm::normalize(glm::slerp(quat{1.f, 0.f, 0.f, 0.f}, turned, weight) * local[j].rotation);
        }
    }
}

struct ResidentSkin { std::vector<Transform> transforms; Expression expression{}; vec3 gaze{}, sway{}; };
struct ResidentSample { Skeleton world; vec3 feet; float yaw; animation::RootFeet root; float external; };

void prepareResident(const Model& model, Motion& m, const Cue& cue, const motion::Library& library,
                     float dt, bool snap, ResidentSample& sample) {
    const Actor& actor = cue.actor;
    Skeleton local{};
    auto& [world, feet, yaw, root, external] = sample;
    feet = actor.feet;
    yaw = actor.yaw;
    settle(m, model.channels, [&](Skeleton& out) {
        if (m.source == Roam) return roam(model, library, m, 0.f, out, world);
        sampleLocal(model, model.clips[m.source], m.clipTime[m.source], out);
        lower(model, m.source, cue.seat, out);
    }, local, feet, yaw, dt, snap);
    root = cue.controller.rootFeet();
    if (root.weight > 0.f && !sameRig(model, *cue.controller.poses)) root = {};
    if (root.weight > 0.f) {
        feet = m.feet = actor.feet;
        yaw = m.yaw = actor.yaw;
        m.feetGap = {};
        m.yawGap = 0.f;
    }
    external = cue.controller.external();
    if (external > 0.f) blendStates(model, cue.controller, local);
    if (!cue.controller.boneLayers.empty()) layerStates(model, cue.controller, local);
    if (cue.item) { // Quem leva um aparelho fecha os dedos nele.
        const float close = cue.item->held.main.close;
        curlHand(model, local, cue.item->held.left ? 0 : 1, close > 0.f ? close : .5f);
    }
    // Vida do rosto: 0 deixa gestos e respiração parados; 2 é o máximo.
    const float life = std::min(seconds(cue.face.life), 2.f);
    solveWorld(model, local, world);
    // A respiração dobra o tronco no mundo: inspirar ergue o peito; medo e dor encurtam o fôlego.
    if (actor.alive) {
        float amplitude = std::min(life, 1.5f);
        if (!cue.controller.boneLayers.empty()) {
            float delta = 0.f;
            for (const auto& state : cue.controller.boneLayers)
                if (state.weight > 0.f && state.spec->adjustments)
                    delta += state.weight * (*state.spec->adjustments)[size_t(animation::Adjustment::Breath)];
            amplitude = std::clamp(amplitude + delta, 0.f, 1.5f);
        }
        bendSpine(model, world, glm::angleAxis(-amplitude * std::lerp(.0075f, .021f, m.strain) *
                                               (.5f - .5f * std::cos(Tau * m.lively.breath)), Right));
    }
}

void finishResident(const Model& model, Motion& m, const Cue& cue, const Ground& ground, const Lod& mesh, Crowd& out,
                    uint32_t seed, float dt, bool snap, ResidentSample& sample, ResidentSkin* cache) {
    const Actor& actor = cue.actor;
    auto& [world, feet, yaw, root, external] = sample;
    const float life = std::min(seconds(cue.face.life), 2.f);
    // Os contatos preparados da raiz se misturam aos da locomoção antes de assentar os pés.
    stand(model, m, world, feet, yaw, ground, standing(m.source) && (external < .5f || root.contactWeight > 0.f),
          !cue.march, dt, snap, root.contactWeight > 0.f ? &cue.controller : nullptr, root);
    const quat facing = glm::angleAxis(yaw, Up);
    const vec3 origin = feet - Up * model.floor;
    gesticulate(model, m, cue, world, origin, facing, seed, dt, snap);
    Expression expression{};
    // Dormindo, carregado ou caído, ninguém acompanha quem passa.
    const bool limp = m.source == RSleep || m.source == RCarried || m.source == RFall || m.source == RDie;
    std::optional<vec3> target;
    if (cue.target && cue.face.gaze != Gaze::Ahead) {
        const float distance = glm::distance(*cue.target, origin + facing * world[model.head].origin);
        const float range = cue.face.gaze == Gaze::Player ? 14.f : m.talk > .08f ? 6.f : 3.2f;
        if (distance > .25f && distance < range) target = glm::conjugate(facing) * (*cue.target - origin);
    }
    // A cabeça nunca fica parada: ondula devagar e desce o queixo na ênfase da voz.
    vec2 nod{};
    if (actor.alive && !limp) {
        const float t = m.lively.clock, phase = float(seed % 64u);
        nod = life * vec2{(.014f + .016f * m.talk) * std::sin(.83f * t + phase) + .010f * std::sin(1.71f * t),
                          .012f * std::sin(.61f * t + 2.f * phase) - .075f * m.lively.stress};
        // Sem ninguém para olhar, a cabeça se vira antes do corpo.
        if (!target && standing(m.source)) nod.x += std::clamp(.28f * m.velocity[1].y, -.6f, .6f);
    }
    const vec3 gaze = facing * look(model, m.attention, world, target, actor.alive && !limp, nod, seed, expression, dt, snap);
    m.sight.reset();
    if (model.eyes) {
        const auto& head = world[model.head];
        const quat front = head.rotation * glm::quat_cast(model.bones[model.head].bind.basis);
        m.sight = origin + facing * (head.origin + front * *model.eyes);
    }
    const mat3 turned = glm::mat3_cast(facing);
    const auto shape = [&](Shape s) -> float& { return expression[size_t(s)]; };
    if (actor.alive) {
        // A boca vem da gravação; as formas são Talk, Round (lábios redondos), Wide (esticados) e Shut (fechados).
        shape(Shape::Talk) = m.mouth.x;
        shape(Shape::Round) = m.mouth.y;
        shape(Shape::Wide) = m.mouth.z;
        shape(Shape::Shut) = m.mouth.w;
        shape(Shape::Blink) = limp ? (m.source == RSleep ? 1.f : .72f) : std::max(m.blink, .28f * m.wound);
        shape(Shape::Pain) = std::max(m.wound, m.mood[size_t(Mood::Pain)]);
        shape(Shape::Fear) = m.mood[size_t(Mood::Fear)];
        shape(Shape::Anger) = m.mood[size_t(Mood::Anger)];
        shape(Shape::Joy) = m.mood[size_t(Mood::Joy)];
        // Gestos pequenos somam ao que já está no rosto; a fala cala os da boca.
        if (!limp) {
            const auto add = [&](Shape s, float v) { shape(s) = scalar(shape(s) + life * v); };
            for (size_t i = 0; i < LittleGestures.size(); ++i) {
                const Shape s = LittleGestures[i].first;
                add(s, m.lively.gestures[i] * (s == Shape::Wide || s == Shape::Shut ? 1.f - m.talk : 1.f));
            }
            // Com raiva a ênfase franze a testa; senão, ergue as sobrancelhas.
            const float anger = m.mood[size_t(Mood::Anger)];
            add(Shape::Brow, .75f * m.lively.stress * (1.f - anger));
            add(Shape::Anger, .35f * m.lively.stress * anger);
        }
        if (!cue.controller.boneLayers.empty()) {
            std::array<float, size_t(animation::Adjustment::Breath)> deltas{};
            for (const auto& state : cue.controller.boneLayers)
                if (state.weight > 0.f && state.spec->adjustments)
                    for (size_t i = 0; i < deltas.size(); ++i)
                        deltas[i] += state.weight * (*state.spec->adjustments)[i];
            constexpr std::array face{Shape::Pain, Shape::Joy, Shape::Fear, Shape::Anger, Shape::Brow};
            for (size_t i = 0; i < deltas.size(); ++i)
                if (deltas[i] != 0.f) shape(face[i]) = scalar(shape(face[i]) + deltas[i]);
        }
    } else {
        shape(Shape::Blink) = .88f;
    }
    // A ponta solta do cabelo acompanha a cabeça.
    const vec3 sway = dangle(m.hair, napePoint(model, world[model.head], facing, origin), dt, snap);
    if (cache) {
        cache->expression = expression;
        cache->gaze = gaze;
        cache->sway = sway;
    }
    const auto publish = [&](std::span<Transform> transforms) {
        for (uint32_t j = 0; j < model.joints; ++j)
            transforms[j] = skinTransform(world[j], model.bones[j].bind, turned);
        out.add(model, &m, mesh, expression, origin, transforms, actor.marks, 1.f, gaze,
                cue.face.surface, sway, cue.scale, cue.cloth);
    };
    if (cache) {
        cache->transforms.resize(model.joints);
        publish(cache->transforms);
    } else {
        std::array<Transform, MaxBones> transforms;
        publish(std::span{transforms}.first(model.joints));
    }
    // A identidade é de quem leva: duas pessoas podem levar o mesmo modelo.
    if (cue.item) drawClasped(model, *cue.item, &m.palms, world, facing, origin, out, cue.scale);
}

void drawResident(const Model& model, Motion& m, const Cue& cue, const motion::Library& library, const Ground& ground,
                  const Lod& mesh, Crowd& out, uint32_t seed, float dt, bool snap) {
    ResidentSample sample;
    prepareResident(model, m, cue, library, dt, snap, sample);
    finishResident(model, m, cue, ground, mesh, out, seed, dt, snap, sample, nullptr);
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
// Quem vai no ombro do jogador neste quadro: o modelo e, depois de `shoulderLoad`, cada junta dele no mundo.
struct Burden {
    const Model* model{};
    std::array<ragdoll::Pose, MaxBones> pose;
    bool ready{};
};
// Até onde a carne de uma junta passa dela, em repouso, na direção `axis`.
float girth(const Model& model, uint32_t joint, vec3 axis) {
    float far = 0.f;
    for (const vec3 p : model.rig.flesh[joint]) far = std::max(far, glm::dot(p - model.rig.rest[joint].origin, axis));
    return far;
}
// Dobra um corpo sobre um ombro: a pelve em cima, o tronco pelas costas de quem carrega e as pernas pelo peito.
// `left` e `front` são as de quem carrega; `top`, quanto o ombro sobe além da junta. Nenhum membro muda de comprimento.
void drape(const Model& victim, vec3 shoulder, vec3 left, vec3 front, float top, std::span<ragdoll::Pose> out) {
    const auto& rest = victim.rig.rest;
    const auto facing = [](vec3 up, vec3 ahead) {
        const vec3 z = unit(ahead - glm::dot(ahead, up) * up, Forward);
        return glm::normalize(glm::quat_cast(mat3{glm::cross(up, z), up, z}));
    };
    const quat pelvis = facing(-front, -Up), chest = facing(unit(-.5f * front - .85f * Up, -Up), .85f * front - .5f * Up),
               head = facing(unit(-Up - .15f * front, -Up), front);
    std::array<uint8_t, MaxBones> trunk{};
    for (int32_t j = int32_t(victim.chest); j >= 0 && uint32_t(j) != victim.hips; j = victim.bones[size_t(j)].parent)
        trunk[size_t(j)] = 1;
    const float low = rest[victim.hips].origin.y, high = rest[victim.chest].origin.y;
    std::array<quat, MaxBones> turned;
    for (uint32_t j : victim.order) {
        const int32_t parent = victim.bones[j].parent;
        turned[j] = parent < 0 || j == victim.hips ? pelvis
                  : j == victim.head               ? head
                  : trunk[j] ? glm::slerp(pelvis, chest, smooth(low, high, rest[j].origin.y))
                             : turned[size_t(parent)];
        out[j].rotation = glm::normalize(turned[j] * rest[j].rotation);
        out[j].origin = parent < 0 ? vec3{0.f}
                                   : out[size_t(parent)].origin + turned[size_t(parent)] * (rest[j].origin - rest[size_t(parent)].origin);
    }
    const auto point = [&](const Limb& limb, size_t part, vec3 way) {
        const vec3 pivot = out[limb.joints[part]].origin;
        const quat delta = turn(out[limb.joints[part + 1]].origin - pivot, unit(way, -Up));
        for (uint32_t j : limb.moves[part])
            out[j] = {pivot + delta * (out[j].origin - pivot), glm::normalize(delta * out[j].rotation)};
    };
    for (size_t i = 0; i < 2; ++i) {
        point(victim.legs[i].limb, 0, .15f * front - Up);
        point(victim.legs[i].limb, 1, .35f * front - Up);
        const vec3 side = turned[victim.chest] * (i ? -Right : Right);
        point(victim.arms[i], 0, .12f * side - Up);
        point(victim.arms[i], 1, .12f * front - Up);
    }
    const float depth = std::clamp(girth(victim, victim.hips, Forward), .06f, .16f);
    const float wide = std::clamp(girth(victim, victim.hips, Right), .08f, .2f);
    const vec3 slide = shoulder + Up * (top + depth) + .08f * front + .5f * wide * left - out[victim.hips].origin;
    for (uint32_t j : victim.order) out[j].origin += slide;
}
// Põe a carga no ombro esquerdo já resolvido deste corpo e leva a mão esquerda às coxas dela.
void shoulderLoad(const Model& model, Motion& m, const Skeleton& world, Burden& load, vec3 origin, const quat& orientation,
                  HandTargets& hands, std::array<Pose, 2>& goal) {
    if (load.model) {
        const Model& victim = *load.model;
        const uint32_t joint = model.arms[0].joints[0];
        const vec3 left = orientation * Right, front = orientation * Forward;
        drape(victim, origin + orientation * world[joint].origin, left, front,
              std::clamp(girth(model, joint, Up), .03f, .09f), std::span{load.pose}.first(victim.joints));
        load.ready = true;
        const auto at = [&](size_t leg, size_t part) { return load.pose[victim.legs[leg].limb.joints[part]].origin; };
        const size_t near = glm::dot(at(0, 0) - at(1, 0), left) > 0.f ? 0 : 1; // A perna de fora, a que a mão alcança.
        const uint32_t thigh = victim.legs[near].limb.joints[0];
        const vec3 hold = glm::mix(at(near, 0), at(near, 1), .6f) + std::clamp(girth(victim, thigh, Forward), .04f, .1f) * front;
        const quat inverse = glm::conjugate(orientation);
        m.embrace = {.point = inverse * (hold - origin), .palm = -Forward, .fingers = glm::normalize(.2f * Up - Right),
                     .weight = 1.f, .close = .45f};
    }
    if (m.carryWeight <= 0.f || m.embrace.weight <= 0.f) return;
    hands[0] = m.embrace;
    hands[0].weight = smooth(0.f, 1.f, m.carryWeight);
    goal = wrists(model, hands);
}
// Sentado no veículo: o corpo gira com ele, o quadril vai ao banco e as pernas aos pedais. Antes das mãos.
void sit(const Model& model, Skeleton& world, const BanePose::Ride& ride, vec3 feet, float yaw, quat& orientation, vec3& origin) {
    const float w = smooth(0.f, 1.f, ride.amount);
    orientation = glm::slerp(glm::angleAxis(yaw, Up), ride.facing, w);
    origin = glm::mix(feet - Up * model.floor, ride.seat - ride.facing * world[model.hips].origin, w);
    const quat inverse = glm::conjugate(orientation);
    std::array<vec3, 2> goal{inverse * (ride.feet[0] - origin), inverse * (ride.feet[1] - origin)};
    const vec3 hip = world[model.legs[0].limb.joints[0]].origin;
    if (glm::distance(hip, goal[1]) < glm::distance(hip, goal[0])) std::swap(goal[0], goal[1]);
    for (size_t i = 0; i < model.legs.size(); ++i) {
        const Pose foot = world[model.legs[i].limb.joints[2]];
        reach(model.legs[i].limb, world, Pose{glm::mix(foot.origin, goal[i], w), foot.rotation}, Forward + Up);
    }
}

void drawBane(const Model& model, Motion& m, const BanePose& bane, const motion::Library& library, const Ground& ground,
              const Lod& mesh, Crowd& out, Burden& load, float dt, bool snap) {
    Skeleton local{}, world{};
    vec3 feet = bane.feet;
    float yaw = bane.yaw;
    m.feet = feet; // A câmera acompanha o corpo: só a pose se ajeita aos poucos, não o lugar.
    m.yaw = yaw;
    settle(m, model.channels, [&](Skeleton& out) {
        roam(model, library, m, 0.f, out, world);
        const auto& play = bane.controller;
        if (play.external() > 0.f && play.poses->parents.size() + 1 == model.joints &&
            std::ranges::equal(play.poses->parents, std::span(model.bones).first(model.joints - 1), {}, {}, &Bone::parent)) {
            // O pacote acrescenta uma junta de acessório. A captura conserva passo, apoio e escala.
            const auto count = play.poses->parents.size();
            const Skeleton mixed = animation::fold(play.sources, [&](const animation::Source& source) {
                Skeleton layer = out;
                const auto clip = play.poses->clips.find(source.clip);
                if (clip == play.poses->clips.end()) return layer;
                const auto at = clip->second.at(source.seconds, count);
                for (uint32_t j = 0; j < count; ++j)
                    if (model.spineMask[j] && !model.weaponMask[j]) layer[j].rotation = clipJoint(at, j).rotation;
                return layer;
            }, [&](Skeleton a, const Skeleton& b, float weight) {
                for (uint32_t j = 0; j < count; ++j) a[j].rotation = blend(a[j].rotation, b[j].rotation, weight);
                return a;
            });
            out = mixed;
            solveWorld(model, out, world);
        }
        arm(model, m, 0.f, out, world);
    }, local, feet, yaw, dt, snap);
    // A mão que toca algo larga a forma da arma: os dedos voltam ao repouso.
    for (size_t i = 0; i < bane.hands.size(); ++i) {
        const float open = bane.hands[i].weight * bane.hands[i].open;
        if (open <= 0.f) continue;
        for (uint32_t j : model.arms[i].moves[2]) {
            if (j == model.arms[i].joints[2] || model.weaponMask[j]) continue;
            const quat flat = glm::quat_cast(model.bones[size_t(model.bones[j].parent)].bind.basis) *
                              glm::conjugate(glm::quat_cast(model.bones[j].bind.basis));
            local[j].rotation = blend(local[j].rotation, glm::normalize(flat), open);
        }
    }
    solveWorld(model, local, world);
    const float aimFactor = std::min(seconds(bane.aimTime) / .55f, 1.f);
    const float pitch = std::isfinite(bane.pitch) ? std::clamp(bane.pitch, -HalfPi, HalfPi) * aimFactor : 0.f;
    const vec2 tilt = std::isfinite(bane.lean.x + bane.lean.y) ? bane.lean : vec2{};
    if (pitch != 0.f || tilt != vec2{}) {
        // Pitch do chamador é positivo para cima (convenção nativa de view.forward), escalado
        // pelo fator de mira; rotação mundial em torno do lado direito, após as camadas:
        // em GLB nativo +X é a direita e -pitch sobe a frente +Z.
        quat delta = glm::angleAxis(tilt.y - pitch, Right);
        if (tilt.x != 0.f) delta = delta * glm::angleAxis(-tilt.x, Forward);
        delta = glm::normalize(delta);
        bendSpine(model, world, delta);
    }
    quat orientation = glm::angleAxis(yaw, Up);
    vec3 origin = feet - Up * model.floor;
    if (bane.ride) sit(model, world, *bane.ride, feet, yaw, orientation, origin);
    else stand(model, m, world, feet, yaw, ground, true, true, dt, snap);
    HandTargets hands = bane.hands;
    for (auto& hand : hands) {
        const quat inverse = glm::conjugate(orientation);
        hand.point = inverse * (hand.point - origin);
        hand.palm = inverse * hand.palm;
        hand.fingers = inverse * hand.fingers;
    }
    auto goal = wrists(model, hands);
    lean(model, world, hands, goal, .85f);
    // As misturas afastam as mãos da arma; cada uma volta à pegada que os clipes dão a ela.
    const Pose weapon = world[model.weapon];
    const vec3 elbows = -Up - .5f * frontOf(model, world); // Com o braço caído, só para baixo não diria o lado.
    for (size_t i = 0; i < model.arms.size(); ++i) {
        const Pose& grip = local[model.joints + i];
        const Pose held{weapon.origin + weapon.rotation * grip.origin, weapon.rotation * grip.rotation};
        // Ao empunhar, a mão só se prende à arma quando já está perto; o braço de apoio a solta para carregar.
        const float hold = smooth(.5f, 1.f, m.armed) * (i ? 1.f : 1.f - m.carryWeight) * (1.f - hands[i].weight);
        if (hold > 0.f) reach(model.arms[i], world, blendPose(world[model.arms[i].joints[2]], held, hold), elbows);
    }
    shoulderLoad(model, m, world, load, origin, orientation, hands, goal);
    grasp(model, m, world, hands, goal, origin, orientation, false);
    const mat3 facing = glm::mat3_cast(orientation);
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
    // A ponta solta do cabelo acompanha a cabeça, como nos moradores.
    const vec3 sway = dangle(m.hair, napePoint(model, world[model.head], orientation, origin), dt, snap);
    out.add(model, &m, mesh, expression, origin, std::span{transforms}.first(model.joints), bane.marks, 1.f, vec3{},
            vec3{1.f}, sway);
    if (bane.first) out.bodies.back().unseen = mesh.upper;
}
// O corpo comum jogado: anda pela base e se abaixa para o que pega.
void advanceLead(const Model& model, Motion& m, const BanePose& pose, Captures& captures, float dt, bool snap) {
    m.strain = scalar(pose.hurt);
    enliven(m.lively, false, 0.f, m.strain, 99u, dt, snap);
    m.blink = eyelid(m.lively.blinkAge);
    // Sentado, quem anda é o veículo: o corpo não mede marcha.
    if (pose.ride) { m.at = pose.feet; m.facing = pose.yaw; }
    motion::Intent intent = measure(m, pose.feet, pose.yaw, dt, snap);
    if (pose.wishVelocity && finite(*pose.wishVelocity))
        intent.wishVelocity = bodyVelocity(*pose.wishVelocity, pose.yaw);
    intent.tag = m.strain > Lame ? motion::Tag::Limp : pose.crouched ? motion::Tag::Crouch : motion::Tag::Idle;
    m.carryWeight = snap ? float(pose.carrying) : moveToward(m.carryWeight, float(pose.carrying), dt * 5.f);
    captures.advance(model, m, intent, model.id, dt, pose.crouched ? 0.f : stoopFor(model, pose.hands, pose.feet.y),
                     pose.state);
    m.half = Settle;
}
// Dobra os dedos de cada mão: o que ela segura, a pega do gesto ou, solta, um relaxamento.
void curl(const Model& model, Skeleton& local, const HandTargets& hands) {
    for (size_t i = 0; i < hands.size(); ++i) {
        const auto& hand = hands[i];
        const float held = hand.close > 0.f ? hand.close : .5f * (1.f - hand.open);
        const float amount = glm::mix(.22f, held, std::min(hand.weight, 1.f));
        curlHand(model, local, i, amount);
    }
}
// Quanto falta para os olhos do corpo chegarem ao lugar deles, um pouco atrás da câmera.
vec3 behindLens(const Model& model, const Skeleton& world, vec3 eye, float pitch) {
    const auto& head = world[model.head];
    const quat front = head.rotation * glm::quat_cast(model.bones[model.head].bind.basis);
    const vec3 seen = head.origin + front * model.eyes.value_or(vec3{0.f, .1f, .08f});
    return eye - Forward * (.09f + .10f * std::max(0.f, -std::sin(pitch))) - seen;
}
// Desloca o corpo e refaz as pernas nos mesmos pés.
void carry(const Model& model, Skeleton& world, vec3 step) {
    std::array<Pose, 2> feet;
    for (size_t i = 0; i < feet.size(); ++i) feet[i] = world[model.legs[i].limb.joints[2]];
    for (uint32_t j = 0; j < model.joints; ++j) world[j].origin += step;
    const vec3 knees = frontOf(model, world);
    for (size_t i = 0; i < feet.size(); ++i) {
        const auto& leg = model.legs[i];
        reach(leg.limb, world, within(leg, world[leg.limb.joints[0]].origin, feet[i]), knees);
    }
}
// Põe os olhos do corpo na câmera: chega aos poucos, mas o tronco nunca fica à frente da lente.
void follow(const Model& model, Motion& m, Skeleton& world, vec3 eye, float pitch, float dt, bool snap) {
    const vec3 gap = behindLens(model, world, eye, pitch);
    const vec2 wanted{std::clamp(gap.x, -.35f, .35f), std::clamp(gap.z, -.6f, .35f)};
    m.shift += (wanted - m.shift) * approach(dt, 14.f, snap);
    m.shift.y = std::min(m.shift.y, wanted.y);
    carry(model, world, {m.shift.x, std::clamp(gap.y, -.6f, .6f), m.shift.y});
}
void drawLead(const Model& model, Motion& m, const BanePose& pose, std::span<const Model* const> items,
              const motion::Library& library, const Ground& ground, const Lod& mesh, Crowd& out, Burden& load, float dt, bool snap) {
    Skeleton local{}, world{};
    vec3 feet = pose.feet;
    float yaw = pose.yaw;
    m.feet = feet;
    m.yaw = yaw;
    settle(m, model.channels, [&](Skeleton& to) { roam(model, library, m, 0.f, to, world); }, local, feet, yaw,
           dt, snap);
    curl(model, local, pose.hands);
    solveWorld(model, local, world);
    bendSpine(model, world, glm::angleAxis(-std::lerp(.0075f, .021f, m.strain) *
                                           (.5f - .5f * std::cos(Tau * m.lively.breath)), Right));
    if (pose.lean != vec2{})
        bendSpine(model, world, glm::normalize(glm::angleAxis(pose.lean.y, Right) * glm::angleAxis(-pose.lean.x, Forward)));
    // O pescoço e a cabeça olham para onde ele olha.
    const bool neck = !model.nape[0].empty();
    const quat nod = glm::angleAxis(-std::clamp(.8f * pose.pitch, -1.f, 1.f) * (neck ? .5f : 1.f), Right);
    for (size_t part = 0; part < model.nape.size(); ++part) {
        if (model.nape[part].empty()) continue;
        const vec3 pivot = world[part ? model.head : uint32_t(model.bones[model.head].parent)].origin;
        for (uint32_t j : model.nape[part])
            world[j] = {pivot + nod * (world[j].origin - pivot), glm::normalize(nod * world[j].rotation)};
    }
    quat facing = glm::angleAxis(yaw, Up);
    vec3 origin = feet - Up * model.floor;
    if (pose.ride) sit(model, world, *pose.ride, feet, yaw, facing, origin);
    else stand(model, m, world, feet, yaw, ground, true, true, dt, snap);
    const quat inverse = glm::conjugate(facing);
    if (pose.first && !pose.ride) follow(model, m, world, inverse * (pose.eye - origin), pose.pitch, dt, snap);
    HandTargets hands = pose.hands;
    for (auto& hand : hands) {
        hand.point = inverse * (hand.point - origin);
        hand.palm = inverse * hand.palm;
        hand.fingers = inverse * hand.fingers;
    }
    auto goal = wrists(model, hands);
    lean(model, world, hands, goal, pose.first ? .25f : .85f);
    if (pose.first && !pose.ride) {
        // Curvado para alcançar, o tronco volta para baixo da câmera; os braços fecham no alvo depois.
        const vec3 gap = behindLens(model, world, inverse * (pose.eye - origin), pose.pitch);
        carry(model, world, {0.f, std::clamp(gap.y, -.2f, .2f), std::clamp(gap.z, -.4f, 0.f)});
    }
    shoulderLoad(model, m, world, load, origin, facing, hands, goal);
    const auto stretched = grasp(model, m, world, hands, goal, origin, facing, pose.first);
    m.sight.reset();
    if (model.eyes) {
        const auto& head = world[model.head];
        m.sight = origin + facing * (head.origin + head.rotation * glm::quat_cast(model.bones[model.head].bind.basis) * *model.eyes);
    }
    const mat3 turned = glm::mat3_cast(facing);
    std::array<Transform, MaxBones> transforms{};
    for (uint32_t j = 0; j < model.joints; ++j) transforms[j] = skinTransform(world[j], model.bones[j].bind, turned);
    // Braço esticado: a afim em torno do ombro vai na pele dos ossos do braço, antes de facing; a mão só translada.
    for (size_t i = 0; i < stretched.size(); ++i) {
        if (!stretched[i].on) continue;
        const auto& arm = model.arms[i];
        const mat3 affine = turned * stretched[i].affine * glm::transpose(turned);
        const vec3 shoulder = turned * stretched[i].shoulder;
        for (uint32_t j : arm.moves[0]) {
            if (std::ranges::find(arm.moves[2], j) != arm.moves[2].end()) continue;
            transforms[j] = {affine * transforms[j].basis, shoulder + affine * (transforms[j].origin - shoulder)};
        }
    }
    Expression expression{};
    expression[size_t(Shape::Blink)] = m.blink;
    const vec3 sway = dangle(m.hair, napePoint(model, world[model.head], facing, origin), dt, snap);
    out.add(model, &m, mesh, expression, origin, std::span{transforms}.first(model.joints), pose.marks, 1.f, vec3{},
            vec3{1.f}, sway);
    if (pose.first) out.bodies.back().unseen = mesh.upper;
    for (const Model* item : items) drawClasped(model, *item, item, world, facing, origin, out);
}
// Os braços de primeira pessoa, com a arma, vazios, socorrendo ou carregando. Com a arma, o tiro e a bombeada somam o
// que o clipe move desde o primeiro quadro à pose da vez, no quadril ou na mira; a recarga toma a vista inteira.
// `durations`: recuo, bombeada e recarga. `items`: os aparelhos presos às palmas.
void drawView(const Model& model, const BanePose& pose, const std::array<float, 3>& durations, const Lod& mesh,
              std::span<const Model* const> items, Crowd& out) {
    const Sights& sights = *pose.sights;
    if (sights.lower >= 1.f) return;
    const bool gun = sights.pose == ViewPose::Gun;
    constexpr std::array<ViewClip, 4> loops{VIdle, VEmpty, VRescue, VCarry}; // Na ordem de ViewPose.
    const Clip &walk = model.clips[VWalk], &run = model.clips[VRun];
    const bool reload = gun && pose.action == BaneMotion::Reload1;
    const float aim = gun && !reload ? std::min(1.f, sights.aim * 4.f) : 0.f;
    const float moving = gun && !reload ? sights.moveWeight : 0.f;
    const float walking = walk.frames ? moving * (1.f - sights.runWeight) : 0.f;
    const float running = run.frames ? moving * sights.runWeight : 0.f;
    const float gait = walking + running;
    Skeleton local{}, add{}, first{};
    const uint32_t n = model.joints;
    const auto progress = [&](float total) { return total > 0.f ? std::clamp(pose.seconds / total, 0.f, 1.f) : 0.f; };
    if (reload) {
        const Clip& clip = model.clips[VReload];
        sampleLocal(model, clip, progress(durations[2]) * clip.duration, local);
    } else {
        const auto layer = [&](const Clip& clip, float time, float weight) {
            if (weight <= 0.f) return;
            sampleLocal(model, clip, time, weight >= 1.f ? local : add);
            if (weight < 1.f)
                for (uint32_t j = 0; j < n; ++j) local[j] = blendPose(local[j], add[j], weight);
        };
        if (aim < 1.f) {
            if (gait < 1.f) sampleLocal(model, model.clips[loops[size_t(sights.pose)]], sights.time, local);
            // run entra por último; normaliza walk só entre as poses que ainda não incluem run.
            if (walking > 0.f) layer(walk, sights.stridePhase * walk.duration, walking / (1.f - running));
            layer(run, sights.stridePhase * run.duration, running);
        }
        const Clip& raise = model.clips[VRaise];
        layer(raise, sights.aim * raise.duration, aim);
    }
    if (gun && (pose.action == BaneMotion::Recoil || pose.action == BaneMotion::Pump)) {
        const bool kick = pose.action == BaneMotion::Recoil;
        const Clip& clip = model.clips[kick ? VFire : VPump];
        sampleLocal(model, clip, progress(durations[kick ? 0 : 1]) * clip.duration, add);
        sampleLocal(model, clip, 0.f, first);
        // O gesto foi gravado no quadril. O punho do gatilho anda junto da arma e diz aonde ela está agora;
        // sem levar o gesto até lá, a telha sairia do eixo do cano na mira.
        const uint32_t grip = model.arms[1].joints[2];
        const quat carry = glm::normalize(local[grip].rotation * glm::conjugate(first[grip].rotation));
        const vec3 offset = local[grip].origin - carry * first[grip].origin;
        for (uint32_t j = 0; j < n; ++j) {
            const quat turn = add[j].rotation * glm::conjugate(first[j].rotation);
            const quat carried = carry * turn * glm::conjugate(carry);
            const vec3 move = carry * (add[j].origin - turn * first[j].origin) + offset - carried * offset;
            local[j] = {move + carried * local[j].origin, glm::normalize(carried * local[j].rotation)};
        }
    }
    const vec3 forward = glm::normalize(sights.forward), right = glm::normalize(glm::cross(forward, Up));
    const mat3 camera{right, glm::cross(right, forward), -forward};
    const float wide = ViewShrink * std::tan(sights.fov * .5f) / std::tan(model.viewFov * .5f);
    const mat3 placed = camera * mat3{vec3{wide, 0, 0}, vec3{0, wide, 0}, vec3{0, 0, ViewShrink}};
    const float lowered = sights.lower * sights.lower * (3.f - 2.f * sights.lower);
    const float fallbackRun = sights.runWeight - running * (1.f - aim);
    const vec3 shift = vec3{sights.lag + sights.bob * (1.f - gait * (1.f - aim)), 0.f}
        + fallbackRun * vec3{-.03f, -.05f, .02f} - vec3{0.f, ViewStowed * lowered, 0.f};
    std::array<Transform, MaxBones> transforms{};
    for (uint32_t j = 0; j < n; ++j)
        transforms[j] = {placed * glm::mat3_cast(local[j].rotation), placed * (local[j].origin + shift)};
    out.add(model, &model, mesh, {}, sights.eye, std::span{transforms}.first(n), {});
    out.bodies.back().own = true;
    // Cada aparelho vai sobre a palma do lado dele, em pé e apontado para a frente: a vista não fecha os dedos em volta.
    // Um segundo do mesmo lado não aparece.
    constexpr float Cradle = .035f; // O centro do aparelho acima do meio da palma: à vista e encostado na mão.
    const quat ahead = glm::angleAxis(2.f * HalfPi, Up); // Do referencial do aparelho, frente em +Z, ao da câmera.
    std::array<bool, 2> taken{};
    for (const Model* item : items) {
        const size_t side = item->held.left ? 0 : 1;
        if (std::exchange(taken[side], true)) continue;
        const Pose& hand = local[model.arms[side].joints[2]];
        const vec3 palm = hand.origin + hand.rotation * model.palms[side].middle;
        const vec3 at = palm + Up * Cradle + shift; // Pelo centro: a pega supõe dedos fechados, que a pose não tem.
        const Transform place{placed * glm::mat3_cast(ahead), placed * at};
        out.add(*item, item, item->lods[0], {}, sights.eye, std::span{&place, 1}, {});
        out.bodies.back().own = true;
    }
}
// Cada corpo respira, fala e pisca fora de compasso com os outros.
Motion enter(const Model& model, size_t index) {
    Motion m;
    if (model.kind == KindCreature) {
        m.walkPhase = wrap(.37f * float(index));
        return m;
    }
    m.voicePhase = .23f * float(index);
    return m;
}

// Uma textura do elenco. As iguais, em modelos diferentes, são uma só.
struct Texture {
    std::filesystem::path file;
    uint64_t color{}, normal{}; // Onde cada uma começa no arquivo.
    bool fixed{};               // O nome do arquivo diz o conteúdo: num pacote novo, o mesmo nome é a mesma textura.
    LayerInfo look{};           // Só vale depois de lido um modelo que a usa.
    int slot = -1;              // A camada dela na GPU; negativa, fora.
    uint64_t placed{};          // Data::residency quando ela ganhou a camada.
};
// De onde vem um modelo e o que dele está carregado. Fora da memória, Model só tem o que o catálogo diz.
struct Entry {
    std::vector<std::filesystem::path> files;
    uint64_t at{}, bytes{};       // Onde ele começa num pacote de vários, e o tamanho; zero, os arquivos são só dele.
    uint32_t shelf{};             // Zero, o elenco; daí em diante, os pacotes de espécie.
    std::vector<uint32_t> layers; // A textura de cada camada do arquivo.
    std::vector<uint32_t> wears;  // As em uso, sem repetição.
    std::vector<std::byte> rest;  // Vértices dos LODs e depois as expressões, no tamanho de vértices inteiros.
    std::vector<uint8_t> slots;   // O que os vértices em `rest` dizem no lugar de cada camada do arquivo.
    uint32_t first{};             // O primeiro vértice dele em readMeshes().
    std::optional<bool> human;    // Se a base de movimento o conduz; vazio até a primeira leitura.
    uint64_t turn{};              // Último quadro em que alguém o quis.
    bool staged{}, ready{}, shown{}, refused{}, broken{}; // Anunciado, na memória, na GPU, sem lugar, ilegível.
};
static_assert(sizeof(MeshVertex) % sizeof(uint32_t) == 0 && sizeof(Morph) % sizeof(uint32_t) == 0);
constexpr uint32_t LooksWords = MaxLayers; // Antes dos vértices, em readMeshes().

// Anota a parte entre os apoios se, em repouso, ela chega ao chão.
void sustain(Model& model, uint32_t number) {
    const auto& joints = model.parts[number].joints;
    const auto own = [&](int32_t j) { return std::ranges::find(joints, uint32_t(j), &Part::Joint::joint) != joints.end(); };
    Support support{number, joints.front().joint, 0, {}, 0.f};
    float low = std::numeric_limits<float>::max();
    for (const auto [joint, anchor] : joints) {
        if (!own(model.bones[joint].parent)) support.root = joint;
        for (const vec3 p : model.rig.flesh[joint])
            if (p.y < low) low = p.y, support.foot = joint, support.at = {p.x, p.z};
    }
    support.hip = model.rig.rest[support.root].origin.y - model.floor;
    if (low < model.floor + .15f * support.hip) model.supports.push_back(support);
}

// Monta o que se tira da malha e devolve os vértices e as expressões como a GPU os lê, como se fossem os primeiros.
std::vector<std::byte> assemble(Model& model, std::array<Rest, 2>& rests, std::span<const LayerInfo> looks,
                                const motion::Library& library) {
    if (!model.nape[1].empty()) {
        vec3 low{std::numeric_limits<float>::max()}, high{std::numeric_limits<float>::lowest()};
        for (const auto& v : rests[0].vertices)
            if (looks[v.layer].surface == SurfaceEye) {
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
        model.rig.flesh = fleshOf(rests[0].vertices, model.joints);
        for (const auto& cut : model.lods[0].cuts) sustain(model, cut.part);
    }
    std::vector<std::byte> block;
    const auto append = [&](auto values) {
        const auto bytes = std::as_bytes(values);
        block.insert(block.end(), bytes.begin(), bytes.end());
    };
    uint32_t source = 0, morphs = 0;
    for (size_t k = 0; k < rests.size(); ++k) {
        auto& [vertices, deltas] = rests[k];
        // A partir do bit 7, `layer` leva a expressão do vértice.
        for (const auto& delta : deltas) vertices[delta.index].layer |= ++morphs * MaxLayers;
        model.lods[k].source = source;
        source += model.lods[k].count;
        append(std::span<const MeshVertex>{vertices});
        if (k == 1 && model.kind == KindCharacter && model.joints) {
            const auto passing = thinned(model.lods[1], vertices, model.lods[2]);
            model.lods[2].source = source;
            source += model.lods[2].count;
            append(std::span<const MeshVertex>{passing});
        }
        vertices = {};
    }
    for (auto& lod : model.lods) lod.morphs = LooksWords + source * uint32_t(sizeof(MeshVertex) / sizeof(uint32_t));
    for (const auto& rest : rests) append(std::span<const Morph>{rest.morphs});
    block.resize((block.size() + sizeof(MeshVertex) - 1) / sizeof(MeshVertex) * sizeof(MeshVertex));
    if (model.joints) locate(model);
    if (!model.binds.empty()) fit(model, library);
    if (model.kind == KindCharacter || model.kind == KindPlayer) prepare(model);
    return block;
}
// Se o movimento de um corpo continua valendo no outro.
bool alike(const Model& a, const Model& b) {
    return a.joints == b.joints && a.channels == b.channels && a.stretches == b.stretches &&
           std::ranges::equal(a.bones, b.bones, {}, &Bone::parent, &Bone::parent) &&
           std::ranges::equal(a.clips, b.clips, {}, &Clip::name, &Clip::name);
}
}

struct Actors::Data {
    struct Hash : std::hash<std::string_view> { using is_transparent = void; };
    template<class T> using ById = std::unordered_map<std::string, T, Hash, std::equal_to<>>;

    std::deque<Model> models; // Incluir uma espécie não pode mover os LODs, rigs e movimentos em uso.
    std::vector<Entry> entries; // Na ordem de `models`.
    std::vector<Texture> textures;
    std::vector<CharacterInfo> characterInfos;
    std::vector<size_t> characterModels;
    ById<size_t> byId;
    ById<size_t> charInfoById;
    std::optional<size_t> castCreature; // A que ocupa o slot da criatura no estado.
    std::optional<size_t> playerModel;
    std::optional<Captures> captures;
    std::filesystem::path motionPath;
    Captures& movement() {
        if (!captures) captures.emplace(motionPath);
        return *captures;
    }
    std::vector<std::filesystem::path> speciesPaths;
    nlohmann::json motionOverlay;
    // Personagens postos na planta e criaturas: o mesmo modelo pode aparecer várias vezes.
    struct Placed {
        size_t model; uint32_t seed; Motion motion; bool fine = false;
        ResidentSkin skin;
        float poseElapsed{}, poseLeft{};
        int poseTier = -1;
        bool poseEvaluated = true, poseJump{}, hadItem{};
    };
    ById<Placed> placed;
    std::optional<Placed> lead; // O corpo comum jogado; vazio com o jogável do pacote.
    Ground ground;
    const ragdoll::Falls* falls{};
    std::span<const PropPose> props;
    Burden load; // Quem vai no ombro do jogador neste quadro.
    std::vector<uint32_t> indices;
    Crowd crowd;
    std::vector<const Lod*> posed, layout; // Malhas do quadro atual e as que geraram `indices`.
    std::vector<uint32_t> veiled, veiledLayout; // Posições em `posed`, crescentes, que não entram nos índices.
    struct Candidate {
        const PlacedActor* person; // Nulo em quem veio de `creatures`.
        CreaturePose creature;
        std::string_view id;
        size_t modelIndex;
        vec3 feet;
        float dist2;
        int lod; // -1 = fora do orçamento
        std::optional<Perch> seat; // Quem senta num assento: pés e rumo vêm dele.
        const Model* item;         // O que leva na mão; nulo: nada, ou sem espaço nos buffers.
        Placed* state{};
        size_t job = std::numeric_limits<size_t>::max();
    };
    struct ResidentJob {
        Candidate* candidate;
        Cue cue;
        ResidentSample sample;
        float dt;
        bool snap;
        std::exception_ptr error;
        std::thread::id thread;
    };
    bool reduceResidentPoses = true, parallelResidentPoses = true;
    ResidentPoseStats poseStats;
    std::optional<Workers> poseWorkers;
    std::vector<ResidentJob> poseJobs;
    std::vector<Candidate> list; // Quem disputa os buffers neste quadro.
    std::vector<CharacterInfo> street; // O que crowd() devolveu.
    std::vector<size_t> asked, settled; // Quem este quadro quer, por prioridade, e quem o último settle atendeu.
    uint64_t turn{}, residency{};
    // Falta settle; ele deixou alguém de fora; e o que está em cena mudou sem ele.
    bool pending{}, crowded{}, stale{};
    std::string trouble;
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
                 size_t reservedVertices, size_t reservedIndices, const Sights*);
    void act(const Model&, Motion&, const CreaturePose&, std::string_view id, vec3 feet, const Lod&, float dt, bool snap);
    void arrange();

    void catalogue(const std::filesystem::path& package, uint32_t shelf);
    void admit(Model, Entry);
    bool open(size_t index);
    void close(size_t index);
    void complain(std::string_view why) {
        if (!trouble.empty()) trouble += '\n';
        trouble += why;
    }
    size_t loadedBytes() const {
        size_t bytes = 0;
        for (const auto& entry : entries) if (entry.ready) bytes += entry.bytes;
        return bytes;
    }
    bool drawn(size_t index) const { return entries[index].shown && models[index].joints; }
    void want(size_t index);
    void want(std::string_view id) {
        if (const auto found = byId.find(id); found != byId.end()) want(found->second);
    }
    void summon(const BanePose&, std::span<const PlacedActor>, const GameState*, std::span<const CreaturePose>);
    void settle();
    void place();
};

// Os índices só mudam quando alguém aparece, some ou troca de LOD.
void Actors::Data::arrange() {
    if (posed == layout && veiled == veiledLayout) return;
    layout = posed;
    veiledLayout = veiled;
    ++indexRevision;
    uint32_t* out = indices.data();
    for (size_t band = 0; band < 3; ++band) {
        uint32_t base = 0;
        for (uint32_t i = 0; i < layout.size(); ++i) {
            const auto* lod = layout[i];
            if (!std::ranges::binary_search(veiledLayout, i)) {
                const uint32_t* in = lod->indices.data();
                for (size_t b = 0; b < band; ++b) in += lod->bands[b];
                for (uint32_t k = 0; k < lod->bands[band]; ++k) out[k] = base + in[k];
                out += lod->bands[band];
            }
            base += lod->count; // Os vértices continuam lá: o corpo é posado e responde ao jogo.
        }
    }
    indexCount = uint32_t(out - indices.data());
}

// Anota os modelos de um pacote no catálogo.
void Actors::Data::catalogue(const std::filesystem::path& package, uint32_t shelf) {
    const auto refuse = [&](const std::string& why) {
        throw std::runtime_error("Pacote de elenco " + package.string() + ": " + why);
    };
    const auto bare = [](Model& model) {
        Model known;
        known.kind = model.kind;
        known.id = std::move(model.id);
        known.name = std::move(model.name);
        known.height = model.height;
        known.radius = model.radius;
        return known;
    };
    if (char first{}; !std::ifstream(package, std::ios::binary).get(first) || first != '{') {
        // A espécie publicada tem um só modelo e as texturas no fim. Basta ler a identidade.
        Reader input{std::span{&package, 1}};
        const auto header = readHeader(input);
        const auto base = uint32_t(textures.size());
        const size_t layers = header.looks.size();
        if (shelf) {
            input.require(header.models == 1, "esperada uma só criatura no pacote de espécie");
            Entry entry{.files = {package}, .at = input.position(), .shelf = shelf};
            Model model;
            readIdentity(input, model);
            input.require(input.remaining() >= 32 + 2 * layers * TileBytes, "pacote de espécie truncado");
            entry.bytes = input.position() - entry.at + input.remaining() - 2 * layers * TileBytes;
            input.seek(entry.at + entry.bytes);
            for (uint32_t i = 0; i < layers; ++i) entry.layers.push_back(base + i);
            entry.wears = entry.layers;
            admit(std::move(model), std::move(entry));
        } else for (uint32_t n = 0; n < header.models; ++n) {
            Entry entry{.files = {package}, .at = input.position(), .shelf = shelf};
            Model model;
            std::array<Rest, 2> rests;
            readModel(input, model, rests, header.looks);
            entry.bytes = input.position() - entry.at;
            entry.human = !model.binds.empty();
            std::array<bool, MaxLayers> worn{};
            for (const auto& rest : rests)
                for (const auto& v : rest.vertices) worn[v.layer] = true;
            for (uint32_t i = 0; i < layers; ++i) {
                entry.layers.push_back(base + i);
                if (worn[i]) entry.wears.push_back(base + i);
            }
            admit(bare(model), std::move(entry));
        }
        input.require(input.remaining() == 2 * layers * TileBytes, "bloco de texturas incompatível");
        for (size_t i = 0; i < layers; ++i)
            textures.push_back({package, input.position() + i * TileBytes, input.position() + (layers + i) * TileBytes});
        return;
    }
    using Json = nlohmann::json;
    try {
        std::ifstream stream(package, std::ios::binary);
        const Json index = Json::parse(stream);
        if (index.at("format") != 1) refuse("formato do índice desconhecido");
        if (index.at("models").empty()) refuse("nenhum modelo no índice");
        const auto folder = package.parent_path() / "elenco";
        const auto block = [&](const Json& key) {
            const auto& name = key.get_ref<const std::string&>();
            if (name.size() != 64 || name.find_first_not_of("0123456789abcdef") != name.npos) refuse("nome de bloco inválido");
            return folder / (name + ".bin");
        };
        const auto sizeOf = [&](const std::filesystem::path& file) {
            std::error_code missing;
            const auto size = std::filesystem::file_size(file, missing);
            if (missing) refuse("falta o bloco " + file.filename().string());
            return uint64_t(size);
        };
        std::unordered_map<std::string, uint32_t> known;
        for (const auto& row : index.at("models")) {
            Model model;
            model.kind = row.at("kind").get<uint8_t>();
            model.id = row.at("id").get<std::string>();
            model.name = row.at("name").get<std::string>();
            model.height = row.at("height").get<float>();
            model.radius = row.at("radius").get<float>();
            if (!sound(model)) refuse("tipo ou metadados inválidos no índice");
            Entry entry{.shelf = shelf};
            for (const auto& key : row.at("parts")) {
                entry.files.push_back(block(key));
                entry.bytes += sizeOf(entry.files.back());
            }
            if (entry.files.empty()) refuse("\"" + model.id + "\" não tem blocos");
            for (const auto& key : row.at("layers")) {
                const auto [at, added] = known.try_emplace(key.get<std::string>(), uint32_t(textures.size()));
                if (added) {
                    auto file = block(key);
                    if (sizeOf(file) != 2 * TileBytes) refuse("textura de tamanho inválido em " + file.filename().string());
                    textures.push_back({std::move(file), 0, TileBytes, true});
                }
                entry.layers.push_back(at->second);
                if (std::ranges::find(entry.wears, at->second) == entry.wears.end()) entry.wears.push_back(at->second);
            }
            if (entry.layers.size() > MaxLayers) refuse("\"" + model.id + "\" passa de " + std::to_string(MaxLayers) + " camadas");
            admit(std::move(model), std::move(entry));
        }
    } catch (const Json::exception& error) {
        refuse(std::string("índice inválido: ") + error.what());
    }
}

void Actors::Data::admit(Model model, Entry entry) {
    const auto refuse = [&](const char* why) {
        throw std::runtime_error("Pacote de elenco " + entry.files.front().string() + ": " + why + " (" + model.id + ")");
    };
    if (entry.shelf && model.kind != KindCreature) refuse("o pacote de uma espécie só pode ter criaturas");
    const auto [at, added] = byId.try_emplace(model.id, models.size());
    if (!added) {
        const size_t index = at->second;
        if (entries[index].shelf == entry.shelf) refuse("identificador de modelo duplicado");
        if (models[index].kind != KindCreature) refuse("a espécie usa o identificador de um personagem do elenco");
        models[index] = std::move(model);
        entries[index] = std::move(entry);
        return;
    }
    const size_t index = models.size();
    if (model.kind == KindCreature) {
        if (!castCreature && !entry.shelf) castCreature = index;
    } else if (model.kind == KindPlayer) {
        playerModel = index;
        model.motion = enter(model, index);
    } else if (model.kind == KindCharacter) {
        model.motion = enter(model, characterInfos.size());
        charInfoById.emplace(model.id, characterInfos.size());
        characterInfos.push_back({model.id, model.name, model.height, model.radius});
        characterModels.push_back(index);
    }
    models.push_back(std::move(model));
    entries.push_back(std::move(entry));
}

// Põe o modelo na memória, se ele ainda não está. Falso, com o motivo em `trouble`, se o disco não o tem inteiro: um
// preparo pode trocar o pacote antes de reload, e o resto da cena segue.
bool Actors::Data::open(size_t index) {
    auto& entry = entries[index];
    entry.turn = turn;
    if (entry.ready || entry.broken) return entry.ready;
    auto& model = models[index];
    try {
        Reader input(entry.files);
        const auto header = readHeader(input);
        input.require(header.looks.size() == entry.layers.size(), "camadas diferentes das do índice");
        if (entry.at) input.seek(entry.at);
        Model fresh;
        std::array<Rest, 2> rests;
        readModel(input, fresh, rests, header.looks);
        input.require(fresh.id == model.id && fresh.kind == model.kind, "o modelo não é o do índice");
        if (entry.at) input.require(input.position() - entry.at == entry.bytes, "tamanho do modelo mudou");
        input.require(entry.at || (header.models == 1 && !input.remaining()), "o bloco não é de um modelo só");
        for (const uint32_t t : entry.wears) {
            std::error_code missing;
            const auto size = std::filesystem::file_size(textures[t].file, missing);
            input.require(!missing && size >= textures[t].normal + TileBytes,
                          "falta a textura " + textures[t].file.filename().string());
        }
        for (size_t i = 0; i < entry.layers.size(); ++i) textures[entry.layers[i]].look = header.looks[i];
        fresh.height = model.height;
        fresh.radius = model.radius;
        entry.rest = assemble(fresh, rests, header.looks, movement().library);
        entry.slots.resize(entry.layers.size());
        std::iota(entry.slots.begin(), entry.slots.end(), uint8_t(0));
        entry.first = 0;
        entry.human = fresh.mapping.has_value();
        fresh.motion = std::move(model.motion);
        fresh.lod = model.lod;
        // Os mesmos textos, e não cópias: quem recebeu uma vista do nome continua com ela.
        fresh.id = std::move(model.id);
        fresh.name = std::move(model.name);
        model = std::move(fresh);
        entry.ready = true;
        pending |= loadedBytes() > ramBudget;
    } catch (const std::runtime_error& error) {
        entry.broken = true;
        complain("\"" + model.name + "\" ficou fora de cena. " + error.what());
    }
    return entry.ready;
}

void Actors::Data::close(size_t index) {
    auto &model = models[index];
    auto &entry = entries[index];
    Model bare;
    bare.kind = model.kind;
    bare.id = std::move(model.id);
    bare.name = std::move(model.name);
    bare.height = model.height;
    bare.radius = model.radius;
    bare.lod = model.lod;
    bare.motion = std::move(model.motion);
    bare.motion.seen = false;
    model = std::move(bare);
    entry.rest = {};
    entry.ready = entry.shown = false;
}

void Actors::Data::want(size_t index) {
    auto& entry = entries[index];
    if (entry.turn == turn) return;
    entry.turn = turn;
    asked.push_back(index);
    pending |= !entry.shown && !entry.broken && !entry.refused;
}

// Quem aparece neste quadro, do mais ao menos importante, e quem foi anunciado.
void Actors::Data::summon(const BanePose& bane, std::span<const PlacedActor> people, const GameState* cast,
                          std::span<const CreaturePose> creatures) {
    ++turn;
    asked.clear();
    if (bane.visible) {
        if (const auto found = byId.find(bane.model); found != byId.end() && models[found->second].kind == KindCharacter) {
            want(found->second);
            want(bane.held);
            want(bane.light);
        } else if (playerModel) {
            want(*playerModel);
            if (bane.sights) {
                want(models[*playerModel].id + std::string(ViewSuffix));
                want(bane.sights->held);
                want(bane.sights->light);
            }
        }
    }
    if (cast) for (size_t slot = 0; slot < cast->actors.size(); ++slot) {
        // Numa ocorrência, quem está escondido pode surgir a qualquer momento; sem ela, a lista só tem quem vai no ombro.
        if (cast->members.empty() && !cast->actors[slot].visible && int(slot) != cast->carried) continue;
        if (!cast->members.empty() && cast->members[slot].creature) {
            if (castCreature) want(*castCreature);
        } else if (slot < characterModels.size()) want(characterModels[slot]);
    }
    for (const auto& prop : props) want(prop.model);
    for (const auto& pose : creatures) if (pose.visible) want(pose.species);
    for (const auto& pose : people) {
        want(pose.modelId);
        want(pose.held);
    }
    for (size_t i = 0; i < entries.size(); ++i) if (entries[i].staged) want(i);
    pending |= crowded && asked != settled;
    if (pending) settle();
}

// Decide quem fica em cena e na memória. Só roda em animate: até lá, os corpos do último quadro ainda valem.
void Actors::Data::settle() {
    pending = crowded = false;
    settled = asked;
    std::vector<uint8_t> worn(textures.size()), kept(entries.size());
    size_t layers = 0, geometry = 0, memory = 0;
    bool changed = std::exchange(stale, false);
    const auto more = [&](const Entry& entry) {
        return size_t(std::ranges::count_if(entry.wears, [&](uint32_t t) { return !worn[t]; }));
    };
    const auto show = [&](Entry& entry, bool on) {
        changed |= entry.shown != on;
        entry.shown = on;
        if (!on) return;
        layers += more(entry);
        geometry += entry.rest.size();
        for (const uint32_t t : entry.wears) worn[t] = 1;
    };
    for (const size_t index : asked) {
        if (!open(index)) continue;
        auto& entry = entries[index];
        kept[index] = 1;
        memory += entry.bytes;
        const bool fits = layers + more(entry) <= MaxLayers;
        if (!fits && !entry.refused)
            complain("\"" + models[index].name + "\" ficou fora de cena: as texturas passariam de " + std::to_string(MaxLayers) +
                     " camadas. Use menos personagens nesta cena ou menos materiais por modelo.");
        entry.refused = !fits;
        crowded |= !fits;
        show(entry, fits);
    }
    pending = false; // open pode ter pedido outra vez o que se faz agora.
    std::vector<size_t> idle;
    for (size_t i = 0; i < entries.size(); ++i) {
        if (kept[i]) continue;
        entries[i].refused = false;
        if (entries[i].ready) idle.push_back(i);
    }
    std::ranges::sort(idle, std::greater{}, [&](size_t i) { return entries[i].turn; });
    for (const size_t index : idle) {
        auto& entry = entries[index];
        if (memory + entry.bytes > ramBudget) {
            changed |= entry.shown;
            close(index);
            continue;
        }
        memory += entry.bytes;
        if (!entry.shown) continue;
        const size_t after = layers + more(entry);
        show(entry, after <= MaxLayers && geometry + entry.rest.size() + 2 * after * TileBytes <= vramBudget);
    }
    if (!changed) return;

    // Quem continua guarda a camada, para não subir de novo.
    ++residency;
    std::array<bool, MaxLayers> busy{};
    for (size_t t = 0; t < textures.size(); ++t) {
        if (textures[t].slot < 0) continue;
        if (worn[t]) busy[size_t(textures[t].slot)] = true;
        else textures[t].slot = -1;
    }
    size_t next = 0;
    for (size_t t = 0; t < textures.size(); ++t) {
        if (!worn[t] || textures[t].slot >= 0) continue;
        while (busy[next]) ++next;
        busy[next] = true;
        textures[t].slot = int(next);
        textures[t].placed = residency;
    }
    place();
}

// Põe as malhas de quem está em cena em sequência, com as camadas de agora, e mede o que os buffers precisam ter.
void Actors::Data::place() {
    uint32_t next = 0;
    size_t vertices = 0, triangles = 0, creatureVertices = 0, creatureIndices = 0, largestVertices = 0, largestIndices = 0;
    std::array<std::array<size_t, 2>, KindView + 1> twice{}; // O maior de cada tipo, em vértices e índices.
    for (size_t i = 0; i < entries.size(); ++i) {
        auto& entry = entries[i];
        if (!entry.shown) continue;
        auto& model = models[i];
        std::array<uint8_t, MaxLayers> to{};
        bool same = true;
        for (size_t k = 0; k < entry.layers.size(); ++k) {
            const int slot = textures[entry.layers[k]].slot;
            if (slot < 0) continue; // Nenhum vértice a usa.
            same &= entry.slots[k] == slot;
            to[entry.slots[k]] = uint8_t(slot);
            entry.slots[k] = uint8_t(slot);
        }
        if (!same) {
            size_t count = 0;
            for (const auto& lod : model.lods) count += lod.count;
            for (size_t v = 0; v < count; ++v) {
                std::byte* at = entry.rest.data() + v * sizeof(MeshVertex) + offsetof(MeshVertex, layer);
                uint32_t layer;
                std::memcpy(&layer, at, sizeof(layer));
                layer = layer / MaxLayers * MaxLayers + to[layer % MaxLayers];
                std::memcpy(at, &layer, sizeof(layer));
            }
        }
        const uint32_t moved = next - entry.first; // Dá a volta quando ele recua.
        entry.first = next;
        next += uint32_t(entry.rest.size() / sizeof(MeshVertex));
        for (auto& lod : model.lods) {
            lod.source += moved;
            lod.morphs += moved * uint32_t(sizeof(MeshVertex) / sizeof(uint32_t));
        }
        for (auto& [key, lod] : model.partials) {
            lod.source += moved;
            lod.morphs += moved * uint32_t(sizeof(MeshVertex) / sizeof(uint32_t));
        }
        const auto& near = model.lods[0];
        if (model.kind == KindCreature) {
            creatureVertices += near.count;
            creatureIndices += near.indices.size();
            largestVertices = std::max(largestVertices, size_t(near.count));
            largestIndices = std::max(largestIndices, near.indices.size());
        } else {
            vertices += near.count;
            triangles += near.indices.size();
            auto& [most, longest] = twice[model.kind];
            most = std::max(most, size_t(near.count));
            longest = std::max(longest, near.indices.size());
        }
    }
    // O corpo jogado pode ser o de alguém do elenco, e os dois aparelhos na mão, iguais: estes entram sem conferir a folga.
    for (const auto& [most, longest] : twice) {
        vertices += most;
        triangles += longest;
    }
    maxVertices = uint32_t(std::max(vertices + std::max(creatureVertices, LargestCreatures * largestVertices), size_t(RoomVertices)));
    indices.resize(std::max(triangles + std::max(creatureIndices, LargestCreatures * largestIndices), RoomIndices));
    layout.clear();
    indexCount = 0;
    ++indexRevision;
}

Actors::Actors(const std::filesystem::path& package, std::span<const std::filesystem::path> species)
    : data(std::make_unique<Data>()) {
    data->motionPath = package.parent_path() / "movimento.vig";
    data->catalogue(package, 0);
    for (const auto& path : species) includeSpecies(path);
}

void Actors::includeSpecies(const std::filesystem::path& package) {
    if (std::ranges::contains(data->speciesPaths, package)) return;
    data->catalogue(package, uint32_t(data->speciesPaths.size() + 1));
    data->speciesPaths.push_back(package);
}

Actors::~Actors() = default;

void Actors::reload(const std::filesystem::path& package) {
    Actors fresh(package, data->speciesPaths);
    Data &now = *fresh.data, &old = *data;
    if (!old.motionOverlay.is_null() && !old.motionOverlay.empty()) {
        // Um perfil pode citar o que o pacote novo não tem: valem os do pacote até o próximo setMotion, que diz o motivo.
        try {
            now.movement().profiles.overlay(old.motionOverlay);
            now.motionOverlay = old.motionOverlay;
        } catch (const motion::ProfilesError&) {}
    }
    // O cursor de cada corpo aponta para os trechos da base: só continua se ela é a mesma.
    const bool base = !old.captures || std::ranges::equal(now.movement().library.clips(), old.captures->library.clips(),
                                         [](const motion::Clip& a, const motion::Clip& b) {
                                             return a.style == b.style && a.first == b.first && a.count == b.count;
                                         });
    const auto file = [](const std::vector<Texture>& textures) {
        return [&textures](uint32_t t) -> const std::filesystem::path& { return textures[t].file; };
    };
    // Blocos de conteúdo fixo iguais: o que está na memória continua servindo.
    const auto same = [&](size_t index, size_t from) {
        const auto &entry = now.entries[index], &was = old.entries[from];
        const auto &model = now.models[index], &before = old.models[from];
        return base && !entry.at && !was.at && model.kind == before.kind && model.height == before.height &&
               entry.files == was.files &&
               std::ranges::equal(entry.layers, was.layers, {}, file(now.textures), file(old.textures));
    };
    const auto acts = [&](size_t from) {
        return old.models[from].motion.seen || (old.lead && old.lead->model == from) ||
               std::ranges::any_of(old.placed, [&](const auto& one) { return one.second.model == from; });
    };
    // Quem está em cena e mudou é lido antes de o elenco atual perder qualquer coisa.
    for (const auto& [id, from] : old.byId)
        if (const auto found = now.byId.find(id); found != now.byId.end() && old.entries[from].ready &&
            !same(found->second, from) && acts(from) && !now.open(found->second)) throw std::runtime_error(now.trouble);

    now.ground = std::move(old.ground);
    now.falls = old.falls;
    now.props = old.props;
    now.turn = old.turn;
    now.residency = old.residency;
    now.pending = now.stale = true;

    // A mesma textura fica na camada em que estava.
    std::unordered_map<std::string, const Texture*> had;
    for (const auto& texture : old.textures) if (texture.fixed) had.emplace(texture.file.string(), &texture);
    for (auto& texture : now.textures)
        if (const auto at = texture.fixed ? had.find(texture.file.string()) : had.end(); at != had.end()) {
            texture.look = at->second->look;
            texture.slot = at->second->slot;
            texture.placed = at->second->placed;
        }
    std::vector<std::optional<size_t>> to(old.models.size()); // Onde cada modelo de antes está agora, se o movimento vale.
    for (const auto& [id, from] : old.byId) {
        const auto found = now.byId.find(id);
        if (found == now.byId.end()) continue;
        const size_t index = found->second;
        auto &entry = now.entries[index], &was = old.entries[from];
        auto &model = now.models[index], &before = old.models[from];
        entry.staged = was.staged;
        entry.turn = was.turn;
        if (!was.ready) continue;
        if (same(index, from)) {
            before.name = std::move(model.name);
            before.radius = model.radius;
            model = std::move(before);
            entry.rest = std::move(was.rest);
            entry.slots = std::move(was.slots);
            entry.first = was.first;
            entry.human = was.human;
            entry.ready = true;
            entry.shown = was.shown;
            to[from] = index;
            continue;
        }
        if (!base || !acts(from) || !alike(model, before)) continue;
        model.motion = std::move(before.motion);
        to[from] = index;
    }
    // Os perfis são outros objetos: cada corpo procura o dele de novo.
    for (auto& model : now.models) model.motion.profileRevision = 0;
    const auto carry = [&](Data::Placed& one) {
        one.model = *to[one.model];
        one.motion.profileRevision = 0;
        return std::move(one);
    };
    for (auto& [id, one] : old.placed) if (to[one.model]) now.placed.emplace(id, carry(one));
    if (old.lead && to[old.lead->model]) now.lead = carry(*old.lead);

    now.indexRevision = old.indexRevision + 1;
    data.swap(fresh.data);
}

void Actors::stage(std::span<const std::string_view> models) {
    for (auto& entry : data->entries) entry.staged = false;
    for (const auto id : models)
        if (const auto found = data->byId.find(id); found != data->byId.end()) data->entries[found->second].staged = true;
}
std::span<const CharacterInfo> Actors::crowd() {
    auto& d = *data;
    std::vector<uint8_t> worn(d.textures.size()), taken(d.entries.size());
    size_t layers = 0, bytes = 0;
    const auto more = [&](const Entry& entry) {
        return size_t(std::ranges::count_if(entry.wears, [&](uint32_t t) { return !worn[t]; }));
    };
    const auto take = [&](size_t index) {
        if (std::exchange(taken[index], uint8_t(1))) return;
        layers += more(d.entries[index]);
        bytes += d.entries[index].bytes;
        for (const uint32_t t : d.entries[index].wears) worn[t] = 1;
    };
    for (const size_t index : d.asked) take(index);
    for (size_t i = 0; i < d.entries.size(); ++i) if (d.entries[i].staged) take(i);
    d.street.clear();
    // O tamanho no disco vale pelo que a malha ocupa: sobra um pouco, e não é preciso abrir ninguém para escolher.
    for (size_t slot = 0; slot < d.characterModels.size(); ++slot) {
        const size_t index = d.characterModels[slot];
        const auto& entry = d.entries[index];
        const size_t after = layers + more(entry), size = bytes + entry.bytes;
        if (entry.broken || (!taken[index] && (after > MaxLayers || size > ramBudget || size + 2 * after * TileBytes > vramBudget)))
            continue;
        take(index);
        d.entries[index].staged = true;
        d.street.push_back(d.characterInfos[slot]);
    }
    return d.street;
}
std::string Actors::takeTrouble() { return std::exchange(data->trouble, {}); }
CastUsage Actors::usage() const {
    CastUsage usage{.catalog = uint32_t(data->entries.size())};
    for (const auto& entry : data->entries) {
        usage.loaded += entry.ready;
        usage.shown += entry.shown;
        if (entry.shown) usage.vram += entry.rest.size();
    }
    for (const auto& texture : data->textures) usage.layers += texture.slot >= 0;
    usage.ram = data->loadedBytes();
    usage.vram += 2 * usage.layers * TileBytes;
    return usage;
}

void Actors::setGround(Ground ground) { data->ground = std::move(ground); }
void Actors::setMotion(const nlohmann::json& profiles) {
    if (!data->captures && profiles.is_null()) return;
    data->movement().profiles.overlay(profiles);
    data->motionOverlay = profiles;
}
void Actors::setFalls(const ragdoll::Falls* falls) { data->falls = falls; }
void Actors::translate(glm::vec3 d) {
    data->onlooker += d;
    const auto shift = [d](Motion& m) {
        m.at += d;
        m.feet += d;
        if (m.sight) *m.sight += d;
        m.hair.anchor += d;
        for (auto& palm : m.palms) palm += d;
        for (auto& foothold : m.footholds)
            for (auto& sole : foothold.sole) {
                sole.x += d.x;
                sole.y += d.z;
            }
    };
    for (auto& model : data->models) shift(model.motion);
    for (auto& [id, placed] : data->placed) shift(placed.motion);
    if (data->lead) shift(data->lead->motion);
}
void Actors::replaceFalls(const ragdoll::Falls& owner, const ragdoll::Falls* next) noexcept {
    if (data->falls == &owner) data->falls = next;
}
void Actors::setProps(std::span<const PropPose> props) { data->props = props; }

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
        result.lost[j] = motion->lost[j / 32] >> j % 32 & 1;
        const Transform bind = shownBind(*model, *motion, j);
        const mat3 turned = basis * glm::inverse(bind.basis);
        result.world[j] = {deformation.origin + origin - turned * bind.origin,
                           glm::normalize(glm::quat_cast(turned))};
    }
    const auto& v = motion->velocity[1]; // Sem o giro: x e z no mundo.
    result.velocity = {v.x, 0.f, v.z};
    return result;
}

// Morte que ainda não acabou nem começou: o clipe `morte` existe, não repete e o corpo está sendo visto.
// Sem o corpo visto, ou com o clipe já no fim, não há o que esperar.
bool Actors::dying(std::string_view id) const {
    const auto inPlan = data->placed.find(id);
    const auto inCast = data->byId.find(id);
    if (inPlan == data->placed.end() && inCast == data->byId.end()) return false;
    const Model& model = inPlan != data->placed.end() ? data->models[inPlan->second.model] : data->models[inCast->second];
    const Motion& motion = inPlan != data->placed.end() ? inPlan->second.motion : model.motion;
    const auto clip = std::ranges::find(model.clips, std::string_view{"morte"}, &Clip::name);
    if (clip == model.clips.end() || clip->loops() || !motion.seen) return false;
    const int source = int(clip - model.clips.begin());
    // Ainda não entrou no clipe: `advance` roda antes de `animate`, então a queda espera o quadro seguinte.
    if (motion.source != source) return true;
    return motion.clipTime[source] < clip->duration;
}

// De pé, parado, na pose de repouso: a mesma conta de `figure(id)` com a pele assentada sobre o piso em `feet`.
std::optional<ragdoll::Figure> Actors::figure(std::string_view id, vec3 feet, quat orientation,
                                            std::span<const std::string_view> detached) const {
    const auto found = data->byId.find(id);
    if (found == data->byId.end() || !data->open(found->second) || !data->models[found->second].joints) return std::nullopt;
    const auto& model = data->models[found->second];
    Skeleton local{}, world{};
    sampleLocal(model, model.clips.front(), 0.f, local);
    solveWorld(model, local, world);
    ragdoll::Figure result{&model.rig, std::vector<ragdoll::Pose>(model.joints), std::vector<uint8_t>(model.joints)};
    const vec3 origin = feet - Up * model.floor;
    for (uint32_t j = 0; j < model.joints; ++j)
        result.world[j] = {origin + orientation * world[j].origin, glm::normalize(orientation * world[j].rotation)};
    if (!detached.empty()) {
        const auto anchor = anchorsOf(model, detached);
        for (uint32_t j = 0; j < model.joints; ++j) result.lost[j] = anchor[j] != MaxBones;
    }
    return result;
}

bool Actors::detach(ragdoll::Figure& figure, std::string_view piece, std::span<const std::string_view> lost) const {
    const auto& model = data->models[data->byId.find(figure.rig->model)->second];
    const auto part = std::ranges::find(model.parts, piece, &Part::id);
    if (part == model.parts.end() || !model.severs(size_t(part - model.parts.begin())) ||
        figure.lost[part->joints.front().joint]) return false;
    std::ranges::fill(figure.lost, uint8_t{1});
    for (const auto [joint, anchor] : part->joints) figure.lost[joint] = 0;
    for (const auto id : lost) {
        const auto other = std::ranges::find(model.parts, id, &Part::id);
        if (id == piece || other == model.parts.end() || !within(*other, *part)) continue;
        for (const auto [joint, anchor] : other->joints) figure.lost[joint] = 1;
    }
    return true;
}

const ragdoll::Rig* Actors::rig(std::string_view model) const {
    const auto found = data->byId.find(model);
    if (found == data->byId.end() || !data->open(found->second) || !data->models[found->second].joints) return nullptr;
    return &data->models[found->second].rig;
}
std::span<const motion::Style> Actors::motionStyles() const { return data->movement().library.styles(); }
std::vector<MotionBody> Actors::motionBodies() const {
    std::vector<MotionBody> result;
    for (size_t i = 0; i < data->models.size(); ++i) {
        const auto& model = data->models[i];
        const bool person = model.kind == KindCharacter || model.kind == KindPlayer;
        // Só o pacote diz se uma criatura tem corpo de gente.
        if (model.kind == KindCreature && !data->entries[i].human) data->open(i);
        if (person || data->entries[i].human.value_or(false)) result.push_back({model.id, model.name, model.kind == KindPlayer});
    }
    return result;
}
nlohmann::json Actors::motionProfile(std::string_view instance, std::string_view model,
                                     const nlohmann::json& profiles) const {
    return data->movement().profiles.preview(profiles, instance, model);
}
void Actors::setResidentPosePolicy(bool reduce, bool parallel) {
    data->reduceResidentPoses = reduce;
    data->parallelResidentPoses = parallel;
}
ResidentPoseStats Actors::residentPoseStats() const { return data->poseStats; }

std::optional<MotionDebug> Actors::motionDebug(std::string_view id, bool placedOnly) const {
    const Motion* motion = nullptr;
    bool poseEvaluated = true;
    if (id.empty() && !placedOnly) {
        if (data->lead) motion = &data->lead->motion;
        else if (data->playerModel) motion = &data->models[*data->playerModel].motion;
    } else if (const auto at = data->placed.find(id); at != data->placed.end()) {
        motion = &at->second.motion;
        poseEvaluated = at->second.poseEvaluated;
    } else if (placedOnly) return std::nullopt;
    else if (data->lead && data->models[data->lead->model].id == id) {
        motion = &data->lead->motion;
    } else if (const auto found = data->byId.find(id); found != data->byId.end()) {
        motion = &data->models[found->second].motion;
    }
    if (!motion || !motion->seen) return std::nullopt;
    if (std::ranges::none_of(data->crowd.bodies, [motion](const ActorBody& b) { return b.id == motion; }))
        return std::nullopt;
    MotionDebug out{};
    out.feet = motion->feet;
    out.yaw = motion->yaw;
    out.footHeld = {motion->footholds[0].held, motion->footholds[1].held};
    out.footStepping = {motion->footholds[0].step >= 0.f, motion->footholds[1].step >= 0.f};
    out.sink = motion->sink;
    out.footing = motion->footing;
    out.poseEvaluated = poseEvaluated;
    out.footIk = motion->footing > 0.f;
    out.footContact = {motion->footholds[0].plant, motion->footholds[1].plant};
    if (motion->source != Roam) return out;
    const auto& library = data->captures->library;
    const auto& tr = motion->mover.trace();
    out.clip = tr.clip;
    out.frame = tr.frame;
    if (tr.clip < library.clips().size()) {
        const uint32_t s = library.clips()[tr.clip].style;
        if (s < library.styles().size()) out.style = library.styles()[s].id;
    }
    out.mirrored = tr.mirrored;
    out.jumped = tr.jumped;
    out.gait = tr.gait;
    out.gaits = tr.gaits;
    out.rate = tr.rate;
    out.stretch = tr.stretch;
    out.cost = tr.cost;
    out.poseCost = tr.poseCost;
    out.costs = tr.costs;
    out.queryPath = tr.queryPath;
    out.matchedPath = tr.matchedPath;
    out.queryFacing = tr.queryFacing;
    out.matchedFacing = tr.matchedFacing;
    return out;
}

// Distância a partir da qual o corpo troca para a malha simples.
constexpr float passingFrom = 14.f; // Daqui em diante, em metros, o corpo de figurante basta.
float simplifies(const Model& model) { return model.kind == KindCreature ? creatureSimplifies(model.span) : 6.5f; }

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
    auto play = [&](size_t index, size_t slot) {
        auto& model = models[index];
        if (!drawn(index)) {
            model.motion.seen = false;
            return;
        }
        auto& m = model.motion;
        if (!state.actors[slot].visible) {
            m.seen = false;
            return;
        }
        if (int(slot) == state.carried && !load.ready) {
            m.seen = false;
            return;
        }
        const vec3 feet = finite(state.actors[slot].feet) ? state.actors[slot].feet : vec3{0.f};
        const float distance = lengthSquared(feet - viewer);
        model.lod = keepsFine(distance, simplifies(model), model.lod == 1) ? 0 : 1;
        const bool snap = appears(m, feet);
        const auto& geometry = model.lods[model.lod];
        // Quem vai no ombro cai pela pose que a carga calculou; os outros, pela queda.
        const auto fall = int(slot) == state.carried ? std::span<const ragdoll::Pose>{load.pose}.first(model.joints)
                                                     : fallen(model.id, model);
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
            pose.action = actor.action;
            pose.marks = actor.marks;
            act(model, m, pose, model.id, feet, geometry, dt, snap);
        } else {
            Cue cue{state.actors[slot], stateClip(state, int(slot))};
            cue.actor.feet = feet;
            if (!std::isfinite(cue.actor.yaw)) cue.actor.yaw = 0.f;
            if (state.critical && !state.members.empty() && state.members[slot].criticalHurt > 0)
                cue.actor.hurt = std::max(scalar(cue.actor.hurt), state.members[slot].criticalHurt);
            cue.target = onlooker;
            cue.seat = cue.imposed == RSit;
            cue.reach = state.actors[slot].reach;
            cue.speaking = state.speaking == int(slot);
            advanceResident(model, m, cue, model.id, *captures, uint32_t(slot), dt, snap);
            drawResident(model, m, cue, captures->library, ground, geometry, crowd, uint32_t(slot), dt, snap);
        }
        posed.push_back(&geometry);
    };
    for (size_t slot = 0; slot < state.actors.size(); ++slot) {
        if (!state.members.empty() && state.members[slot].creature) {
            if (castCreature) play(*castCreature, slot);
        } else if (slot < characterModels.size()) play(characterModels[slot], slot);
    }
}

void Actors::animate(vec3 viewer, float dt, const BanePose& bane, std::span<const PlacedActor> placed,
                     const GameState* cast, std::span<const CreaturePose> creatures) {
    dt = std::isfinite(dt) ? std::max(0.f, dt) : 0.f;
    data->poseStats = {};
    data->posed.clear();
    data->veiled.clear();
    data->crowd.clear();
    data->summon(bane, placed, cast, creatures);
    data->load.ready = false;
    data->load.model = cast && cast->carried >= 0 && size_t(cast->carried) < std::min(data->characterModels.size(), cast->actors.size())
                       && (cast->members.empty() || !cast->members[cast->carried].creature)
                       && data->drawn(data->characterModels[size_t(cast->carried)])
        ? &data->models[data->characterModels[size_t(cast->carried)]] : nullptr;
    // Em terceira pessoa, quem olha para o jogador olha para o rosto dele, e não para a câmera.
    const auto asked = data->byId.find(bane.model);
    const bool common = asked != data->byId.end() && data->models[asked->second].kind == KindCharacter;
    const auto played = common ? std::optional(asked->second) : data->playerModel;
    const bool present = bane.visible && played && data->drawn(*played);
    const float tall = played ? data->models[*played].height : 0.f;
    data->onlooker = bane.visible && tall > 0.f && finite(bane.feet)
        ? bane.feet + Up * (tall * (bane.crouched ? .68f : .93f)) : viewer;
    if (!common || !present) data->lead.reset();
    if (common) {
        if (data->playerModel) data->models[*data->playerModel].motion.seen = false;
        if (present) {
            const auto& model = data->models[*played];
            if (!data->lead || data->lead->model != *played) data->lead = Data::Placed{*played, 99u, enter(model, *played)};
            auto& motion = data->lead->motion;
            // O aparelho e a lanterna que ele leva.
            std::array<const Model*, 2> items{};
            size_t count = 0;
            for (const auto id : {bane.held, bane.light})
                if (const auto item = data->byId.find(id); item != data->byId.end() && data->models[item->second].kind == KindHeld &&
                                                           data->drawn(item->second))
                    items[count++] = &data->models[item->second];
            const bool snap = appears(motion, bane.feet);
            advanceLead(model, motion, bane, *data->captures, dt, snap);
            drawLead(model, motion, bane, std::span{items}.first(count), data->captures->library, data->ground, model.lods[0],
                     data->crowd, data->load, dt, snap);
            data->posed.push_back(&model.lods[0]);
            for (const auto* item : std::span{items}.first(count)) data->posed.push_back(&item->lods[0]);
        }
    } else if (data->playerModel) {
        // O jogador fica sempre junto da câmera, no modelo próximo.
        auto& player = data->models[*data->playerModel];
        if (!present) player.motion.seen = false;
        else {
            BanePose pose = bane;
            if (!finite(pose.feet)) pose.feet = {};
            if (!std::isfinite(pose.yaw)) pose.yaw = 0.f;
            const bool snap = appears(player.motion, pose.feet);
            advanceBane(player, player.motion, pose, *data->captures, dt, snap);
            const size_t before = data->crowd.bodies.size();
            drawBane(player, player.motion, pose, data->captures->library, data->ground, player.lods[0], data->crowd,
                     data->load, dt, snap);
            data->posed.push_back(&player.lods[0]);
            // Com modelo de vista a câmera de quem joga nunca vê o corpo: ele fica só para sombras e reflexos.
            if (pose.sights)
                for (size_t i = before; i < data->crowd.bodies.size(); ++i) data->crowd.bodies[i].unseen = data->crowd.bodies[i].bands;
            const auto found = pose.sights ? data->byId.find(player.id + std::string(ViewSuffix)) : data->byId.end();
            if (found != data->byId.end() && data->drawn(found->second)) {
                const Model& view = data->models[found->second];
                std::array<const Model*, 2> items{};
                size_t count = 0;
                for (const auto id : {pose.sights->held, pose.sights->light})
                    if (const auto item = data->byId.find(id); item != data->byId.end() && data->models[item->second].kind == KindHeld &&
                                                               data->drawn(item->second))
                        items[count++] = &data->models[item->second];
                const size_t drawn = data->crowd.bodies.size();
                drawView(view, pose, {player.clips[BRecoil].duration, player.clips[BPump].duration, player.clips[BReload1].duration},
                         view.lods[0], std::span{items}.first(count), data->crowd);
                if (data->crowd.bodies.size() > drawn) {
                    data->posed.push_back(&view.lods[0]);
                    for (const auto* item : std::span{items}.first(count)) data->posed.push_back(&item->lods[0]);
                }
            }
        }
    }
    if (cast) data->perform(*cast, viewer, dt);
    size_t vertices = 0, indices = 0;
    for (const auto* lod : data->posed) {
        vertices += lod->count;
        indices += lod->indices.size();
    }
    for (const auto& prop : data->props) {
        const auto found = data->byId.find(prop.model);
        if (found == data->byId.end() || data->models[found->second].kind != KindHeld || !data->drawn(found->second)) continue;
        const auto& model = data->models[found->second];
        const auto& mesh = model.lods[lengthSquared(prop.at - viewer) > 4.f * 4.f];
        if (vertices + mesh.count > data->maxVertices || indices + mesh.indices.size() > data->indices.size()) break;
        vertices += mesh.count;
        indices += mesh.indices.size();
        const Transform place{glm::mat3_cast(prop.turn), {}};
        data->crowd.add(model, &prop, mesh, {}, prop.at, std::span{&place, 1}, {});
        data->posed.push_back(&mesh);
    }
    // O corpo pode estar oculto enquanto a vista de primeira pessoa está ativa.
    data->perform(placed, creatures, viewer, dt, vertices, indices, bane.sights ? &*bane.sights : nullptr);
    data->arrange();
}

float Actors::duration(BaneMotion motion) const {
    const auto clip = size_t(motion);
    if (!data->playerModel || !clip || !data->open(*data->playerModel)) return 0.f;
    const auto& clips = data->models[*data->playerModel].clips;
    return clip <= clips.size() ? clips[clip - 1].duration : 0.f;
}

float Actors::weaponDuration(BaneMotion motion, bool firstPerson) const {
    const auto clip = motion == BaneMotion::Recoil ? VFire : motion == BaneMotion::Pump ? VPump :
                      motion == BaneMotion::Reload1 ? VReload : ViewClipCount;
    if (clip != ViewClipCount && firstPerson && data->playerModel) {
        const auto found = data->byId.find(data->models[*data->playerModel].id + std::string(ViewSuffix));
        if (found != data->byId.end() && data->open(found->second)) {
            const auto& clips = data->models[found->second].clips;
            if (clip < clips.size() && clips[clip].duration > 0.f) return clips[clip].duration;
        }
    }
    return duration(motion);
}

// Os buffers da GPU têm tamanho fixo: criaturas e personagens postos dividem o que o jogador e o elenco deixaram.
void Actors::Data::perform(std::span<const PlacedActor> people, std::span<const CreaturePose> creatures, vec3 viewer,
                           float dt, size_t usedV, size_t usedI, const Sights* sights) {
    list.clear();
    auto enlist = [&](const PlacedActor* person, const CreaturePose& creature, std::string_view id,
                      std::string_view modelId, vec3 at) {
        const auto it = byId.find(modelId);
        if (it == byId.end() || !drawn(it->second)) return;
        const auto kind = models[it->second].kind;
        if (kind == KindPlayer || kind == KindHeld || kind == KindView || (kind == KindCharacter && !person)) return; // Sem corpo na cena.
        // Sentado num assento, pés e rumo são os do móvel; a regra vale só aqui.
        const bool seated = person && person->motion == ResidentMotion::Sit && person->seat && has(models[it->second], RSit);
        const vec3 feet = seated ? person->seat->at : finite(at) ? at : vec3{0.f};
        const Model* item = nullptr;
        if (person && kind != KindCreature && !person->concealed && !person->held.empty())
            if (const auto held = byId.find(person->held);
                held != byId.end() && models[held->second].kind == KindHeld && drawn(held->second))
                item = &models[held->second];
        list.push_back({person, creature, id, it->second, feet, lengthSquared(feet - viewer), -1,
                        seated ? person->seat : std::nullopt, item});
    };
    for (const auto& pose : creatures)
        if (pose.visible) {
            vec3 at = pose.feet;
            if (!pose.piece.empty()) {
                // Uma peça só aparece onde a queda a pôs.
                const auto found = byId.find(pose.species);
                if (found == byId.end()) continue;
                const auto& model = models[found->second];
                const auto fall = fallen(pose.id, model);
                const auto part = std::ranges::find(model.parts, pose.piece, &Part::id);
                if (fall.empty() || part == model.parts.end()) continue;
                at = fall[part->joints.front().joint].origin;
            }
            enlist(nullptr, pose, pose.id, pose.species, at);
        }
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
    const auto meshOf = [&](const Candidate& c, int lod) -> const Lod& {
        auto& model = models[c.modelIndex];
        return model.kind == KindCreature ? partial(model, size_t(lod), c.creature.lost, c.creature.piece) : model.lods[lod];
    };
    // Passada 1: garante o máximo de instâncias próximas em LOD1 dentro do buffer GPU fixo.
    for (auto& c : list) {
        const int least = c.person && c.person->crowd && models[c.modelIndex].lods[2].count ? 2 : 1;
        const auto& far = meshOf(c, least);
        if (fits(usedV + far.count, usedI + far.indices.size())) {
            c.lod = least;
            usedV += far.count;
            usedI += far.indices.size();
            // O que ele leva entra depois do corpo; sem espaço, o corpo aparece de mãos vazias.
            if (c.item) {
                const Lod& lod = c.item->lods[0];
                if (fits(usedV + lod.count, usedI + lod.indices.size())) {
                    usedV += lod.count;
                    usedI += lod.indices.size();
                } else c.item = nullptr;
            }
        }
    }
    // Passadas 2 e 3: da mais próxima à mais distante, primeiro tira todos do corpo de figurante e só
    // depois gasta a folga com o corpo de perto.
    for (const int to : {1, 0}) for (auto& c : list) {
        const auto& model = models[c.modelIndex];
        if (c.lod != to + 1) continue;
        if (to) {
            if (c.dist2 > passingFrom * passingFrom) continue;
        } else {
            const auto was = placed.find(c.id);
            if (!keepsFine(c.dist2, simplifies(model), was == placed.end() || !was->second.fine)) continue;
        }
        const auto &finer = meshOf(c, to), &coarser = meshOf(c, to + 1);
        const size_t dv = finer.count - coarser.count;
        const size_t di = finer.indices.size() - coarser.indices.size();
        if (!fits(usedV + dv, usedI + di)) continue;
        c.lod = to;
        usedV += dv;
        usedI += di;
    }

    poseJobs.clear();
    for (auto& c : list) {
        const auto& model = models[c.modelIndex];
        auto found = placed.find(c.id);
        if (c.lod < 0) {
            if (c.person && model.kind != KindCreature) ++poseStats.omitted;
            if (found != placed.end()) placed.erase(found);
            continue;
        }
        if (found == placed.end()) {
            const auto count = uint32_t(placed.size());
            found = placed.emplace(c.id, Placed{c.modelIndex, count, enter(model, count)}).first;
        }
        c.state = &found->second;
        auto& state = *c.state;
        auto& m = state.motion;
        state.fine = c.lod == 0;
        if (!fallen(c.id, model).empty() || model.kind == KindCreature) continue;

        const auto& pose = *c.person;
        Cue cue;
        cue.actor.feet = c.feet;
        cue.actor.yaw = std::isfinite(pose.yaw) ? pose.yaw : 0.f;
        if (c.seat) {
            cue.actor.yaw = c.seat->yaw;
            cue.seat = true;
        }
        cue.actor.talk = pose.talk;
        cue.actor.marks = pose.marks;
        cue.actor.alive = true;
        cue.face = pose.face;
        cue.actor.mouth = pose.mouth;
        cue.gesture = pose.gesture;
        cue.reach = pose.reach;
        cue.speaking = pose.talk > 0.f || pose.mouth.known;
        cue.scale = pose.scale;
        cue.cloth = pose.cloth;
        cue.state = pose.state;
        cue.wishVelocity = pose.wishVelocity;
        // Morte, queda e transporte são do corpo: o controlador não os encobre.
        if (pose.motion != ResidentMotion::Die && pose.motion != ResidentMotion::Fall &&
            pose.motion != ResidentMotion::Carried) {
            cue.controller = pose.controller;
            cue.item = c.item;
        }
        cue.target = pose.face.gaze == Gaze::Perceived ? pose.attention : onlooker;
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
        ++poseStats.bodies;
        if (cue.controller.poses) ++poseStats.controlled;
        const vec3 previousAt = m.at;
        const int previousSource = m.source;
        const bool snap = appears(m, c.feet);
        advanceResident(model, m, cue, c.id, *captures, state.seed, dt, snap);
        state.poseElapsed += dt;
        state.poseLeft -= dt;
        state.poseJump |= m.jumped;
        const bool valid = !state.skin.transforms.empty();
        int tier = 0;
        if (reduceResidentPoses) {
            if (c.dist2 >= 14.f * 14.f) tier = 1;
            if (pose.concealed || (sights && c.dist2 > 6.f * 6.f &&
                glm::dot(c.feet - sights->eye, unit(sights->forward, Forward)) < -std::max(2.f, model.height * cue.scale)))
                tier = 2;
        }
        const auto critical = [](int source) {
            return source == RDie || source == RFall || source == RCarried || source == Fallen;
        };
        const bool evaluate = tier == 0 || !valid || snap || tier != state.poseTier || m.changed ||
            std::abs(std::remainder(cue.actor.yaw - m.yaw, Tau)) > .35f || pose.reach ||
            m.gesturing.grasp[0] > 0.f || m.gesturing.grasp[1] > 0.f ||
            !pose.held.empty() || state.hadItem || critical(m.source) || critical(previousSource) ||
            critical(cue.imposed) || state.poseLeft <= 0.f;
        state.poseEvaluated = evaluate;
        state.hadItem = !pose.held.empty();
        if (evaluate) {
            const float period = tier == 1 ? .05f : tier == 2 ? .13333333f : 0.f;
            const bool firstReduced = tier > 0 && (!valid || state.poseTier != tier);
            state.poseLeft = period * (firstReduced ? .25f + .25f * float(state.seed % 4) : 1.f);
            const bool visualSnap = snap || !valid || (state.poseTier == 2 && tier < 2);
            m.jumped = state.poseJump;
            c.job = poseJobs.size();
            poseJobs.push_back({&c, cue, {}, state.poseElapsed, visualSnap, {}, {}});
            state.poseElapsed = 0.f;
            state.poseJump = false;
            ++poseStats.evaluated;
        } else {
            const vec3 before = m.feet;
            const auto root = cue.controller.rootFeet();
            if (root.weight > 0.f && sameRig(model, *cue.controller.poses)) m.feet = cue.actor.feet;
            else m.feet += cue.actor.feet - previousAt;
            const vec3 delta = m.feet - before;
            if (m.sight) *m.sight += delta;
            for (auto& palm : m.palms) palm += delta;
            ++poseStats.reused;
        }
        state.poseTier = tier;
    }

    auto prepare = [&](size_t begin, size_t end) {
        for (size_t i = begin; i < end; ++i) {
            auto& job = poseJobs[i];
            job.thread = std::this_thread::get_id();
            try {
                auto& c = *job.candidate;
                prepareResident(models[c.modelIndex], c.state->motion, job.cue, captures->library,
                                job.dt, job.snap, job.sample);
            } catch (...) {
                job.error = std::current_exception();
            }
        }
    };
    if (parallelResidentPoses && poseJobs.size() >= 4) {
        if (!poseWorkers)
            poseWorkers.emplace(std::min(3u, std::max(1u, std::thread::hardware_concurrency()) - 1));
        poseWorkers->run(poseJobs.size(), 1, prepare);
    } else prepare(0, poseJobs.size());
    std::array<std::thread::id, 4> threads{};
    for (const auto& job : poseJobs) {
        if (job.error) std::rethrow_exception(job.error);
        if (std::find(threads.begin(), threads.begin() + poseStats.workers, job.thread) ==
            threads.begin() + poseStats.workers)
            threads[poseStats.workers++] = job.thread;
    }

    for (const auto& c : list) {
        if (!c.state) continue;
        const auto& model = models[c.modelIndex];
        auto& state = *c.state;
        auto& m = state.motion;
        const auto& mesh = meshOf(c, c.lod);
        const auto fall = fallen(c.id, model);
        const Model* carried = nullptr;
        if (!fall.empty()) {
            if (model.kind != KindCreature) {
                state.skin.transforms.clear();
                state.poseElapsed = state.poseLeft = 0.f;
                state.poseTier = -1;
                state.poseJump = state.hadItem = false;
                state.poseEvaluated = true;
            }
            const quat facing = glm::normalize(c.creature.orientation);
            const vec3 front = facing * Forward;
            drawFallen(model, m, fall, c.creature.lost, c.feet, facing, std::atan2(front.x, front.z),
                       fallenFace(model, m, c.person && c.person->motion == ResidentMotion::Die, dt),
                       c.person ? c.person->face.surface : vec3{1.f}, c.creature.marks, mesh, crowd);
        } else if (model.kind == KindCreature) {
            const bool snap = appears(m, c.feet);
            act(model, m, c.creature, c.id, c.feet, mesh, dt, snap);
        } else if (state.poseEvaluated) {
            auto& job = poseJobs[c.job];
            carried = job.cue.item;
            finishResident(model, m, job.cue, ground, mesh, crowd, state.seed, job.dt, job.snap, job.sample, &state.skin);
            if (m.footing > 0.f) ++poseStats.ik;
        } else {
            const auto& pose = *c.person;
            const auto& skin = state.skin;
            crowd.add(model, &m, mesh, skin.expression, m.feet - Up * model.floor, skin.transforms,
                      pose.marks, 1.f, skin.gaze, pose.face.surface, skin.sway, pose.scale, pose.cloth);
        }
        if (c.person && c.person->concealed) {
            veiled.push_back(uint32_t(posed.size()));
            auto& body = crowd.bodies.back();
            body.bands = {};
            body.unseen = {};
        }
        posed.push_back(&mesh);
        if (carried) posed.push_back(&carried->lods[0]);
    }
}

PlacedActor rehearse(std::string id, std::string modelId, vec3 center, Posture posture, float seconds,
                     std::string state) {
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
    vec2 wish{};
    for (const auto& leg : circuit) {
        const float part = std::min(1.f, left / leg.time), angle = leg.turn * part;
        const bool arc = leg.turn != 0.f && leg.travel.y != 0.f;
        const float radius = arc ? leg.travel.y / leg.turn : 0.f;
        const vec2 step = arc ? vec2{-radius * (1.f - std::cos(angle)), radius * std::sin(angle)} : leg.travel * part;
        const float s = std::sin(yaw), c = std::cos(yaw);
        at += vec2{-step.x * c + step.y * s, step.x * s + step.y * c};
        yaw += angle;
        if ((left -= leg.time) <= 0.f) {
            const vec2 local = leg.travel / leg.time;
            const float sy = std::sin(yaw), cy = std::cos(yaw);
            wish = {-local.x * cy + local.y * sy, local.x * sy + local.y * cy};
            break;
        }
    }
    PlacedActor actor{std::move(id), std::move(modelId), center + vec3{at.x, 0.f, at.y}, std::remainder(yaw, Tau)};
    actor.posture = posture;
    actor.state = std::move(state);
    actor.wishVelocity = wish;
    return actor;
}

std::optional<ResidentMotion> residentMotion(std::string_view name) {
#define VENN_POSE(label, motion) if (name == label) return ResidentMotion::motion;
#include "../catalog/poses.inc"
#undef VENN_POSE
    return std::nullopt;
}

std::optional<Mood> moodNamed(std::string_view name) {
#define VENN_MOOD(label, mood) if (name == label) return Mood::mood;
#include "../catalog/moods.inc"
#undef VENN_MOOD
    return std::nullopt;
}

Face faceOf(const nlohmann::json& npc) {
    const auto gaze = npc.value("gaze", std::string{});
    return {moodNamed(npc.value("mood", std::string{})).value_or(Mood::Neutral), npc.value("mood_amount", 1.f),
            gaze == "jogador" ? Gaze::Player : gaze == "frente" ? Gaze::Ahead : Gaze::Free,
            {npc.value("skin", 1.f), npc.value("eyes", 1.f), npc.value("hair", 1.f)}, npc.value("life", 1.f)};
}

std::span<const CharacterInfo> Actors::characters() const { return data->characterInfos; }
const HeldInfo* Actors::held(std::string_view id) const {
    const auto found = data->byId.find(id);
    if (found == data->byId.end() || data->models[found->second].kind != KindHeld || !data->open(found->second)) return nullptr;
    return &data->models[found->second].held;
}
std::optional<vec3> Actors::eyes(std::string_view id) const {
    if (const auto at = data->placed.find(id); at != data->placed.end()) return at->second.motion.sight;
    for (const size_t index : data->characterModels)
        if (const auto& model = data->models[index]; model.id == id)
            return model.motion.seen ? model.motion.sight : std::nullopt;
    return std::nullopt;
}
std::optional<std::array<vec3, 2>> Actors::palms(std::string_view id) const {
    const auto of = [](const Motion& m) { return m.seen ? std::optional(m.palms) : std::nullopt; };
    if (id.empty() && data->lead) return of(data->lead->motion);
    if (id.empty()) return data->playerModel ? of(data->models[*data->playerModel].motion) : std::nullopt;
    if (const auto at = data->placed.find(id); at != data->placed.end()) return of(at->second.motion);
    for (const size_t index : data->characterModels)
        if (const auto& model = data->models[index]; model.id == id) return of(model.motion);
    return std::nullopt;
}
const CharacterInfo* Actors::findCharacter(std::string_view id) const {
    auto it = data->charInfoById.find(std::string(id));
    return it == data->charInfoById.end() ? nullptr : &data->characterInfos[it->second];
}

bool Actors::hasPose(std::string_view model, ResidentMotion motion) const {
    if (motion <= ResidentMotion::Limp) return true; // Andar, mancar e a pose automática não têm clipe próprio.
    const auto found = data->byId.find(model);
    if (found == data->byId.end() || !data->open(found->second)) return true;
    return has(data->models[found->second], int(uint32_t(motion) - uint32_t(ResidentMotion::Idle)));
}

bool Actors::hasView(std::string_view id) const {
    return data->byId.find(std::string(id) + std::string(ViewSuffix)) != data->byId.end();
}

Playable Actors::usual() const {
    Playable who;
    if (data->playerModel) {
        const Model& player = data->models[*data->playerModel];
        who.id = player.id;
        who.name = player.name;
        return who;
    }
    if (data->characterInfos.empty()) return {};
    const CharacterInfo& first = data->characterInfos.front();
    who.id = first.id;
    who.name = first.name;
    who.model = first.id;
    who.carries.reset(size_t(Gear::Shotgun));
    who.eye = std::round(first.height * .93f * 100.f) / 100.f;
    return who;
}

std::vector<PartBounds> Actors::partBounds(std::string_view species) const {
    std::vector<PartBounds> result;
    const auto found = data->byId.find(species);
    if (found == data->byId.end() || !data->open(found->second)) return result;
    const auto& model = data->models[found->second];
    if (model.kind != KindCreature || !model.joints) return result;
    const auto& rest = model.clips.front();
    Skeleton local{}, world{};
    sampleLocal(model, rest, 0.f, local);
    solveWorld(model, local, world);
    if (!model.lods[0].cuts.empty()) {
        // Quem perde membros é mirado de perto: uma caixa por junta, da parte cuja âncora está mais perto dela;
        // no empate, da que tem menos juntas.
        for (uint32_t j = 0; j < model.joints; ++j) {
            const Part* owner = nullptr;
            int nearest = -1;
            for (const auto& part : model.parts) {
                const auto own = std::ranges::find(part.joints, j, &Part::Joint::joint);
                if (own == part.joints.end()) continue;
                const int anchor = own->anchor;
                if (anchor < nearest || (anchor == nearest && part.joints.size() >= owner->joints.size())) continue;
                owner = &part;
                nearest = anchor;
            }
            if (!owner || model.rig.flesh[j].empty()) continue;
            Transform bind = model.bones[j].bind;
            if (!rest.stretch.empty()) bind = stretched(rest.stretch[j], bind);
            const auto [basis, origin] = skinTransform(world[j], bind, mat3{1.f});
            vec3 low{std::numeric_limits<float>::max()}, high{std::numeric_limits<float>::lowest()};
            for (const vec3 p : model.rig.flesh[j]) {
                const vec3 at = basis * p + origin - Up * model.floor;
                low = glm::min(low, at);
                high = glm::max(high, at);
            }
            result.push_back({owner->id, low, high});
        }
        return result;
    }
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

uint64_t Actors::residency() const { return data->residency; }
size_t Actors::meshBytes() const {
    size_t bytes = LooksWords * sizeof(uint32_t);
    for (const auto& entry : data->entries) if (entry.shown) bytes += entry.rest.size();
    return bytes;
}
void Actors::readMeshes(std::span<std::byte> out) const {
    // Cor e recorte por camada: r = rugosidade, g = cutoff na superfície, b = cutoff na sombra.
    std::array<uint32_t, LooksWords> looks{};
    for (const auto& texture : data->textures)
        if (const auto& look = texture.look; texture.slot >= 0)
            looks[size_t(texture.slot)] = uint32_t(look.roughness) | (uint32_t(look.cutoff) << 8u) |
                                          (uint32_t(look.shadowCutoff) << 16u) | (uint32_t(look.surface) << 24u);
    std::memcpy(out.data(), looks.data(), sizeof(looks));
    for (const auto& entry : data->entries)
        if (entry.shown) std::ranges::copy(entry.rest, out.begin() + ptrdiff_t(sizeof(looks) + size_t(entry.first) * sizeof(MeshVertex)));
}
const std::byte* Actors::vertices(uint32_t source) const {
    for (const auto& entry : data->entries)
        if (entry.shown && source >= entry.first && source - entry.first < entry.rest.size() / sizeof(MeshVertex))
            return entry.rest.data() + size_t(source - entry.first) * sizeof(MeshVertex);
    throw std::logic_error("malha fora de cena");
}
std::span<const ActorBody> Actors::bodies() const { return data->crowd.bodies; }
std::span<const glm::mat3x4> Actors::palette() const { return data->crowd.palette; }
std::span<const uint32_t> Actors::indices() const { return std::span{data->indices}.first(data->indexCount); }
uint64_t Actors::indexRevision() const { return data->indexRevision; }
size_t Actors::layerBytes() { return 2 * TileBytes; }
uint32_t Actors::textureLayers() const {
    int last = -1;
    for (const auto& texture : data->textures) last = std::max(last, texture.slot);
    return uint32_t(last + 1);
}
std::vector<uint32_t> Actors::freshLayers(uint64_t since) const {
    std::vector<uint32_t> fresh;
    for (const auto& texture : data->textures)
        if (texture.slot >= 0 && texture.placed > since) fresh.push_back(uint32_t(texture.slot));
    return fresh;
}
void Actors::readLayer(uint32_t layer, std::span<std::byte> out) const {
    const auto& texture = *std::ranges::find(data->textures, int(layer), &Texture::slot);
    std::ifstream file(texture.file, std::ios::binary);
    for (const auto at : {texture.color, texture.normal}) {
        file.seekg(std::streamoff(at));
        if (!file.read(reinterpret_cast<char*>(out.data()), std::streamsize(TileBytes)))
            throw std::runtime_error("Falha lendo as texturas de " + texture.file.string());
        out = out.subspan(TileBytes);
    }
}
uint32_t Actors::maxVertices() const { return data->maxVertices; }
uint32_t Actors::maxIndices() const { return uint32_t(data->indices.size()); }
}
