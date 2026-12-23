#pragma once

#include "visibility.hpp"
#include <glm/mat3x4.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <array>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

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
// seconds é o tempo desde o início do clipe explícito; Auto ignora e Carry do Bane é camada.
struct ResidentPose { ResidentMotion motion{}; float seconds{}; };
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
    // Auto usa locomoção derivada de travel; Idle..Right amostram o corpo inteiro; Raise..Reload4
    // sobrepõem gesto mascarado no Spine (e visam com aimTime); Strike mistura corpo inteiro com
    // locomoção e desfadeia em .16 s. A camada superior não é desativada por ações de base.
    BaneMotion action{};
    float seconds{};
    // Camada de apoio mascarada só em ShoulderR, com peso suavizado; Carry equivale a ativá-la.
    bool carrying{};
    bool armed = true; // Falso com as mãos ocupadas: a arma sai de cena.
};

struct CharacterInfo {
    std::string id, name;
    float height = 1.7f, radius = 0.25f;
};
struct EditorPose {
    std::string modelId;
    glm::vec3 feet{};
    float yaw = 0.f; // radianos; 0 aponta para +Z.
    ResidentMotion motion = ResidentMotion::Auto;
    float seconds = 0.f;
    float talk = 0.f;
};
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
};
// Nome em português da pose para o movimento; vazio quando não existe.
std::optional<ResidentMotion> residentMotion(std::string_view name);

class Actors {
public:
    explicit Actors(const std::filesystem::path& package);
    ~Actors();

    void animate(const GameState&, glm::vec3 viewer, float dt, const BanePose& bane = {},
                 std::span<const ResidentPose> residents = {});
    void poseEditor(std::span<const EditorPose> poses, glm::vec3 viewer, float dt, const BanePose& bane = {});
    float duration(BaneMotion) const; // segundos do clipe; zero sem personagem jogável no elenco

    [[nodiscard]] std::span<const CharacterInfo> characters() const;
    [[nodiscard]] const CharacterInfo* findCharacter(std::string_view id) const;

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
