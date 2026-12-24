#pragma once

#include "gpu.hpp"
#include <glm/vec2.hpp>
#include <array>

namespace venn {
// Profundidade de campo sobre o HDR, antes do brilho e do acúmulo temporal. Sem uso, não aloca nem grava nada.
class Defocus {
public:
    // Recursos de um quadro em voo, criados no primeiro uso.
    struct Target {
        Image half, blocks, spread, behind, before;
        vk::UniqueDescriptorPool pool;
        std::array<vk::DescriptorSet,5> sets{};
        void reset(); // A vista mudou de tamanho; exige GPU ociosa.
    };
    // Medidas em pixels da meia resolução.
    struct Lens {
        glm::vec2 blur; // Raio = x + y * profundidade guardada; negativo antes do foco.
        glm::vec2 texel;
        float most;     // Maior raio, até `block`.
        float front;    // 1 desfoca também antes do foco.
        float turn;     // Giro das amostras, em radianos.
    };
    static constexpr uint32_t block = 16; // repetido em defocus.frag.slang

    Defocus(const GPU& gpu, Format scene);
    void reload(const GPU& gpu); // Recompila os pipelines; os descritores ficam válidos.
    // `lit` e `depth` entram e saem legíveis; `lit` recebe o resultado. `lens.texel` é preenchido aqui.
    void record(const GPU& gpu, vk::CommandBuffer cmd, Target& target, const Image& lit, const Image& depth,
                vk::Extent2D extent, Lens lens) const;

private:
    enum Step { Reduce, Blocks, Spread, Gather, Compose, StepCount };
    void create(const GPU& gpu, Target& target, const Image& lit, const Image& depth, vk::Extent2D half) const;
    Format scene;
    vk::UniqueDescriptorSetLayout setLayout;
    vk::UniquePipelineLayout layout;
    std::array<vk::UniquePipeline,StepCount> pipelines;
    vk::UniqueSampler point, linear;
};
}
