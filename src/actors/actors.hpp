#pragma once

#include "cast_usage.hpp"
#include "../animation/gesture.hpp"
#include "../animation/state_poses.hpp"
#include "../gameplay/mark.hpp"
#include "../gameplay/playable.hpp"
#include "../audio/utterance.hpp"
#include "../world/visibility.hpp"
#include <glm/ext/quaternion_float.hpp>
#include <glm/mat3x4.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <nlohmann/json_fwd.hpp>
#include <array>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace venn {
struct GameState;
namespace motion { struct Style; }
namespace ragdoll { struct Rig; struct Figure; class Falls; }

enum class ResidentMotion {
    Auto, Walk, Limp, Idle, Carried, Clean, Die, Drink, Eat, Fall, Fear, Lie, Pain, Shock, Sit, Sleep, Stand, Talk,
    Turn, Wake
};
enum class BaneMotion { Auto, Idle, Raise, Recoil, Pump, Reload1, Reload2, Reload3, Reload4, Strike, Carry };
struct WeaponGesture {
    BaneMotion action = BaneMotion::Auto;
    float progress = 0.f; // Fração do clipe; corpo e modelo de vista podem ter durações diferentes.
};
// Como o corpo anda e espera; que estilos cada uma usa está no perfil de movimento.
enum class Posture { Normal, Crouched, Limping, Armed };
enum class Mood { Neutral, Fear, Anger, Joy, Pain };
enum class Gaze { Free, Player, Ahead, Perceived }; // Olha quem chega perto, segue o jogador de longe, só à frente ou ao ponto percebido.
struct Face {
    Mood mood{};
    float amount = 1.f; // 0 a 1.
    Gaze gaze{};
    glm::vec3 surface{1.f}; // Luz que atravessa a pele, brilho dos olhos e luz no cabelo, de 0 a 2.
    float life = 1.f;       // Gestos pequenos, ênfase da fala e respiração, de 0 a 2.
};
// Canais de forma do rosto, na ordem de MORPH_CHANNELS em actors.py. Numa criatura, são as formas da malha dela.
enum class Shape { Talk, Blink, Pain, Fear, Anger, Joy, Round, LookUp, LookDown, Shut, Wide, Brow, Count };
using Expression = std::array<float, size_t(Shape::Count)>; // 0 a 1.
// O andar, a direção e o giro saem do deslocamento de `feet` e `yaw` entre os quadros.
// Primeira pessoa com modelo de vista: os braços e a arma presos à câmera, no lugar do corpo para quem joga.
// O que as mãos da vista fazem: a arma, os braços vazios, o socorro ou a carga.
enum class ViewPose : uint8_t { Gun, Empty, Rescue, Carry };
struct Sights {
    glm::vec3 eye{}, forward{0, 0, 1}; // A câmera desenhada, no mundo.
    float fov = 1;                     // Campo vertical dela, em radianos.
    float aim{};                       // 0 no quadril, 1 na mira.
    float lower{};                     // 0 em uso, 1 fora do quadro; a pose e os aparelhos só trocam lá.
    ViewPose pose{};
    std::string_view held, light;      // Aparelho e lanterna nas mãos vazias, pelo id de gear.inc; vazios: nada.
    float time{};                      // Segundos, para a respiração.
    float stridePhase{}, moveWeight{}, runWeight{}; // Passada por distância, mistura com o repouso e parcela de corrida.
    glm::vec2 bob{};                    // Balanço do passo sem clipe, em metros da câmera.
    glm::vec2 lag{};                    // Atraso do giro, em metros da câmera.
};
struct BanePose {
    glm::vec3 feet{};
    float yaw{}; // 0 aponta para +Z; giro em torno de +Y.
    // Radianos, positivo para cima (convenção nativa equivalente a view.forward, não o pitch
    // positivo-para-baixo do Unity). O chamador deve fornecer o pitch já positivo-para-cima;
    // aplicado ao Spine após a pose só com aimTime > 0 e escalado por clamp01(aimTime / .55 s).
    float pitch{};
    // Segundos no estado de mira do chamador, no mesmo sentido de VennPlayer.aimTime; > 0 mantém
    // a camada superior em Raise quando não há gesto explícito e habilita o pitch do tronco.
    float aimTime{};
    bool visible{}, crouched{}, aiming{};
    float hurt{}; // 0 a 1; ferido, manca.
    glm::vec2 lean{}; // Tronco fora do prumo: para a direita e para a frente, em radianos.
    // Raise..Reload4 sobrepõem o gesto, no instante `seconds`, ao tronco.
    BaneMotion action{};
    float seconds{};
    // Camada de apoio mascarada só em ShoulderR, com peso suavizado.
    bool carrying{};
    // Para onde vai cada mão, no mundo; peso zero deixa a pose como está.
    HandTargets hands{};
    bool armed = true; // Falso com as mãos ocupadas: a arma sai de cena.
    // Só precisam durar a chamada de animate.
    std::span<const Mark> marks;
    // Corpo jogado, pelo id do modelo; vazio é o jogável do pacote.
    std::string_view model;
    bool first{};          // Vista dos olhos dele: a cabeça não aparece para a câmera.
    glm::vec3 eye{};       // Os olhos, no mundo, com `first`.
    std::string_view held; // Aparelho na mão dele; vazio: nada.
    std::string_view light; // Lanterna na mão dele; vazia: nada.
    std::string_view state; // Estado livre do movimento; vazio: automático.
    animation::Playback controller{};
    std::optional<glm::vec2> wishVelocity; // m/s desejada no mundo XZ; vazio usa fallback reativo.
    std::optional<Sights> sights;          // Com modelo de vista no pacote; o corpo só aparece em sombras e reflexos.
    // Sentado num veículo: o quadril vai a `seat`, o corpo se volta com `facing` e os pés vão a `feet`, no mundo.
    struct Ride {
        glm::vec3 seat{};
        glm::quat facing{1.f,0.f,0.f,0.f};
        std::array<glm::vec3,2> feet{};
        float amount{}; // 0 em pé, 1 sentado.
    };
    std::optional<Ride> ride;
};

