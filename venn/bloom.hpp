#pragma once

#include "gpu.hpp"
#include <array>

namespace venn {
// Difusão HDR das altas luzes (bloom): pré-filtro com limiar e joelho suaves,
// cadeia de mips reduzida por 13-tap e recomposta por tenda com espalhamento.
// A saída fica em ShaderReadOnlyOptimal para o resolve amostrar.
class Bloom {
public:
    // Intensidade, limiar e espalhamento equivalentes ao Bloom HDRP da Unity.
    static constexpr float intensity = .14f, threshold = .65f, scatter = .55f;
    Bloom() = default;
    ~Bloom() = default;
    Bloom(const Bloom&) = delete;
    Bloom& operator=(const Bloom&) = delete;

    // Cria/reconstrói a cadeia para o tamanho da vista; pipelines e layout ficam prontos.
    void resize(const GPU& gpu, vk::Extent2D extent);
    // Recompila só os pipelines (recarga de shaders em desenvolvimento); descritores ficam válidos.
    void reload(const GPU& gpu);
    // Layout inicial da cadeia recém-criada: o descritor do resolve exige
    // ShaderReadOnly mesmo com o efeito desligado.
    void prepare(vk::CommandBuffer cmd);
    // Pré-filtro, downsampling e upsampling do quadro; uniformes trazem exposição e limiar.
    // A vista de entrada (lit) já deve estar em ShaderReadOnlyOptimal.
    void record(vk::CommandBuffer cmd, vk::ImageView input, vk::Extent2D extent,
                vk::Buffer uniforms, vk::Buffer exposure);
    const Image& output() const;
    vk::ImageView view() const { return levels ? *output().view : vk::ImageView{}; }
    vk::Extent2D size() const { return levels ? sizes[0] : vk::Extent2D{}; }

private:
    static constexpr uint32_t maxLevels = 7;
    static constexpr uint32_t maxSets = 2 * maxLevels - 1;

    void createPipelines(const GPU& gpu);
    void compilePipelines(const GPU& gpu);
    void updateDescriptors(vk::ImageView input, vk::Buffer uniforms, vk::Buffer exposure) const;

    const GPU* gpu = nullptr;
    vk::UniqueDescriptorSetLayout setLayout;
    vk::UniquePipelineLayout pipelineLayout;
    std::unique_ptr<vk::UniquePipeline[]> pipelines;
    vk::UniqueSampler sampler;
    vk::UniqueDescriptorPool pool;
    std::array<vk::DescriptorSet, maxSets> sets{};
    std::array<Image, maxLevels> down{}, up{};
    std::array<vk::Extent2D, maxLevels> sizes{};
    uint32_t levels = 0;
    bool fresh = false;
    mutable VkImageView cachedInput = VK_NULL_HANDLE;
    mutable VkBuffer cachedUniforms = VK_NULL_HANDLE;
    mutable VkBuffer cachedExposure = VK_NULL_HANDLE;
};
}
