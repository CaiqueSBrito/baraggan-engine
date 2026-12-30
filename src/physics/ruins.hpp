#pragma once

#include "demolition.hpp"
#include "../world/room.hpp"
#include "rubble.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace venn {
class Renderer;

// A casa que os golpes abrem: recorta paredes e pisos, solta os escombros e troca a geometria do jogo e da tela.
// O histórico dos golpes é de quem a usa, que o entrega inteiro a cada vez.
class Ruins {
public:
    using Blow = Demolition::Impact;
    struct Outcome {
        enum class Kind : std::uint8_t { Same, Whole, Broken } kind{}; // Whole: a casa rompida voltou à planta.
        std::vector<std::uint32_t> inert; // Golpes que não mudaram nada, em ordem: tire-os do histórico.
    };

    // `shots`: ver Demolition::rebuild.
    Ruins(Renderer& renderer, Demolition demolition, std::uint32_t shots);

    // `restore`: a partida veio do arquivo e a casa se refaz inteira, com os escombros nas poses de `saved`.
    // std::runtime_error ou std::invalid_argument, sem mudar nada, se os golpes ou as poses não servem para esta casa.
    Outcome rebuild(std::span<const Blow> blows, bool restore, const Rubble::Snapshot* saved = nullptr);
    // O mesmo que `restore`, sem publicar nada.
    void check(std::span<const Blow> blows, const Rubble::Snapshot* saved);
    // O editor refez a casa pela planta: esquece os golpes e devolve pisos e escadas, que ele não refaz.
    void abandon();
    // Tira o escombro parado na linha do olhar.
    bool clear(glm::vec3 origin, glm::vec3 direction, float reach);
    // Física dos escombros. Verdadeiro: um deles parou ou voltou a cair, e os colisores mudaram.
    bool advance(float dt);
    // Põe o ponto dentro da parede ou do piso mais perto; ver Demolition::embed.
    bool embed(glm::vec3& point, float reach) const;
    // A base da casa mudou para `next`: migra o original e os escombros para ela.
    void rebase(const OriginFrame& next);
    std::size_t applied() const { return applied_; } // Golpes que a casa já mostra.

    std::unique_ptr<Rubble> rubble; // Nulo sem nenhum golpe.

private:
    // `original` com o que os golpes fizeram.
    // Demolição na base global: recebe e devolve pontos e formas locais à base atual.
    Demolition::Result cut(std::span<const Blow> blows, size_t applied);
    static void carve(Room& target, const Demolition::Result& result);

    Renderer& renderer;
    Demolition demolition;
    std::uint32_t shots;
    std::optional<Room> original;
    std::size_t applied_{};
};
} // namespace venn
