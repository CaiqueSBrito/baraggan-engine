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
class Clinic;
struct Being;
struct Downed;
struct GameState;
struct Movement;
struct PlacedActor;
struct View;

enum class Condition : std::uint8_t { Healthy, Injured, Critical, Stable, Dead };
enum class Harm : std::uint8_t { None, Blow, Shot, Fall, Collapse, Creature };
// Pelos nomes que os blueprints usam; Harm::None é o texto vazio.
std::optional<Condition> conditionNamed(std::string_view name);
std::optional<Harm> harmNamed(std::string_view name);
std::string_view nameOf(Condition condition);
std::string_view nameOf(Harm harm);
// Regiões do corpo do jogador, na ordem de Clinic::Region.
std::string_view regionId(int region);

// Moradores que uma ocorrência encena: o corpo deles é dela, e os nós o leem por aqui. Os IDs são os da planta.
struct Troupe;

// O corpo de cada pessoa da cena e o do jogador. Quem não é tocado por uma regra está saudável e não ocupa nada.
struct People {
    struct State {
        Condition condition{};
        Harm harm{};
        bool walks = true; // De pé e livre para andar.
        bool buried{};
        bool dressed{}; // Com curativo.
    };
    // O socorro começado, em segundos. Solto, espera a mão voltar ao mesmo ponto.
    struct Aid {
        Target who;
        float done{}, total{};
        bool held{};
    };
    struct Wound {
        float loss{};
        int severity{}, bleeding{};
        std::optional<int> region;      // Vazia: a do ponto ou, sem ele, as costelas.
        std::optional<glm::vec3> point; // No mundo.
    };
    virtual ~People() = default;

    virtual std::optional<State> state(const Target&) const = 0; // Nulo: não é um NPC.
    // Daqui a `carry`, só para quem tem `state`.
    virtual void change(const Target&, Condition, Harm) = 0; // Harm::None mantém a causa anterior.
    virtual void bury(const Target&, bool buried) = 0;
    virtual void bandage(const Target&, bool dressed) = 0;
    // Conta `seconds` com `key` segurada e a pessoa à frente, até `reach` metros do olho. O bilhete volta pela saída 0 no fim,
    // ou pela 1 se a tecla é solta; o que já passou vale para a próxima vez com a mesma pessoa.
    virtual void tend(const Target& who, ActionId key, float seconds, float reach, const Ticket&) = 0;
    virtual const Aid* aid() const = 0; // Nulo: ninguém.
    virtual bool carry(const Target&) = 0;
    virtual bool settle(const Target& place) = 0;
    virtual Target carried() const = 0; // Vazio: ninguém.

    virtual void wound(const Wound&) = 0;
    virtual void heal(float life, float breath, bool close) = 0;
    // Sob escombros até somar `seconds` segurando `action`.
    virtual void trap(bool buried, std::string_view action, float seconds) = 0;
    virtual void pin(bool pinned) = 0;
    virtual bool pinned() const = 0;
    // O que o corpo deixa fazer do que o jogador quer andar.
    virtual void restrain(Movement& wish) const = 0;
    virtual Clinic& clinic() = 0; // Feridas, vida, fôlego e material de socorro do jogador.
    // Os moradores de `troupe` são dela, e é ela quem marca, no quadro, a vez da saúde do jogador. Vale até a cena fechar.
    virtual void share(Troupe& troupe) = 0;

    // Um ruído de 0 a 1 em `at`, feito por `source`: quem estiver perto o percebe.
    virtual void hear(const Target& source, glm::vec3 at, float loudness) = 0;

    // Para quem roda a partida, por quadro: as pessoas como se desenham, quem caiu, quem vai no ombro do jogador (nulo:
    // ninguém) e o volume de quem não está de pé. Valem até a próxima chamada de `dress`.
    virtual std::span<const PlacedActor> dress(std::span<const PlacedActor> people, const Actors& actors) = 0;
    virtual std::span<const Downed> downed() const = 0;
    virtual const GameState* shoulder() const = 0;
    virtual void beings(std::vector<Being>& out) const = 0;
};

struct Troupe {
    virtual ~Troupe() = default;
    // Nulo: não é um dos dela.
    virtual std::optional<People::State> condition(std::string_view id) const = 0;
    virtual std::string_view shouldered() const = 0; // Quem o jogador leva; vazio: ninguém.
    // Os nós, para um dos dela.
    virtual void change(std::string_view id, Condition, Harm) = 0;
    virtual void bury(std::string_view id, bool buried) = 0;
    virtual void bandage(std::string_view id, bool dressed) = 0;
    virtual bool carry(std::string_view id) = 0;
    virtual bool settle(const Target& place, const View& view) = 0; // Quem o jogador leva.
    virtual std::string_view elsewhere() const = 0; // A resposta a quem pede em campo um cuidado de casa.
    virtual bool handsFree() const = 0; // Falso: um painel dela está com o jogador.
};

std::span<const NodeEntry> peopleNodes();

} // namespace venn
