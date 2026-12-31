#pragma once

#include <glm/glm.hpp>
#include <nlohmann/json_fwd.hpp>
#include <cstddef>
#include <optional>
#include <string>

namespace venn {
struct Room;

struct alignas(16) FinishMaterial {
    // W: zero preserva a fonte original; + (nativa + 1); - (Unity + 1).
    glm::vec4 tint{0.f};
    glm::vec4 params{0.f};
};

struct alignas(16) FinishDecal {
    glm::vec4 position{0.f};
    glm::vec4 normal{0.f};
    glm::vec4 color{0.f};
};

struct alignas(16) FinishData {
    // Contagens de materiais e decalques; ajustes do abajur; ajuste exterior.
    // No abajur, bit 0 usa a escala de potência e bit 1 indica posição explícita; os bits acima dizem, no quadro,
    // de qual decalque em diante são poças de sangue. Só elas aparecem no solo do terreno.
    glm::ivec4 flags{0};
    FinishMaterial materials[80]{};
    FinishDecal decals[16]{};  // Finishes::decalLimit do acabamento; o resto, de View::pools.
    glm::vec4 exterior{0.f};
    glm::vec4 lamp{0.f};
    glm::vec4 haze{1.f};           // Tom da neblina, sem brilho; W multiplica o véu de distância.
    glm::vec4 dusk{1,1,1,0};       // Tom do céu visível ao entardecer, sem brilho.
    glm::vec4 air{12.f,0,0,0};     // Início da neblina (m), contraste exterior, umidade mínima, halo das altas luzes.
};

static_assert(sizeof(FinishMaterial) == 32 && offsetof(FinishMaterial,tint) == 0 &&
              offsetof(FinishMaterial,params) == 16);
static_assert(sizeof(FinishDecal) == 48 && offsetof(FinishDecal,position) == 0 &&
              offsetof(FinishDecal,normal) == 16 && offsetof(FinishDecal,color) == 32);
static_assert(alignof(FinishData) == 16 && sizeof(FinishData) == 3424);
static_assert(offsetof(FinishData,flags) == 0 && offsetof(FinishData,materials) == 16 &&
              offsetof(FinishData,decals) == 2576 && offsetof(FinishData,exterior) == 3344 &&
              offsetof(FinishData,lamp) == 3360 && offsetof(FinishData,haze) == 3376);

struct Distances {
    float facade = 36.f; // m até onde aparece o detalhe das fachadas de cenário
    float detail = 1.f;  // px de desvio aceitos na silhueta de um modelo simplificado
    float shadow() const { return detail*.5f; } // px do mapa de sombra
};

// Cor das luzes sem cor própria; repetida em daylight.slang.
constexpr glm::vec3 tungsten{1.f,.58f,.28f};
// Manchas do editor: sujeira, água e sangue.
enum class Stain { Dirt, Water, Blood };

class Finishes {
public:
    // Acabamentos da janela corrente; `true` quando muda o draft. Decalques são índices de `decals`.
    static constexpr std::size_t decalLimit = 8;
    static bool editable(const nlohmann::json& layers, int layer);
    // Nome de uma camada que serve de textura; nulo se não serve.
    static const std::string* source(const nlohmann::json& layers, int index);
    static bool material(nlohmann::json& draft, const nlohmann::json& layers, const std::string& root, int layer);
    // Troca a textura pelo nome de uma fonte; falso se a camada não é editável, o nome é desconhecido ou já é o atual.
    static bool texture(nlohmann::json& draft, const nlohmann::json& layers, const std::string& root, int layer,
                        const std::string& source);
    static bool decal(nlohmann::json& draft, const std::string& root, std::size_t index);
    static std::size_t decalCount(const nlohmann::json& draft, const std::string& root);
    // Devolve o índice do novo decalque; decalLimit se a lista já está cheia.
    static std::size_t addDecal(nlohmann::json& draft, const std::string& root, glm::vec3 position, glm::vec3 normal,
                                Stain stain);
    static bool removeDecal(nlohmann::json& draft, const std::string& root, std::size_t index);
    // Sem raiz, edita a atmosfera do painel de exterior do bairro.
    static bool exterior(nlohmann::json& draft, const std::string& root);
    static bool reach(nlohmann::json& draft, const std::string& root);
    // Controles de uma luz. `settings` guarda só o que difere de `base`; `position` e `power`
    // sempre vêm de `base`, e os demais campos podem faltar nos dois.
    static bool light(nlohmann::json& settings, const nlohmann::json& base, bool shaped);
    // Escolha do material do som na largura restante. Devolve o novo valor; vazio é automático.
    static std::optional<std::string> soundMaterial(const nlohmann::json& current);
    // Copia para a sala cor, alcance, raio e cone presentes no item.
    static void lamp(Room&, std::size_t index, const nlohmann::json& item);
    // A iluminação da sala deve ter acabado de ser reconstruída por Studio::update.
    static void apply(FinishData&, Room&, const nlohmann::json& finishes,
                      const nlohmann::json& layers, const std::string& root);
    static void climate(FinishData&, Room&, const nlohmann::json& atmosphere);
    static Distances distances(const nlohmann::json& finishes, const std::string& root);
};
} // namespace venn
