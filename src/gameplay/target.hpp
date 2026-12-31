#pragma once

#include <glm/vec3.hpp>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace venn {

// Qualquer coisa da cena escolhida durante a partida, ou um ponto dela.
struct Target {
    enum class Kind : std::uint8_t { None, Point, Player, Npc, Creature, Door, Light, Object, Placed, Rule } kind{};
    std::uint32_t index{}, serial{}; // `serial` distingue o que foi recolhido do que nasceu no mesmo índice.
    glm::vec3 point{}, normal{};     // Só de Kind::Point.
    explicit operator bool() const { return kind != Kind::None; }
};

// A mesma coisa: pontos a até 1 mm; o resto por tipo, índice e serial.
bool same(const Target& a, const Target& b);

// O que está no centro da visão. `target` vazio com `surface`: parede, piso ou móvel sem dono.
struct Aim {
    Target target;
    float metres{}; // Do olho até `point`.
    glm::vec3 point{}, normal{};
    bool surface{}, wall{};
};

// As coisas da cena, vistas pelos nós. A cena implementa e liga em Systems::targets.
// Todas conferem o `serial`: um alvo que saiu da cena não vira o que nasceu no lugar dele.
struct Targets {
    virtual ~Targets() = default;
    virtual std::optional<Target> named(std::string_view entity) const = 0; // Pelo ID da cena; nulo: não existe.
    virtual std::string saved(const Target&) const = 0;                     // O ID que volta por `named`; vazio se saiu da cena.
    virtual std::optional<glm::vec3> at(const Target&) const = 0;           // Nulo: já não existe. Point: o próprio ponto.
    virtual std::optional<glm::vec3> grip(const Target&) const { return std::nullopt; } // Onde a mão o pega por cima; nulo: o ponto que se vê.
    virtual std::string_view name(const Target&) const = 0;                 // Como aparece para o jogador; vale até a cena mudar.
    // O que o caderno anota deste alvo; vale até a cena mudar. Vazio: saiu da cena.
    struct About { std::string_view id, name, note; bool alive{}, visible{}; };
    virtual About about(const Target&) const = 0;
    virtual bool in(const Target&, std::string_view group) const = 0;       // Grupos do sistema; as propriedades ficam na máquina.
    virtual void each(std::string_view group, const std::function<void(const Target&)>& visit) const = 0;
    virtual bool sees(const Target& from, const Target& to, float reach, float degrees) const = 0;
    virtual bool reaches(const Target& from, const Target& to) const = 0;
    virtual Target player() const = 0;
    virtual const Aim& aim() const = 0; // Uma consulta por quadro; vale até o próximo.
    virtual const Aim& surface() const { return aim(); } // A mira só na casa e nas coisas dela: gente e item posto não contam.
    // As duas devolvem vazio quando fizeram e, quando não, a causa e o que fazer, sem mudar nada. O nó para com
    // "alvo.mostrar: <causa>" ou "alvo.mover: <causa>". O texto vale até a próxima chamada.
    virtual std::string_view show(const Target&, bool visible) = 0;
    // O tamanho sobe até `amplitude` a mais e volta a cada `seconds`; zero para.
    virtual std::string_view pulse(const Target&, float amplitude, float seconds) = 0;
    virtual std::string_view move(const Target&, const Target& to) = 0; // Para o piso de `to`.
};

} // namespace venn
