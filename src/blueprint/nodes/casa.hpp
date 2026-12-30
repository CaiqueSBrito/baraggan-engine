#pragma once

#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "node.hpp"
#include "../../animation/gesture.hpp"
#include "../../gameplay/playable.hpp"

namespace venn {

class Ruins;

// A estrutura de uma ocorrência, que é quem grava os rombos e os escombros dela.
struct Structure {
    static constexpr float reach = .6f; // Metros do ponto pedido até a parede ou o piso golpeado.
    virtual ~Structure() = default;
    virtual Ruins& ruins() = 0;
    // `normal` zero: `point` não é uma superfície, e vai para a parede ou o piso mais perto. Vazio: não há nenhum;
    // falso: o golpe não abriu nada.
    virtual std::optional<bool> strike(glm::vec3& point, glm::vec3 normal, int force, float radius, const Target& by) = 0;
};

// Portas, móveis, estrutura e assentos da casa. A cena implementa e liga em Systems::house.
// Os textos devolvidos são a causa de não ter feito, com o que fazer; vazio: fez.
struct House {
    struct Door {
        bool open{};   // Aberta ou abrindo.
        bool shut{};   // Encostada no batente.
        bool locked{}, sealed{};
    };
    virtual ~House() = default;
    virtual Target leaf(int door) const = 0; // A porta desta folha; vazio: a planta não a nomeia.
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
    // Numa ocorrência a estrutura já é dela: a casa usa a mesma, sem abrir outra.
    virtual void share(Structure& structure) = 0;
    virtual bool clear(float reach) = 0; // Falso: não há escombro parado na mira.
    virtual std::string_view sit(const Target& seat, float eyes) = 0;
    virtual Target seat() const = 0; // Vazio: de pé.
    // O gesto da mão até o alvo; `lift` sobe a pega de uma porta, em metros.
    virtual void touch(const Target& at, Handling how, float lift) = 0;
    virtual bool can(Gear gear) const = 0; // O jogador sabe usar.
    virtual void torch(bool on) = 0; // Sem saber usar lanterna, continua apagada.
    virtual bool torch() const = 0;
};

std::span<const NodeEntry> houseNodes();

}  // namespace venn
