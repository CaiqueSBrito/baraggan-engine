#pragma once

#include <glm/glm.hpp>
#include <nlohmann/json_fwd.hpp>
#include <cstddef>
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
    // No abajur, bit 0 usa a escala de potência e bit 1 indica posição explícita.
    glm::ivec4 flags{0};
    FinishMaterial materials[64]{};
    FinishDecal decals[8]{};
    glm::vec4 exterior{0.f};
    glm::vec4 lamp{0.f};
};

static_assert(sizeof(FinishMaterial) == 32 && offsetof(FinishMaterial,tint) == 0 &&
              offsetof(FinishMaterial,params) == 16);
static_assert(sizeof(FinishDecal) == 48 && offsetof(FinishDecal,position) == 0 &&
              offsetof(FinishDecal,normal) == 16 && offsetof(FinishDecal,color) == 32);
static_assert(alignof(FinishData) == 16 && sizeof(FinishData) == 2480);
static_assert(offsetof(FinishData,flags) == 0 && offsetof(FinishData,materials) == 16 &&
              offsetof(FinishData,decals) == 2064 && offsetof(FinishData,exterior) == 2448 &&
              offsetof(FinishData,lamp) == 2464);

class Finishes {
public:
    static bool draw(nlohmann::json& draft, const nlohmann::json& entities,
                     const nlohmann::json& layers, const std::string& root);
    // A iluminação da sala deve ter acabado de ser reconstruída por Studio::update.
    static void apply(FinishData&, Room&, const nlohmann::json& finishes,
                      const nlohmann::json& layers, const std::string& root);
};
} // namespace venn