// Pega de um aparelho na mão: a palma e os dedos da mão, no referencial do aparelho. `close` negativo: não há.
struct Clasp { glm::vec3 grip{}, palm{}, fingers{}; float close{-1.f}; };
// Um aparelho jogável: a junta dele, a mão que o leva, a pega principal e a da outra mão.
struct HeldInfo {
    glm::vec3 at{};
    bool left{};
    Clasp main, other;
    float ahead{}; // Até a ponta da frente, em +Z a partir da pega.
};

struct CharacterInfo {
    std::string id, name;
    float height = 1.7f, radius = 0.25f;
};
// Assento de quem fica sentado: onde o quadril pousa e o rumo das pernas, em radianos.
struct Perch { glm::vec3 at; float yaw; };
struct PlacedActor {
    std::string id, modelId; // O objeto na planta e o personagem que ele mostra.
    glm::vec3 feet{};
    float yaw = 0.f; // radianos; 0 aponta para +Z.
    bool walking{};  // Só para criaturas: as pessoas andam pelo deslocamento de `feet`.
    float talk = 0.f;
    ResidentMotion motion = ResidentMotion::Auto; // Pose escolhida; Auto anda, fala ou fica parado.
    float seconds = -1.f; // Tempo desde o início da pose escolhida; negativo: ele já está nela.
    Posture posture = Posture::Normal;
    Face face;
    std::span<const Mark> marks;
    glm::vec3 push{}; // Golpe que o derruba na pose Caindo, em N·s no mundo.
    Utterance mouth;  // Boca de quem fala, neste instante, pela gravação.
    Gesture gesture{}; // Gesto de mão; Automático escolhe pelo humor e pela fala.
    std::optional<Grip> reach; // Ponto que a mão pega agora, como a maçaneta de uma porta.
    float scale = 1.f; // Altura relativa ao modelo.
    uint8_t cloth = 0; // Cor da roupa: 1 a 15, da paleta de room.frag.slang; zero deixa a do modelo.
    bool crowd = false; // Figurante: de longe pode usar o corpo mais barato.
    std::optional<Perch> seat; // Móvel de assento perto do ponto; vazio: o chão diante dele.
    std::string state; // Estado de movimento pedido; vazio usa o automático.
    std::optional<glm::vec2> wishVelocity; // m/s desejada no mundo XZ; vazio usa fallback reativo.
    bool concealed{}; // Camada oculta: o corpo existe para o jogo e não é desenhado.
    animation::Playback controller; // Máquina de estados de animação; vale até o próximo passo dela.
    std::string_view held; // Aparelho do elenco preso à mão dele; vazio: nada. Só precisa durar a chamada de animate.
    std::optional<glm::vec3> attention; // Ponto percebido local ao mundo deste quadro; só usado com Gaze::Perceived.
};
// Quem percorre em torno de `center` o circuito que mostra um perfil de movimento: parado, andar, curva, correr,
// recuar, lateral e virar. Só depende do tempo, em segundos, e recomeça a cada volta.
PlacedActor rehearse(std::string id, std::string modelId, glm::vec3 center, Posture, float seconds,
                     std::string state = {});
