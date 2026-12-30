// Amostras dos clipes externos por modelo do elenco, como o preparo as grava ao lado de elenco.vig, e o que um
// corpo recebe da máquina de estados neste quadro. Quem desenha só precisa do que está neste cabeçalho.
#pragma once

#include "state_machine.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>

namespace venn::animation {

struct ClipPoses {
    static constexpr uint32_t Stride = 7; // Por junta: translação local xyz e quaternion xyzw.
    float duration{};
    bool loop{};
    uint32_t frames{};         // Uniformes em [0, duration]; pelo menos 2.
    std::vector<float> values; // frames × juntas × Stride.

    // Os dois quadros em volta do instante e o peso do segundo; cada ponteiro começa na junta 0.
    struct Span { const float *a, *b; float amount; };
    [[nodiscard]] Span at(float seconds, size_t joints) const {
        float t = std::isfinite(seconds) ? seconds : 0.f;
        if (loop) {
            t = std::fmod(t, duration);
            if (t < 0.f) t += duration;
        } else t = std::clamp(t, 0.f, duration);
        const float f = t / duration * float(frames - 1);
        const uint32_t frame = std::min(uint32_t(f), frames - 2);
        const float* a = values.data() + size_t(frame) * joints * Stride;
        return {a, a + joints * Stride, f - float(frame)};
    }
};

struct ModelPoses {
    std::vector<int32_t> parents; // Do esqueleto que amostrou os clipes; o modelo desenhado tem de ser o mesmo.
    std::map<std::string, ClipPoses, std::less<>> clips;
};

// O que um corpo recebe neste quadro; `sources` vale até o próximo passo da máquina.
struct Playback {
    std::span<const Source> sources;
    const ModelPoses* poses{}; // Nulo: sem controlador.
    // Peso dos clipes externos sobre a locomoção, de 0 a 1.
    [[nodiscard]] float external() const {
        if (!poses || sources.empty()) return 0.f;
        return fold(sources, [](const Source& source) { return source.clip.empty() ? 0.f : 1.f; },
                    [](float a, float b, float weight) { return a + (b - a) * weight; });
    }
};

// O pacote de animação preparado: os controladores, os vínculos e as amostras.
struct Bank {
    Catalog catalog;
    std::map<std::string, ModelPoses, std::less<>> models;
    // O controlador do objeto e as amostras do modelo dele. Nulos sem vínculo. Lança std::runtime_error se o
    // modelo não tem as amostras de algum clipe do controlador.
    struct Use { std::shared_ptr<const Definition> definition; const ModelPoses* poses{}; };
    [[nodiscard]] Use use(std::string_view object, std::string_view model) const;
};

// Lê animacao.json e o binário dele (`binary`; sem o campo, animacao.bin) de `folder`. Nulo sem animacao.json. Lança std::runtime_error.
std::shared_ptr<const Bank> loadBank(const std::filesystem::path& folder);

} // namespace venn::animation
