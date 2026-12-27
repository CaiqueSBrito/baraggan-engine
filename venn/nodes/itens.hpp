#pragma once

#include "node.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace venn {

// O que o jogador leva, põe na cena e opera. O sistema da cena implementa e liga em Systems::items.
// Onde a resposta é um texto, vazio quer dizer feito; senão é a causa e o que fazer, e nada mudou.
struct Items {
    virtual ~Items() = default;

    // Recipientes: `mao`, `deposito` e os que o autor nomear. O item precisa existir; ver `known`.
    virtual bool known(std::string_view item) const = 0;
    virtual bool change(std::string_view item, std::string_view where, int amount) = 0;
    virtual bool pass(std::string_view item, std::string_view from, std::string_view to, int amount) = 0;
    virtual int count(std::string_view item, std::string_view where) const = 0;
    virtual bool wield(std::string_view item) = 0; // Vazio guarda o empunhado.
    virtual std::string_view wielded() const = 0;
    virtual bool allowed(std::string_view item) const = 0;
    virtual void openBag(bool depot) = 0;

    // Itens postos na cena, que são alvos Placed.
    virtual std::string_view placeable(std::string_view item) const = 0;
    virtual std::optional<Target> place(std::string_view item, const Target& at) = 0; // Nulo: falta unidade.
    virtual bool collect(const Target& placed) = 0;                                   // Falso: a mão está cheia.
    struct Watch {
        std::string group;
        float reach{}, every{}, degrees = 360, motion{};
    };
    virtual void watch(const Target& placed, Watch watch) = 0;

    virtual void torch(bool on) = 0;
    virtual bool torch() const = 0;

    struct Blow {
        float reach{};
        int shots = 1;
        float spread{}, shake{};
    };
    virtual void strike(const Blow& blow) = 0;
    virtual void brace(bool firm) = 0;
    virtual bool braced() const = 0;
    virtual float breath() const = 0;
    virtual void reload(float seconds, const Ticket& ticket) = 0; // Devolve o fio quando a recarga acaba.

    // Aparelhos da planta.
    struct Gadget {
        bool on{}, powered{}, held{};
    };
    virtual std::optional<Gadget> gadget(const Target& device) const = 0; // Nulo: não é um aparelho.
    virtual std::string_view power(const Target& device, bool on) = 0;
    virtual bool take(const Target& device) = 0;
    virtual bool rest(const Target& at) = 0;
    virtual Target held() const = 0;
    virtual void openControls(const Target& device) = 0;
    virtual void openMonitor() = 0;
    virtual bool tape(const Target& recorder, std::string_view command) = 0; // Precisa ser um gravador.
    virtual bool recorder(const Target& device) const = 0;

    virtual void viewfinder(bool open) = 0;
    struct Photo {
        std::uint32_t width{}, height{};
        std::vector<std::uint8_t> rgba;
        std::string caption; // A hora, HH:MM.
    };
    virtual const Photo* photo() const = 0; // A última, desde foto.tirada até a próxima; nulo: nenhuma.

    virtual float heat(const Target& target) const = 0;
    virtual void mark(const Target& target, bool on) = 0;
};

std::span<const NodeEntry> itemNodes();

} // namespace venn