// Uma criatura neste quadro. Os textos só precisam durar a chamada.
struct CreaturePose {
    std::string_view id, species;       // O exemplar e o modelo dele; espécie sem modelo não aparece.
    glm::vec3 feet{};                   // Onde o corpo se apoia: piso, parede ou teto.
    glm::quat orientation{1, 0, 0, 0};  // Leva +Z à frente do corpo e +Y para fora do apoio.
    std::string_view action;            // Chave de `movimento.clipes`; vazia, anda ou fica parada pela velocidade.
    float seconds = -1.f;               // Tempo desde o início da ação; negativo: o clipe corre sozinho.
    float speed{};                      // Metros por segundo; conduz a passada.
    float hurt{};                       // 0 a 1.
    bool alive = true, visible = true;
    std::span<const std::string_view> lost; // Ids das partes que não estão no corpo.
    std::span<const Mark> marks;
    std::string_view piece;             // Só esta parte, arrancada: aparece onde a queda de `id` a pôs.
};
// Aparelho posto na cena: um modelo de mão do elenco, com a origem e o giro dele no mundo.
struct PropPose {
    std::string_view model;
    glm::vec3 at{};
    glm::quat turn{1, 0, 0, 0};
};
// Uma caixa de uma parte da espécie em repouso, com os pés na origem, a frente em +Z e +Y para fora do apoio.
struct PartBounds {
    std::string_view id; // Dura até o próximo animate.
    glm::vec3 low, high;
};
struct MotionBody {
    std::string_view id, name; // Duram enquanto Actors durar.
    bool player{};             // Atua por BanePose; os demais, por PlacedActor.
};
struct MotionDebug {
    glm::vec3 feet{};
    float yaw{};
    uint32_t clip = ~0u, frame{};
    std::string_view style; // id do estilo da base; vazio se fora de Roam
    bool mirrored{}, jumped{};
    uint8_t gait{}, gaits{};
    float rate = 1.f, stretch = 1.f, cost{}, poseCost{};
    std::array<float, 5> costs{}; // feet, steps, hips, path, facing
    std::array<glm::vec2, 3> queryPath{}, matchedPath{};     // espaço da raiz (+X esquerda, +Z frente)
    std::array<glm::vec2, 3> queryFacing{}, matchedFacing{}; // (sin, cos)
    std::array<bool, 2> footHeld{}, footStepping{};
    float sink{}, footing{};
    bool poseEvaluated = true, footIk{};
    std::array<float, 2> footContact{};
};
struct ResidentPoseStats { size_t evaluated{}, reused{}, ik{}, workers{}, bodies{}, controlled{}, omitted{}; };
// Altura do piso visível sob um ponto dado na altura dos pés.
using Ground = std::function<float(glm::vec3)>;
// Constantes de deform.comp.slang para um corpo.
struct Deformation {
    uint32_t source, count; // Vértices em repouso, em readMeshes().
    uint32_t target;        // Primeiro vértice na saída do quadro.
    uint32_t palette;       // Primeira junta em palette().
    glm::vec3 origin;
    float collapse;         // Altura relativa, aplicada antes das juntas.
    glm::vec3 gaze;         // Quanto a íris anda sobre o olho, em metros no mundo.
    uint32_t morphs;        // Onde as expressões começam em readMeshes(), em palavras de 32 bits.
    Expression expression;
    glm::vec3 sway;         // Quanto a ponta solta do cabelo se afasta do repouso, em metros no mundo.
    uint32_t surface;       // Face::surface, um byte cada, com 2 valendo 255; no último byte, quantas marcas.
};
static_assert(sizeof(Deformation) == 112);
struct ActorBody {
    Deformation deformation;
    std::array<uint32_t, 3> bands; // Índices opacos, de recorte e de recorte sem sombra.
    Bounds bounds{};               // Contém o corpo em qualquer mistura das juntas.
    const void* id{};              // Quem é, para achar o mesmo corpo no quadro anterior.
    std::array<uint32_t, 3> unseen{}; // Índices no fim de cada faixa que a câmera do próprio corpo não vê.
    bool own{};                       // Só essa câmera vê: sem sombra, espelho, sonda nem raios.
};
// Nome em português da pose para o movimento; vazio quando não existe.
std::optional<ResidentMotion> residentMotion(std::string_view name);
std::optional<Mood> moodNamed(std::string_view name); // Pelos nomes de moods.inc.
Face faceOf(const nlohmann::json& npc);               // Campos mood, mood_amount, gaze, skin, eyes, hair e life de um NPC.

