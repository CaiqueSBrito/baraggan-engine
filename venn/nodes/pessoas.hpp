#pragma once

#include "node.hpp"

#include <glm/vec3.hpp>

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace venn {

class Actors;
struct Being;
struct Downed;
struct GameState;
struct Movement;
struct PlacedActor;

enum class Condition : std::uint8_t { Healthy, Injured, Critical, Stable, Dead };
enum class Harm : std::uint8_t { None, Blow, Shot, Fall, Collapse, Creature };
// Pelos nomes que os blueprints usam; Harm::None é o texto vazio.
std::optional<Condition> conditionNamed(std::string_view name);
std::optional<Harm> harmNamed(std::string_view name);
std::string_view nameOf(Condition condition);
std::string_view nameOf(Harm harm);
// Regiões do corpo do jogador, na ordem de Clinic::Region.
std::string_view regionId(int region);

// O corpo de cada pessoa da cena e o do jogador. Quem não é tocado por uma regra está saudável e não ocupa nada.
struct People {
    struct State {
        Condition condition{};
        Harm harm{};
        bool walks = true; // De pé e livre para andar.
        bool buried{};
    };
    struct Health { float life, breath; int bleeding, wounds; }; // Vida de 0 a 100 e fôlego de 0 a 1.
    struct Wound {
        float loss{};
        int severity{}, bleeding{};
        std::optional<int> region;      // Vazia: a do ponto ou, sem ele, as costelas.
        std::optional<glm::vec3> point; // No mundo.
    };
    virtual ~People() = default;

    virtual std::optional<State> state(const Target&) const = 0; // Nulo: não é um NPC.
    // As duas só valem para quem tem `state`.
    virtual void change(const Target&, Condition, Harm) = 0; // Harm::None mantém a causa anterior.
    virtual void bury(const Target&, bool buried) = 0;
    virtual bool carry(const Target&) = 0;
    virtual bool settle(const Target& place) = 0;
    virtual Target carried() const = 0; // Vazio: ninguém.

    virtual void wound(const Wound&) = 0;
    virtual void heal(float life, float breath, bool close) = 0;
    virtual Health health() const = 0;
    virtual void pin(bool pinned) = 0;
    virtual bool pinned() const = 0;
    // O que o corpo deixa fazer do que o jogador quer andar.
    virtual void restrain(Movement& wish) const = 0;

    // Um ruído de 0 a 1 em `at`, feito por `source`: quem estiver perto o percebe.
    virtual void hear(const Target& source, glm::vec3 at, float loudness) = 0;

    // Para quem roda a partida, por quadro: as pessoas como se desenham, quem caiu, quem vai no ombro do jogador (nulo:
    // ninguém) e o volume de quem não está de pé. Valem até a próxima chamada de `dress`.
    virtual std::span<const PlacedActor> dress(std::span<const PlacedActor> people, const Actors& actors) = 0;
    virtual std::span<const Downed> downed() const = 0;
    virtual const GameState* shoulder() const = 0;
    virtual void beings(std::vector<Being>& out) const = 0;
};

std::span<const NodeEntry> peopleNodes();

} // namespace venn
