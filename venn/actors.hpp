#pragma once

#include "../scene/vertex.hpp"
#include <cstddef>
#include <filesystem>
#include <memory>
#include <span>

namespace venn {
struct GameState;

class Actors {
public:
    explicit Actors(const std::filesystem::path& package);
    ~Actors();

    void animate(const GameState&, glm::vec3 viewer, float dt);

    [[nodiscard]] std::span<const Vertex> vertices() const;
    [[nodiscard]] std::span<const uint32_t> indices() const;
    // RGBA8 de cor/roughness de todas as camadas, seguido de normal/metalness.
    [[nodiscard]] std::span<const std::byte> textures() const;
    [[nodiscard]] uint32_t maxVertices() const;
    [[nodiscard]] uint32_t maxIndices() const;

private:
    struct Data;
    std::unique_ptr<Data> data;
};
}