// Guarda o catálogo do elenco e só lê do disco os modelos que a cena pede: quem animate recebe e quem stage anunciou.
// Quem deixa de ser usado continua carregado enquanto couber nos orçamentos, do mais recente ao mais antigo.
class Actors {
public:
    // Quem está em cena nunca sai por causa deles; o limite dele são as 128 camadas de textura.
    static constexpr size_t ramBudget = size_t(512) << 20;  // Malhas, clipes e esqueletos.
    static constexpr size_t vramBudget = size_t(384) << 20; // Malhas em repouso e texturas.

    // `package`: o índice em JSON, com os blocos em elenco/ ao lado dele, ou um VACT com tudo dentro.
    // `species`: pacotes de uma espécie cada; id repetido substitui o modelo anterior.
    explicit Actors(const std::filesystem::path& package, std::span<const std::filesystem::path> species = {});
    ~Actors();
    // Registra a espécie ao entrar na área que a usa. Não move os corpos já em cena.
    void includeSpecies(const std::filesystem::path& package);
    // Recarrega o pacote do elenco preservando espécies, solo, quedas, perfil de movimento e o movimento de quem está
    // em cena. O modelo que não mudou não é lido de novo. Se o pacote não serve, lança e nada muda.
    void reload(const std::filesystem::path& package);
    // Modelos que podem aparecer daqui em diante, no lugar dos anunciados antes: entram já no próximo quadro, antes de
    // alguém os ver. Id desconhecido é ignorado.
    void stage(std::span<const std::string_view> models);
    // Os personagens que a rua pode usar junto com o que foi anunciado, sem passar dos orçamentos; também ficam
    // anunciados. Vale até a próxima chamada.
    std::span<const CharacterInfo> crowd();
    // Por que algum modelo pedido ficou fora de cena desde a última chamada; vazio, nenhum.
    [[nodiscard]] std::string takeTrouble();
    [[nodiscard]] CastUsage usage() const;

    void setGround(Ground); // Sem ela, cada corpo pisa num plano na altura dos próprios pés.
    // Perfis de movimento por cima dos do pacote, chave a chave e campo a campo, já no próximo quadro; vazio, volta a
    // eles. Tabela inválida lança motion::ProfilesError, com o motivo em português, e nada muda.
    void setMotion(const nlohmann::json& profiles);
    // Corpos caídos: enquanto `falls` tiver o id de alguém, é a pose dela que aparece. Precisa durar; nulo desliga.
    void setFalls(const ragdoll::Falls* falls);
    void translate(glm::vec3 d);
    void replaceFalls(const ragdoll::Falls& owner, const ragdoll::Falls* next) noexcept;
    // O que derruba um corpo: o esqueleto dele como apareceu no último quadro; vazio se não estava em cena.
    // `id` é o do objeto na planta ou da criatura; no elenco da ocorrência, o do modelo.
    [[nodiscard]] std::optional<ragdoll::Figure> figure(std::string_view id) const;
    // Morte que ainda não acabou nem começou: o clipe `morte` do corpo visto não chegou ao fim. Sem esse clipe, ou
    // com o corpo fora de vista, falso.
    [[nodiscard]] bool dying(std::string_view id) const;
    // Um modelo de pé, parado, com os pés em `feet` e a frente em `orientation`; sem quadro desenhado. Vazio sem juntas.
    [[nodiscard]] std::optional<ragdoll::Figure> figure(std::string_view model, glm::vec3 feet,
                                                        glm::quat orientation,
                                                        std::span<const std::string_view> detached = {}) const;
    // Deixa em `figure` só a parte `piece`, sem o que ela já tinha perdido antes de sair. Falso, e nada muda, se a malha
    // dela não tem corte ou se ela já não estava no corpo.
    [[nodiscard]] bool detach(ragdoll::Figure& figure, std::string_view piece, std::span<const std::string_view> lost) const;
    [[nodiscard]] const ragdoll::Rig* rig(std::string_view model) const; // Nulo em quem não tem juntas.
    [[nodiscard]] std::span<const motion::Style> motionStyles() const;
    // Quem pode andar pela base: os personagens, o jogador e as criaturas com corpo de gente.
    [[nodiscard]] std::vector<MotionBody> motionBodies() const;
    // Perfil inteiro de `instance`, um objeto na planta, ou só o do modelo, como ficaria com setMotion(profiles): o que
    // falta na instância vem do modelo, e o que falta neles, do padrão. Não aplica nada.
    [[nodiscard]] nlohmann::json motionProfile(std::string_view instance, std::string_view model,
                                               const nlohmann::json& profiles) const;
    // Telemetria do movimento no último quadro: `id` vazio é o jogador; senão, o ator posicionado ou residente em cena.
    // Com `placedOnly`, não há fallback para modelo nem jogador.
    [[nodiscard]] std::optional<MotionDebug> motionDebug(std::string_view id, bool placedOnly = false) const;
    void setResidentPosePolicy(bool reduce, bool parallel);
    [[nodiscard]] ResidentPoseStats residentPoseStats() const;
    // Atua o jogador, o elenco da ocorrência, se houver, os personagens postos na planta e as criaturas.
    void animate(glm::vec3 viewer, float dt, const BanePose&, std::span<const PlacedActor>, const GameState* cast = nullptr,
                 std::span<const CreaturePose> creatures = {});
    void setProps(std::span<const PropPose>); // Os que aparecem daqui em diante; a lista precisa durar até a próxima.
    float duration(BaneMotion) const; // segundos do clipe; zero sem personagem jogável no elenco
    float weaponDuration(BaneMotion, bool firstPerson) const; // Sem clipe da vista, usa o do corpo.

