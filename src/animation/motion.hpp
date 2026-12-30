#pragma once

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <nlohmann/json.hpp>
#include <array>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace venn { class MappedFile; }

// Motion matching: a base de capturas (movimento.vig), os perfis que dizem que estilos cada corpo usa e o
// cursor que escolhe o trecho. Não conhece elenco nem casa: quem chama traz a intenção e o esqueleto.
// Espaço da raiz: chão sob o quadril, +Y para cima, +Z à frente, +X à ESQUERDA.
namespace venn::motion {
constexpr uint32_t Joints = 23;
constexpr uint32_t FeatureCount = 27;
constexpr uint32_t None = std::numeric_limits<uint32_t>::max();

enum Joint : uint32_t {
    Hips, Chest, Chest2, Chest3, Chest4, Neck, Head,
    RightCollar, RightShoulder, RightElbow, RightWrist,
    LeftCollar, LeftShoulder, LeftElbow, LeftWrist,
    RightHip, RightKnee, RightAnkle, RightToe,
    LeftHip, LeftKnee, LeftAnkle, LeftToe,
};

// Idle, Walk e Run saem da velocidade; as outras trocam a lista de estilos, se o perfil as tiver.
enum class Tag : uint8_t { Idle, Walk, Run, Limp, Crouch, Armed };
constexpr size_t TagCount = 6;
struct Label { std::string_view key, text; }; // Chave no JSON e nome para o editor.
std::span<const Label, TagCount> tags();      // Na ordem de Tag.
std::span<const Label> weights();

struct Style { std::string id, label, description; bool symmetric{}; };
struct Clip { uint32_t style, first, count; };
using Features = std::array<float, FeatureCount>; // Normalizadas.
using Pose = std::array<glm::quat, Joints>;       // Locais ao pai; o quadril, à raiz.
struct Match { uint32_t clip = None, frame{}; float cost = std::numeric_limits<float>::infinity(); };
// Medidas da perna em pé, em metros.
struct Build {
    float leg{};   // Coxa mais canela.
    float drop{};  // Do quadril à junta da coxa, para baixo.
    float ankle{}; // Do chão ao tornozelo.
};

class Library {
public:
    explicit Library(const std::filesystem::path&);

    std::span<const Style> styles() const { return styles_; }
    std::span<const Clip> clips() const { return clips_; }
    const nlohmann::json& profiles() const { return profiles_; }
    const std::array<int32_t, Joints>& parents() const { return parents_; }
    const std::array<glm::vec3, Joints>& offsets() const { return offsets_; }
    const Build& build() const { return build_; }

    std::span<const float, FeatureCount> features(uint32_t frame) const {
        return std::span<const float, FeatureCount>{features_.data() + size_t(frame) * FeatureCount, FeatureCount};
    }
    uint8_t gait(uint32_t frame) const { return gait_[frame]; } // 0 parado, 1 andar, 2 correr.
    float pace(uint32_t frame) const { return pace_[frame]; }   // m/s, média em torno do quadro.
    // O último segundo de um trecho não serve de destino: falta futuro para comparar e para tocar.
    uint32_t end(uint32_t clip) const { return clips_[clip].first + clips_[clip].count - Horizon; }
    float normalize(uint32_t feature, float raw) const { return (raw - mean_[feature]) / deviation_[feature]; }
    float denormalize(uint32_t feature, float norm) const { return norm * deviation_[feature] + mean_[feature]; }

    // Quadro mais próximo da consulta entre os de `gaits` (um bit por andar), se custar menos que `limit`, fora das
    // faixas [primeiro, além) de `skip`.
    Match search(std::span<const uint32_t> clips, uint8_t gaits, const Features& query, const Features& weights,
                 float limit = std::numeric_limits<float>::infinity(),
                 std::span<const std::array<uint32_t, 2>> skip = {}) const;
    // Em `time`, em quadros: a pose, o quadril no espaço da raiz e o apoio dos pés esquerdo e direito, de 0 a 1.
    void sample(uint32_t clip, float time, bool mirrored, Pose&, glm::vec3& hips) const;
    glm::vec2 contact(uint32_t clip, float time, bool mirrored) const;

private:
    static constexpr uint32_t Horizon = 30;
    struct Box { uint32_t begin, end; uint8_t gaits; Features low, high; };
    glm::quat rotation(uint32_t frame, uint32_t joint) const;

