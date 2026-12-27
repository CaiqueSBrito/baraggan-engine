#pragma once

#include <span>
#include <string>
#include <string_view>

#include "node.hpp"

namespace venn {

struct BeastState {
    bool alive{};
    bool visible{};
    double life{};
    std::string_view activity;
};

// Criaturas da cena, vistas pelos nós. Cada operação devolve vazio em sucesso ou a causa do erro.
struct Beasts {
    virtual ~Beasts() = default;
    virtual std::string state(const Target& creature, BeastState& out) const = 0;
    virtual std::string harm(const Target& creature, float damage, std::string_view agent, std::string_view part) = 0;
    virtual std::string hold(const Target& creature, float seconds) = 0;
    virtual std::string expose(const Target& creature, std::string_view part, float seconds) = 0;
    virtual std::string command(const Target& creature, std::string_view mode, const Target& destination) = 0;
    virtual std::string host(const Target& creature, bool attach, const Target& hostTarget) = 0;
    virtual std::string feed(const Target& creature, std::string_view food, float amount) = 0;
    // A parte da criatura no caminho de um golpe; vazio: o corpo, ou ela não está nele.
    virtual std::string_view part(const Target& creature, glm::vec3 from, glm::vec3 way) const = 0;
};

std::span<const NodeEntry> creatureNodes();

} // namespace venn
