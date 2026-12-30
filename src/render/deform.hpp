#pragma once
#include "mesh.hpp"
#include <glm/vec3.hpp>
#include <memory>

namespace venn {
class Actors;

// Deforma os corpos à vista na GPU. As malhas em repouso sobem quando o elenco em cena muda; por quadro seguem
// só as juntas, e a saída serve a todos os passes como vértices comuns.
class Deform {
public:
    // Recursos de um quadro em voo, criados no primeiro uso.
    struct Target {
        struct Body { const void* id; uint32_t source, count, target; };
        std::vector<Body> bodies; // Na ordem de mesh.parts.
        WorldMesh mesh{MemoryKind::CharacterGeometry};
        Buffer posed{MemoryKind::CharacterGeometry};
        std::unique_ptr<Buffer> palette;
        size_t joints{};
        uint64_t revision{};
        vk::UniqueDescriptorPool pool;
        vk::DescriptorSet set;
    };

    // Camadas de cor e normal do elenco; nulas enquanto nenhum modelo com textura entrou em cena.
    std::unique_ptr<Image> color, normal;

    explicit Deform(const GPU& gpu);
    [[nodiscard]] bool current(const Actors& actors) const;
    // Sobe as malhas em cena e as camadas novas. Com a GPU parada; muda os descritores e invalida todo Target.
    void sync(const GPU& gpu, const Actors& actors);
    void reload(const GPU& gpu); // Recompila o pipeline; os descritores ficam válidos.
    // O quadro anterior deste alvo já terminou na GPU.
    void record(const GPU& gpu, vk::CommandBuffer cmd, const Actors& actors, Target& target, glm::vec3 base) const;

private:
    std::unique_ptr<Buffer> rest;
    uint64_t seen{}; // Actors::residency() do que está na GPU.
    uint32_t room{}; // Camadas que as imagens têm.
    vk::UniqueDescriptorSetLayout setLayout;
    vk::UniquePipelineLayout layout;
    vk::UniquePipeline pipeline;
};
}
