#pragma once
#include "mesh.hpp"
#include <memory>

namespace venn {
class Actors;

// Deforma os corpos à vista na GPU. As malhas em repouso sobem uma vez; por quadro seguem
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

    // Camadas de cor e normal do elenco; vazias se nenhum modelo tem textura.
    Image color{MemoryKind::CharacterTextures}, normal{MemoryKind::CharacterTextures};

    Deform(const GPU& gpu, const Actors& actors);
    void reload(const GPU& gpu); // Recompila o pipeline; os descritores ficam válidos.
    // O quadro anterior deste alvo já terminou na GPU.
    void record(const GPU& gpu, vk::CommandBuffer cmd, const Actors& actors, Target& target) const;

private:
    Buffer rest{MemoryKind::CharacterGeometry};
    vk::UniqueDescriptorSetLayout setLayout;
    vk::UniquePipelineLayout layout;
    vk::UniquePipeline pipeline;
};
}
