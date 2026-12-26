#pragma once

#include "exploration.hpp"
#include "visibility.hpp"
#include "finishes.hpp"
#include "sectors.hpp"
#include <nlohmann/json_fwd.hpp>
#include <filesystem>
#include <span>

namespace venn {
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
        bool hidden = false; // Escondida na vista do editor; não é desenhada.
        Body place(glm::vec3 position, float yaw, float scale, const Model& mesh);
    };
    static constexpr size_t tileBytes = 256*256*4;
    std::vector<Model> models;
    std::vector<MeshLevels> levels; // Um por modelo.
    std::vector<uint8_t> glazed; // Um por modelo: 1 se algum vértice tem vidro (terceiro byte de lamp > 127).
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
    std::vector<RoomAir> ambients; // Um por Room::zones; vazio até o primeiro `update`.
    bool changed = false;
    void load(Room& room, std::span<Batch> batches, const std::filesystem::path& path);
    void update(Room& room, std::span<Batch> batches, const nlohmann::json& data);
};
}