    std::vector<Style> styles_;
    std::vector<Clip> clips_;
    nlohmann::json profiles_;
    std::array<int32_t, Joints> parents_{};
    std::array<glm::vec3, Joints> offsets_{};
    Build build_;
    Features mean_{}, deviation_{};
    std::vector<float> features_, pace_;
    std::shared_ptr<const MappedFile> file_;
    std::span<const uint8_t> rotations_, hips_, contact_, gait_;
    std::vector<Box> small_, large_;               // De 16 quadros, e de até 4 dessas (begin e end em small_).
    std::vector<std::array<uint32_t, 2>> boxes_;   // Faixa de cada trecho em large_.
};

// Troca esquerda e direita e nega x.
void mirror(Features&);

struct State {
    std::string name;
    std::vector<uint32_t> clips;    // Trechos do estado livre, ordenados.
    std::vector<uint32_t> mirrored; // Os que também valem espelhados.
};

struct Profile {
    std::array<std::vector<uint32_t>, TagCount> clips;    // Trechos de cada etiqueta; vazio: sem lista própria.
    std::array<std::vector<uint32_t>, TagCount> mirrored; // Os que também valem espelhados.
    std::vector<State> states;                            // Estados livres do movimento nomeado escolhido.
    float walk{}, run{};                                  // m/s em que começa cada andar.
    glm::vec2 rate{1.f};                                  // Quanto a passada pode mudar de ritmo.
    float depth{};                                        // Metros que o agachado desce além da captura, no corpo da base.
    Features weights{};
    uint32_t findState(std::string_view name) const;      // Índice em `states` ou None.
};
// A mensagem é para quem edita os perfis.
struct ProfilesError : std::runtime_error { using std::runtime_error::runtime_error; };

// Tabela `motion` de elenco.json. O campo que falta na instância vem do modelo dela, e o que falta neles, de "*"
// (RFC 7386: listas são trocadas inteiras).
class Profiles {
public:
    explicit Profiles(const Library&);
    // Funde `table` na do pacote, chave a chave e campo a campo: basta trazer o que muda, e null tira o campo.
    // Vazia, volta a valer só a do pacote. Se algum perfil ficar inválido, nada muda.
    void overlay(const nlohmann::json& table);
    // Perfil inteiro como ficaria com `table` por cima do pacote, sem conferir nem aplicar nada.
    nlohmann::json preview(const nlohmann::json& table, std::string_view instance, std::string_view model) const;
    uint32_t revision() const { return revision_; } // Muda com overlay(), que invalida o que find() devolveu.
    const Profile& find(std::string_view instance, std::string_view model);
    bool owns(std::string_view instance, std::string_view model) const; // Se há perfil além do padrão.

private:
    Profile build(const nlohmann::json&, const nlohmann::json* movement = nullptr) const;
    nlohmann::json merge(const nlohmann::json& table) const;

    const Library& library_;
    nlohmann::json table_;
    std::unordered_map<std::string, Profile> resolved_;
    uint32_t revision_ = 1;
};

struct Intent {
    glm::vec2 velocity{}; // m/s no plano do corpo: x para a direita, y para a frente.
    float turn{};         // rad/s, positivo para a esquerda.
    Tag tag = Tag::Idle;
    uint32_t state = None;
    std::optional<glm::vec2> wishVelocity; // m/s desejada no plano do corpo (x direita, y frente).
    std::optional<float> wishTurn;         // rad/s desejada, positivo para a esquerda.
    float responsiveness = .22f;           // Meia-vida (s) da mola crítica da trajetória preditiva.
};

struct Trace {
    uint32_t clip = None, frame{};
    bool mirrored{}, jumped{};
    uint8_t gait{}, gaits{};
    float rate = 1.f, stretch = 1.f, cost{}, poseCost{};
    std::array<float, 5> costs{}; // feet, steps, hips, path, facing
    std::array<glm::vec2, 3> queryPath{}, matchedPath{};     // espaço da raiz (+X esquerda, +Z frente)
    std::array<glm::vec2, 3> queryFacing{}, matchedFacing{}; // (sin, cos)
};

// Onde um corpo está na base.
class Mover {
public:
    // `scale`: tamanho do corpo em relação ao da base. Devolve se saltou para outro trecho: a pose muda de
    // repente, e quem a mostra desfaz a diferença aos poucos.
    bool advance(const Library&, const Profile&, const Intent&, float scale, float dt);
    void sample(const Library&, float ago, Pose&, glm::vec3& hips) const; // Como era há `ago` segundos.
    glm::vec2 contact() const { return contact_; }   // Pés esquerdo e direito.
    float stretch() const { return stretch_; }       // Comprimento da passada em relação ao da captura.
    glm::vec2 heading() const { return heading_; }   // Direção do deslocamento, em x e z da raiz.
    const Trace& trace() const { return trace_; }

private:
    uint32_t clip_ = None;
    bool mirrored_{};
    uint8_t gait_{}, gaits_{};
    float time_{}, landed_{}, rate_ = 1.f, stretch_ = 1.f, sinceSearch_{}, sinceJump_{};
    glm::vec2 contact_{1.f}, heading_{0.f, 1.f};
    // O que tocou há pouco: voltar ali repetiria o mesmo meio passo em vez de completá-lo.
    struct Played { float from = -1.f, to{}, age{}; };
    std::array<Played, 4> played_{};
    Intent sought_;
    Trace trace_{};
};

// Junta da base que conduz um osso: mundo_osso = mundo_junta · correction. None: guarda a pose de repouso.
struct Bind { uint32_t joint = None; glm::quat correction{1.f, 0.f, 0.f, 0.f}; };

// Veste um esqueleto com a pose da base.
class Mapping {
public:
    // `order` traz os pais antes dos filhos.
    Mapping(const Library&, std::vector<Bind>, std::vector<int32_t> parents, std::vector<uint32_t> order,
            std::vector<glm::quat> rest, const Build&);
    float scale() const { return scale_; }
    struct Target { glm::vec3 hips; std::array<glm::vec3, 2> ankles; }; // Tornozelos esquerdo e direito.
    // `world` recebe as rotações no espaço da raiz. A perna ainda precisa ser fechada nos tornozelos.
    Target apply(const Library&, const Pose&, glm::vec3 hips, float stretch, glm::vec2 heading,
                 std::span<glm::quat> world) const;

private:
    std::vector<Bind> binds_;
    std::vector<int32_t> parents_;
    std::vector<uint32_t> order_;
    std::vector<glm::quat> rest_;
    Build from_, to_;
    float scale_;
};
}
