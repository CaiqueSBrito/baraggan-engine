#pragma once

#include "room_geometry.hpp"
#include <array>

namespace venn {
// VOL1: o lugar de uma casa no atlas de luz.
struct LightVolume {
    glm::vec2 origin;
    uint32_t at, width, depth;
};
constexpr size_t volumeLimit = 64;
// Texels RGBA8 novos de um volume: width × altura da grade × depth × 24 fatias; x corre mais rápido.
struct VolumeField {
    uint32_t volume;
    std::vector<std::byte> texels;
};
// Foto completa das tabelas das casas depois de uma mudança, em coordenadas do pacote: troca as de casa.vig.
// Sons, pisos, vidros e entidades vêm dos metadados do Studio, que precisam concordar com ela.
struct Housing {
    int doors = 0;
    std::vector<Body> bodies;       // Todos os das casas, na ordem do VG10 (as folhas primeiro), sem o exterior.
    std::vector<uint8_t> latchLeft; // Por porta.
    std::vector<uint8_t> motion;    // Slot de vértice por porta, depois os dos dois objetos interativos.
    std::vector<Zone> zones;
    std::vector<NavSlab> slabs;
    std::vector<StairFlight> flights;
    glm::vec4 stairs{};             // Zero: sem lance inicial.
    std::optional<std::array<glm::vec3,3>> clues; // Vazio: sem casa primária.
    std::vector<HousePiece> pieces; // Uma por caixa estrutural, para a fratura.
    glm::uvec3 grid{};
    std::vector<LightVolume> volumes;
    std::vector<VolumeField> fields; // Só os volumes que mudaram.
    int tail = -1; // Corpos do bairro em casa.vig, para o primeiro delta sem `exterior`.
};
} // namespace venn
