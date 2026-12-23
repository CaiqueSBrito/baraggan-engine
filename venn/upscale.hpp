#pragma once

#include "gpu.hpp"
#include "renderer.hpp"
#include <string>

namespace venn {
// Reconstrução opcional por DLSS. Sem o SDK na compilação ou sem GPU compatível a classe
// existe, mas só informa o motivo; o caminho com TAA não depende dela.
class Upscaler {
public:
    struct Input {
        const Image& image;
        Format format;
        vk::Extent2D size;
    };
    struct Quadro {
        Input color, depth, motion, output;
        glm::vec2 jitter;
        bool reset;
        float milliseconds;
    };
    explicit Upscaler(const GPU& gpu);
    ~Upscaler();
    Upscaler(const Upscaler&) = delete;
    // Vazio quando o DLSS pode ser usado nesta máquina.
    const std::string& unavailable() const { return reason; }
    // Tamanho em que a cena deve ser desenhada; {0,0} quando o modo não pode ser usado.
    // A primeira chamada inicia o NGX.
    vk::Extent2D inner(Upscale mode, vk::Extent2D output);
    void release(); // Exige GPU ociosa.
    // Cria o recurso no primeiro uso, dentro do próprio comando. Falso guarda o motivo.
    bool evaluate(vk::CommandBuffer cmd, const Quadro& quadro);
private:
    bool fail(const char* step, int result);
    const GPU& gpu;
    std::string reason;
    void* parameters{};
    void* feature{};
    int quality{};
    bool started{};
};
}
