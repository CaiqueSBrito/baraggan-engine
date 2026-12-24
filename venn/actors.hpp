#pragma once

#include "visibility.hpp"
#include <glm/ext/quaternion_float.hpp>
#include <glm/mat3x4.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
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

enum class ResidentMotion {
    Auto, Idle, Walk, Carried, Clean, Die, Drink, Eat, Fall, Fear, Lie, Limp, Pain, Shock, Sit, Sleep, Stand,
    Talk, Turn, Wake
};
enum class BaneMotion {
    Auto, Idle, Walk, Run, Quiet, Retreat, Left, Right, Raise, Recoil, Pump, Reload1, Reload2, Reload3, Reload4,
    Strike, Carry
};
struct BanePose {
    glm::vec3 feet{};
    float yaw{}; // 0 aponta para +Z; giro em torno de +Y.
    // Deslocamento local efetivo desde o último passo, em metros: x para a direita, y para a frente.
    // Equivale a InverseTransformDirection(pos - before) com y zerado no Unity (VennPlayer.cs:272-290).
    glm::vec2 travel{};
    // Radianos, positivo para cima (convenção nativa equivalente a view.forward, não o pitch
    // positivo-para-baixo do Unity). O chamador deve fornecer o pitch já positivo-para-cima;
    // aplicado ao Spine após a pose só com aimTime > 0 e escalado por clamp01(aimTime / .55 s).
    float pitch{};
    // Segundos no estado de mira do chamador, no mesmo sentido de VennPlayer.aimTime; > 0 mantém
    // a camada superior em Raise quando não há gesto explícito e habilita o pitch do tronco.
    float aimTime{};
    bool visible{}, sprint{}, cautious{};
    // Raise..Reload4 sobrepõem o gesto, no instante `seconds`, ao tronco; a locomoção vem de travel.
    BaneMotion action{};
    float seconds{};
    // Camada de apoio mascarada só em ShoulderR, com peso suavizado.
    bool carrying{};
    bool armed = true; // Falso com as mãos ocupadas: a arma sai de cena.
};

struct CharacterInfo {
    std::string id, name;
    float height = 1.7f, radius = 0.25f;
};
struct PlacedActor {
    std::string id, modelId; // O objeto na planta e o personagem que ele mostra.
    glm::vec3 feet{};
    float yaw = 0.f; // radianos; 0 aponta para +Z.
    bool walking{};  // A passada acompanha o deslocamento de `feet`.
    float talk = 0.f;
    ResidentMotion motion = ResidentMotion::Auto; // Pose escolhida; Auto anda, fala ou fica parado.
    float seconds = -1.f; // Tempo desde o início da pose escolhida; negativo: ele já está nela.
};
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
};
// Caixa de uma parte da espécie em repouso, com os pés na origem, a frente em +Z e +Y para fora do apoio.
struct PartBounds {
    std::string_view id; // Dura enquanto Actors durar.
    glm::vec3 low, high;
};
// Altura do piso visível sob um ponto dado na altura dos pés.
using Ground = std::function<float(glm::vec3)>;
// Constantes de deform.comp.slang para um corpo.
struct Deformation {
    uint32_t source, count; // Vértices em repouso, em meshes().
    uint32_t target;        // Primeiro vértice na saída do quadro.
    uint32_t palette;       // Primeira junta em palette().
    glm::vec3 origin;
    float collapse;         // Altura relativa, aplicada antes das juntas.
    glm::vec3 expression;   // 0 a 1.
    uint32_t morphs;        // Onde as expressões começam em meshes(), em palavras de 32 bits.
};
static_assert(sizeof(Deformation) == 48);
struct ActorBody {
    Deformation deformation;
    std::array<uint32_t, 3> bands; // Índices opacos, de recorte e de recorte sem sombra.
    Bounds bounds{};               // Contém o corpo em qualquer mistura das juntas.
    const void* id{};              // Quem é, para achar o mesmo corpo no quadro anterior.
};
// Nome em português da pose para o movimento; vazio quando não existe.
std::optional<ResidentMotion> residentMotion(std::string_view name);

class Actors {
public:
    // `species`: pacotes de uma espécie cada; id repetido substitui o modelo anterior.
    explicit Actors(const std::filesystem::path& package, std::span<const std::filesystem::path> species = {});
    ~Actors();

    void setGround(Ground); // Sem ela, cada corpo pisa num plano na altura dos próprios pés.
    // Atua o jogador, o elenco da ocorrência, se houver, os personagens postos na planta e as criaturas.
    void animate(glm::vec3 viewer, float dt, const BanePose&, std::span<const PlacedActor>, const GameState* cast = nullptr,
                 std::span<const CreaturePose> creatures = {});
    float duration(BaneMotion) const; // segundos do clipe; zero sem personagem jogável no elenco

    [[nodiscard]] std::span<const CharacterInfo> characters() const;
    [[nodiscard]] const CharacterInfo* findCharacter(std::string_view id) const;
    // Partes com malha, contendo o que as expressões do rosto ou do corpo movem; vazio sem modelo.
    [[nodiscard]] std::vector<PartBounds> partBounds(std::string_view species) const;

    [[nodiscard]] std::span<const std::byte> meshes() const; // Tudo em repouso, como a GPU lê; não muda.
    [[nodiscard]] std::span<const ActorBody> bodies() const; // Um por personagem à vista.
    [[nodiscard]] std::span<const glm::mat3x4> palette() const; // Linhas da transformação de cada junta.
    [[nodiscard]] std::span<const uint32_t> indices() const;
    [[nodiscard]] uint64_t indexRevision() const; // Muda junto com indices(); nunca zero com corpos.
    // RGBA8 de cor/roughness de todas as camadas, seguido de normal/metalness.
    [[nodiscard]] std::span<const std::byte> textures() const;
    [[nodiscard]] uint32_t maxVertices() const;
    [[nodiscard]] uint32_t maxIndices() const;

private:
    struct Data;
    std::unique_ptr<Data> data;
};
}
