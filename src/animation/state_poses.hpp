// Amostras dos clipes externos por modelo do elenco, como o preparo as grava ao lado de elenco.vig, e o que um
// corpo recebe da máquina de estados neste quadro. Quem desenha só precisa do que está neste cabeçalho.
#pragma once

#include "state_machine.hpp"

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace venn::animation {

struct LazyClipPoses;

struct ClipPoses {
    static constexpr uint32_t Stride = 7; // Por junta: translação local xyz e quaternion xyzw.
    float duration{};
    bool loop{};
    uint32_t frames{};         // Uniformes em [0, duration]; pelo menos 2.
    std::shared_ptr<LazyClipPoses> lazy;
    std::vector<glm::vec2> root; // Trajetória horizontal em metros; vazia sem movimento da raiz.
    std::vector<glm::vec2> contacts; // Apoio esquerdo e direito; vazio quando não preparado.

    [[nodiscard]] glm::vec2 rootDelta(float seconds, float advance) const;

    [[nodiscard]] std::pair<uint32_t, float> cursor(float seconds) const {
        float t = std::isfinite(seconds) ? seconds : 0.f;
        if (loop) {
            t = std::fmod(t, duration);
            if (t < 0.f) t += duration;
        } else t = std::clamp(t, 0.f, duration);
        const float f = t / duration * float(frames - 1);
        const uint32_t frame = std::min(uint32_t(f), frames - 2);
        return {frame, f - float(frame)};
    }

    // Os dois quadros em volta do instante e o peso do segundo; cada ponteiro começa na junta 0.
    struct Span { const float *a, *b; float amount; };
    [[nodiscard]] Span at(float seconds, size_t joints) const;
    [[nodiscard]] bool posesLoaded() const;

    [[nodiscard]] glm::vec2 contactAt(float seconds) const {
        const auto [frame, amount] = cursor(seconds);
        return contacts[frame] + (contacts[frame + 1] - contacts[frame]) * amount;
    }
};

struct ModelPoses {
    std::vector<int32_t> parents; // Do esqueleto que amostrou os clipes; o modelo desenhado tem de ser o mesmo.
    std::map<std::string, ClipPoses, std::less<>> clips;
};

struct RootFeet { float weight{}, contactWeight{}; glm::vec2 contact{}; };

// O que um corpo recebe neste quadro; `sources` vale até o próximo passo da máquina.
struct Playback {
    std::span<const Source> sources;
    const ModelPoses* poses{}; // Nulo: sem controlador.
    std::span<const BoneLayerState> boneLayers{}; // Camadas autorais, sobre as fontes; vale como `sources`.
    const void* rootGroundContext{};
    float (*rootGround)(const void*, glm::vec3){};

    [[nodiscard]] RootFeet rootFeet() const {
        if (!poses || sources.empty()) return {};
        return fold(sources, [&](const Source& source) {
            const auto found = poses->clips.find(source.clip);
            if (found == poses->clips.end() || found->second.root.empty()) return RootFeet{};
            const auto& clip = found->second;
            if (clip.contacts.empty()) return RootFeet{1.f};
            return RootFeet{1.f, 1.f, clip.contactAt(source.poseSeconds >= 0.f ? source.poseSeconds : source.seconds)};
        }, [](const RootFeet& a, const RootFeet& b, float weight) {
            return RootFeet{a.weight + (b.weight - a.weight) * weight,
                            a.contactWeight + (b.contactWeight - a.contactWeight) * weight,
                            a.contact + (b.contact - a.contact) * weight};
        });
    }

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
    // Com `choice`, valida um controlador pedido pelo jogo para este mesmo modelo.
    [[nodiscard]] Use use(std::string_view object, std::string_view model, std::string_view choice = {}) const;
};

// Lê animacao.json e o binário dele (`binary`; sem o campo, animacao.bin) de `folder`. Nulo sem animacao.json. Lança std::runtime_error.
std::shared_ptr<const Bank> loadBank(const std::filesystem::path& folder);

} // namespace venn::animation
