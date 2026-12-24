#pragma once

#include "exploration.hpp"
#include "visibility.hpp"
#include "finishes.hpp"
#include "sectors.hpp"
#include <nlohmann/json_fwd.hpp>
#include <filesystem>
#include <span>

namespace venn {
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
    std::vector<Instance> instances;
    std::vector<std::byte> payload;
    size_t offset{}, vertexBytes{}, meshBytes{}, baseBodies{};
    uint32_t materials{};
    FinishData finish;
    Distances distances;
    ExteriorRange exterior;
    bool changed = false;
    void load(Room& room, std::span<Batch> batches, const std::filesystem::path& path);
    void update(Room& room, std::span<Batch> batches, const nlohmann::json& data);
};
}
