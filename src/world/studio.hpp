#pragma once

#include "housing.hpp"
#include "visibility.hpp"
#include "finishes.hpp"
#include "sectors.hpp"
#include <nlohmann/json_fwd.hpp>
#include <filesystem>
#include <span>

namespace venn {
struct Room;
class AtlasSource;
// Ar, som e lente de um cômodo, na ordem de Room::zones.
struct RoomAir {
    float fog = 1;    // Multiplica a névoa.
    float low = 0;    // Quanto dela fica junto ao piso.
    float reverb = 1; // Multiplica a reverberação.
    float blur = 1;   // Multiplica a abertura da lente em conversa e foto.
    float window = 1; // Multiplica a luz que as janelas jogam no ar.
    bool operator==(const RoomAir&) const = default;
};
// Golpe no mundo de um NPC caído: `push_force` N·s na direção `push_yaw` a partir da frente de `yaw` (radianos).
glm::vec3 pushOf(float yaw, const nlohmann::json& npc);
struct Studio {
    struct Model { uint32_t first, count; glm::vec3 low, high; };
    struct Transform { glm::vec4 positionScale, rotation; };
    struct Instance {
        std::string id;
        uint32_t model;
        Transform transform;
        Bounds bounds;
        uint8_t level = 0; // Nível de detalhe na câmera.
        bool hidden = false; // Não é desenhada: camada oculta ou escondida na vista do editor.
        bool concealed = false; // Camada oculta na cena: a vista do editor não a traz de volta.
        uint32_t card = 0;
        float cardStart = 0; // Zero mantém a malha em todos os passes.
        float core = 0; // Raio do tronco que colide, na escala do modelo. Zero: nada colide.
        Body place(glm::vec3 position, float yaw, float scale, const Model& mesh);
    };
    static constexpr size_t tileBytes = 256*256*4;
    static constexpr uint32_t materialLimit = 192; // repetido em light.slang (studioLayers) e models.py
    std::vector<Model> models;
    std::vector<MeshLevels> levels; // Um por modelo.
    std::vector<uint8_t> glazed; // Um por modelo: 1 se algum vértice tem vidro (terceiro byte de lamp > 127).
    std::vector<uint8_t> cutout; // Um por modelo: 1 se algum vértice é da família de folha recortada.
    static constexpr uint32_t leafFamily = 10; // Repetido em surface_families.slang e models.py.
    std::vector<Instance> instances;
    // Peça que se move por quadro: carro, roda, guarda-chuva, folha de porta. A rotação é um quaternion xyzw e a
    // escala, -1: é assim que wind.slang a separa das peças paradas.
    struct Piece {
        uint32_t model;
        Transform now{{0,0,0,-1},{0,0,0,1}}, before{{0,0,0,-1},{0,0,0,1}};
        Bounds bounds{};
        uint8_t level = 0;
        bool shown = false, moved = false; // `moved`: mudou desde o quadro anterior e já estava à vista nele.
    };
    std::vector<Piece> fleet; // Na ordem de City::slots.
    std::vector<std::byte> payload;
    size_t offset{}, vertexBytes{}, meshBytes{}, baseBodies{};
    uint32_t materials{};
    FinishData finish;
    Distances distances;
    ExteriorRange exterior;
    float echo = 1; // Multiplica a reverberação ao ar livre.
    std::vector<RoomAir> ambients; // Um por Room::zones; vazio até o primeiro `update`.
    // Luz das casas trazida pelo `housing` na carga; vazios: valem os volumes e os texels de casa.vig.
    glm::uvec3 grid{};
    std::vector<LightVolume> volumes;
    std::vector<VolumeField> fields;
    std::shared_ptr<AtlasSource> textures; // Bloco TXL1 do `housing` na carga; a cena o aplica ao atlas.
    bool changed = false;
    void load(Room& room, std::span<Batch> batches, Sectors& sectors, const std::filesystem::path& path);
    // Lê a grade de alturas do bloco `height_grid` do pacote; `bytes` são os vértices sem prefixo u32.
    static std::shared_ptr<HeightGrid> decodeHeightGrid(const nlohmann::json& meta, std::span<const std::byte> bytes, glm::vec2& spawn);
    void update(Room& room, std::span<Batch> batches, const nlohmann::json& data);
};
}
