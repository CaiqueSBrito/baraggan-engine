#pragma once

#include <glm/vec3.hpp>
#include <cstdint>
#include <vector>
#include <string>

namespace venn {
// Som que sai de um ponto da cena; `clip` é um efeito do pacote de áudio e `pause`, o silêncio médio em
// segundos entre duas vezes. Com 0 ele é contínuo.
struct SoundSource {
    std::string clip;
    glm::vec3 position;
    float volume, range, pause = 0;
};
struct RoomSound {
    std::vector<uint8_t> layerSounds;    // SoundMaterialId de cada camada do atlas.
    std::vector<uint8_t> soundMaterials; // SoundMaterialId por corpo; os que faltam são alvenaria.
    std::vector<uint8_t> floorMaterials; // SoundMaterialId do piso, um por cômodo.
    static constexpr size_t maxSounds = 32;
    std::vector<SoundSource> sounds;
};
} // namespace venn
