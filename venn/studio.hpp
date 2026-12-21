#pragma once

#include "exploration.hpp"
#include "visibility.hpp"
#include "finishes.hpp"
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
        Body place(glm::vec3 position, float yaw, float scale, const Model& mesh);
    };
    struct Device {
        std::string id;
        std::string kind; // "tv", "amplificador", "gravador"
        glm::vec3 position{};
        float yaw = 0.f;
        glm::vec4 rotation{0.f, 0.f, 0.f, 1.f}; // [x, y, z, w]
        glm::vec3 scale{1.f};
    };
    static constexpr size_t tileBytes = 256*256*4;
    std::vector<Model> models;
    std::vector<Instance> instances;
    std::vector<Device> devices;
    std::vector<std::byte> payload;
    size_t offset{}, vertexBytes{}, meshBytes{}, baseBodies{};
    uint32_t materials{};
    FinishData finish;
    bool changed = false;
    void load(Room& room, std::span<Batch> batches, const std::filesystem::path& path);
    void update(Room& room, std::span<Batch> batches, const nlohmann::json& data);
};
}