    [[nodiscard]] std::span<const CharacterInfo> characters() const;
    [[nodiscard]] const CharacterInfo* findCharacter(std::string_view id) const;
    // Se o pacote traz o modelo de vista de `id`, para jogá-lo em primeira pessoa.
    [[nodiscard]] bool hasView(std::string_view id) const;
    // O personagem de sempre: o jogador do pacote de elenco ou, sem ele, o primeiro personagem.
    [[nodiscard]] Playable usual() const;
    // Se o modelo tem a pose `motion`; andar, mancar e a pose automática sempre têm, modelo desconhecido também.
    [[nodiscard]] bool hasPose(std::string_view model, ResidentMotion motion) const;
    // Meio dos olhos, no mundo, de quem está em cena e de pé: pelo id do objeto na planta ou, no elenco da
    // ocorrência, pelo do personagem.
    [[nodiscard]] std::optional<glm::vec3> eyes(std::string_view id) const;
    // Palma (ou ponta dos dedos, conforme o alvo) de cada mão, no mundo, no último quadro; id vazio é o jogador.
    [[nodiscard]] std::optional<std::array<glm::vec3, 2>> palms(std::string_view id) const;
    // O aparelho de `id` (pego do pacote como KindHeld); nulo se o id não é de um aparelho.
    [[nodiscard]] const HeldInfo* held(std::string_view id) const;
    // Partes com malha, contendo o que as expressões do rosto ou do corpo movem; vazio sem modelo.
    [[nodiscard]] std::vector<PartBounds> partBounds(std::string_view species) const;

    // O que está na GPU. Muda só em animate, junto com residency(): zero, ainda nada.
    [[nodiscard]] uint64_t residency() const;
    [[nodiscard]] size_t meshBytes() const;
    void readMeshes(std::span<std::byte> out) const; // Tudo em repouso, como a GPU lê; `out` com meshBytes().
    [[nodiscard]] const std::byte* vertices(uint32_t source) const; // Os de Deformation::source em diante.
    [[nodiscard]] std::span<const ActorBody> bodies() const; // Um por personagem à vista.
    [[nodiscard]] std::span<const glm::mat3x4> palette() const; // Linhas da transformação de cada junta; antes das de um corpo, as marcas dele.
    [[nodiscard]] std::span<const uint32_t> indices() const;
    [[nodiscard]] uint64_t indexRevision() const; // Muda junto com indices(); nunca zero com corpos.
    // Camadas de textura em BC7 com mipmaps, a cor e depois a normal, lidas do disco só para subir.
    static constexpr uint32_t textureSide = 1024;
    [[nodiscard]] static size_t layerBytes();        // Das duas.
    [[nodiscard]] uint32_t textureLayers() const;    // Uma além da última em uso.
    [[nodiscard]] std::vector<uint32_t> freshLayers(uint64_t since) const; // As que mudaram depois desse residency().
    void readLayer(uint32_t layer, std::span<std::byte> out) const;        // `out` com layerBytes().
    [[nodiscard]] uint32_t maxVertices() const;
    [[nodiscard]] uint32_t maxIndices() const;

private:
    struct Data;
    std::unique_ptr<Data> data;
};
}
