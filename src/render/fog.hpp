#pragma once

#include "../world/room_geometry.hpp"
#include "gpu.hpp"
#include "../world/studio.hpp"
#include <span>
#include <vector>

namespace venn {
struct Uniforms;

// Névoa de cada ponto da planta em volta da vista, uma camada por pavimento. RGBA8: névoa*50, quanto dela
// é baixa, zero fora de cômodo e (1 + luz das janelas)/5 dentro, e aberto para o pavimento de cima.
struct RoomFog {
    static constexpr int side = 192, storeys = 5; // repetidos em fog.comp.slang
    static constexpr float cell = .25f, storey = 3;
    static constexpr size_t bytes = size_t(side)*side*storeys*4;
    glm::vec2 origin{};
    std::vector<std::array<uint8_t,4>> texels;
};
// `motion` traz a pose atual das folhas, como em View::motion. O ar passa de um cômodo a outro só
// pelas passagens abertas; sem `ambients` diferentes do padrão, portas e móveis não importam.
void mapFog(const RoomGeometry& room, std::span<const RoomAir> ambients, std::span<const glm::vec4> motion,
            glm::vec2 center, RoomFog& out);

// Luz espalhada no ar: um passe de computação por quadro, lido pela iluminação e pela poeira.
class Fog {
public:
    static constexpr uint32_t slices = 64, column = 8; // repetidos em fog.slang
    // Recursos de um quadro em voo; `light` também é o histórico do quadro seguinte.
    struct Target {
        Image light{MemoryKind::Lighting}, air{MemoryKind::Lighting}, opaque, rooms{MemoryKind::Lighting};
        Buffer texels{MemoryKind::Upload};
        vk::UniqueDescriptorPool pool;
        vk::DescriptorSet set;
        vk::Extent2D grid{};
        glm::mat4 viewProjection{};
        glm::vec3 from{}, toward{}; // Lanterna.
        uint32_t written = UINT32_MAX, map = 0;
        bool fresh = false;
    };

    // `scene` é o conjunto 0 de todos os passes da cena.
    Fog(const GPU& gpu, vk::DescriptorSetLayout scene);
    void reload(const GPU& gpu); // Recompila o pipeline; os descritores ficam válidos.
    void resize(const GPU& gpu, Target& target, vk::Extent2D extent) const;
    void describe(const GPU& gpu, const Target& target, const Target& history) const;
    // Layouts iniciais: os descritores exigem imagens legíveis mesmo com a atmosfera desligada.
    void prepare(vk::CommandBuffer cmd, Target& target) const;
    // Guarda a profundidade sem os vidros. Entra e sai com `depth` como anexo de profundidade.
    void keepOpaque(vk::CommandBuffer cmd, const Image& depth, const Target& target, vk::Extent2D extent) const;
    // Refaz o mapa dos cômodos se algo que o afeta mudou. O feed tem o seu, em volta da câmera dele.
    void survey(const RoomGeometry& room, std::span<const RoomAir> ambients, std::span<const glm::vec4> motion,
                glm::vec3 eye, bool feed);
    // `previous` nulo: sem histórico, com amostras fixas. `glass`: keepOpaque valeu neste quadro.
    void record(vk::CommandBuffer cmd, vk::DescriptorSet scene, const Uniforms& data, Target& target,
                const Target* previous, uint32_t serial, bool glass, bool feed);

private:
    struct Survey {
        RoomFog map, next;
        uint32_t version = 0; // Zero: ainda não montado.
        glm::vec2 center{};
        std::vector<Zone> zones;
        std::vector<RoomAir> ambients;
        std::vector<Body> bodies;
        std::vector<uint8_t> removed;
        std::vector<NavSlab> slabs;
        std::vector<glm::vec4> motion;
    };
    std::array<Survey,2> surveys; // Vista principal e feed.
    vk::UniqueDescriptorSetLayout sets;
    vk::UniquePipelineLayout layout;
    vk::UniquePipeline pipeline;
    vk::UniqueSampler sampler;
};
}
