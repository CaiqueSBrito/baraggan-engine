#pragma once

#include "rubble.hpp"
#include <glm/vec3.hpp>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <vector>

namespace venn {

class Demolition {
public:
    static constexpr uint32_t defaultShots = 12;
    static constexpr uint32_t defaultDebrisBoxes = 1024;
    static constexpr uint32_t defaultShotReserve = 64;

    struct Impact {
        glm::vec3 point{};
        uint32_t pd = 5, centimeters = 46, creature = 0;
        bool operator==(const Impact&) const = default;
    };
    struct BodyBox {
        glm::vec3 center{}, size{};
    };
    struct Slab {
        float x0, z0, x1, z1, bottom, top;
    };
    struct Flight {
        float x0, x1, z0, z1, floor;
    };
    struct Result {
        bool changed{};
        std::vector<uint32_t> hidden;
        std::vector<uint32_t> removed;
        std::vector<BodyBox> bodies;
        std::vector<uint32_t> layers;
        std::vector<uint32_t> brokenPanes;
        std::vector<Fragment> fragments;
        std::vector<uint32_t> inert;
        std::vector<Slab> slabs;
        std::vector<Flight> flights;
        std::vector<Vertex> vertices;
        std::vector<uint32_t> indices;
        double ms{};
    };

    // Se `packagePath` não for vazio, confere tamanho e resumo SHA-512 contra o pacote.
    static Demolition load(const std::filesystem::path& structurePath,
                           const std::filesystem::path& packagePath = {});
    ~Demolition();
    Demolition(Demolition&&) noexcept;
    Demolition& operator=(Demolition&&) noexcept;

    // `shots` guarda peças para os golpes com `creature` zero que ainda podem vir: eles nunca são recusados.
    Result rebuild(std::span<const Impact> impacts, size_t applied = 0, uint32_t shots = defaultShots);

    // Leva `point` para dentro da parede ou do piso mais perto, a até `reach` metros. Falso: não há nenhum.
    bool embed(glm::vec3& point, float reach) const;

private:
    struct Impl;
    explicit Demolition(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl;
};

} // namespace venn
