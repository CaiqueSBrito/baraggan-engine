#pragma once

#include "../../scene/vertex.hpp"
#include <glm/vec4.hpp>
#include <memory>
#include <span>
#include <vector>

namespace venn {
struct Room;

// Malha que uma ruptura troca no pacote: índices escondidos e geometria nova.
struct Breach {
    std::vector<uint32_t> hidden;
    std::vector<Vertex> vertices;
    std::vector<uint32_t> indices;
};

struct Fragment {
    struct Box {
        glm::vec3 center{}, size{};
        uint32_t layer{};
    };
    std::vector<Box> boxes;
    glm::vec3 velocity{};
};

class Rubble {
public:
    static constexpr uint32_t maxFragments = 512;
    static constexpr uint32_t maxBoxes = 1024;
    static constexpr uint32_t maxVertices = maxBoxes * 24;
    static constexpr uint32_t maxIndices = maxBoxes * 36;

    // Índice na sequência de fraturas; a remoção não renumera os demais.
    struct Pose {
        uint32_t index{};
        glm::vec3 position{}, linear{}, angular{};
        glm::vec4 rotation{};
        bool active{};
    };
    struct Snapshot {
        uint32_t generated{};
        double remainder{};
        std::vector<Pose> poses;
    };

    explicit Rubble(const Room& room);
    ~Rubble();

    // O Room deve vir do bake, sem o sufixo de sync. Só preserva escombros da mesma residência.
    void replaceRoom(const Room& room);
    // Antes de advance: leva ao lugar de agora as peças que uma regra moveu ou escondeu (Room::shifted) e acorda os
    // escombros encostados nelas.
    void follow(const Room& room);
    // No F9 a planta fornece todas as formas na ordem dos impactos. O save só fornece poses.
    void collapse(std::span<const Fragment> fragments, const Snapshot* saved = nullptr);
    Snapshot snapshot() const;
    void advance(float dt);
    std::span<const Vertex> vertices() const;
    std::span<const uint32_t> indices() const;
    void sync(Room& room);
    // Após sync(staged), transfere sala e identidade dos colisores sem refazer o índice.
    void publish(Room& room, Room&& staged) noexcept;
    bool clear(glm::vec3 origin, glm::vec3 direction, float reach = 2.f);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace venn
