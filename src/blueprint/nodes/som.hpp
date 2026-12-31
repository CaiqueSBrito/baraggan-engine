#pragma once

#include "node.hpp"

#include <glm/vec3.hpp>

#include <span>
#include <string_view>

namespace venn {

// Os sons que as regras fazem. O sistema da cena implementa e liga em Systems::sounds.
struct Sounds {
    virtual ~Sounds() = default;
    virtual bool known(std::string_view clip, bool held) const = 0; // `held`: para um som contínuo.
    // Alvo vazio: direto para o jogador.
    virtual void play(std::string_view clip, const Target& at, float volume) = 0;
    virtual bool hold(std::string_view name, std::string_view clip, float volume, const Target& at) = 0; // Falso: já são 8.
    virtual void noise(const Target& at, float strength) = 0;
    virtual bool help(const Target& from, float strength) = 0;
    virtual float received(const Target& source, const Target& ear, float reach) const = 0;

    struct Noise {
        glm::vec3 at{};
        float strength{};
        Target from;
        bool help{};
    };
    // Os ruídos do último quadro. Um sistema que os lê uma vez por `advance` ouve cada um uma vez.
    virtual std::span<const Noise> noises() const = 0;
};

std::span<const NodeEntry> soundNodes();

} // namespace venn
