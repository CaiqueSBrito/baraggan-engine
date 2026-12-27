#pragma once

#include <span>
#include <string>
#include <string_view>

#include "node.hpp"

namespace venn {

// Portas, móveis, estrutura e assentos da casa. A cena implementa e liga em Systems::house.
// Os textos devolvidos são a causa de não ter feito, com o que fazer; vazio: fez.
struct House {
    struct Door {
        bool open{};   // Aberta ou abrindo.
        bool shut{};   // Encostada no batente.
        bool locked{}, sealed{};
    };
    virtual ~House() = default;
    // Estas recebem sempre uma porta.
    virtual Door door(const Target& door) const = 0;
    virtual void open(const Target& door, bool open) = 0;
    virtual void lock(const Target& door, bool locked) = 0;
    virtual void seal(const Target& door, bool sealed) = 0;
    virtual std::span<const std::uint8_t> seals() const = 0; // As vedadas, por folha.
    virtual std::string_view drag(const Target& piece, float speed) = 0;
    virtual void drop() = 0;
    virtual void examine(const Target& piece, std::string_view note) = 0;
    // `at` pode ser qualquer lugar da cena; vale a parede ou o piso mais perto dele.
    virtual std::string strike(const Target& at, int force, float radius, const Target& by) = 0;
    virtual bool clear(float reach) = 0; // Falso: não há escombro parado na mira.
    virtual std::string_view sit(const Target& seat, float eyes) = 0;
    virtual Target seat() const = 0; // Vazio: de pé.
};

std::span<const NodeEntry> houseNodes();

}  // namespace venn
