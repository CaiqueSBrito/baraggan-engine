#pragma once

#include "node.hpp"
#include <glm/vec2.hpp>

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace venn {

class Devices;
class CameraSurveillance;
struct BagSheet;
struct WeaponGesture;

// O que o jogador leva, põe na cena e opera. O sistema da cena implementa e liga em Systems::items.
// Onde a resposta é um texto, vazio quer dizer feito; senão é a causa e o que fazer, e nada mudou.
struct Items {
    virtual ~Items() = default;
    virtual void publishProps() noexcept = 0;

    // Recipientes: a mão, o depósito, a arma e os que o autor nomear. O item precisa existir; ver `known`.
    // O que o personagem não sabe carregar não entra em nenhum.
    static constexpr std::string_view hand = "mao", depot = "deposito", chamber = "arma";
    virtual bool known(std::string_view item) const = 0;
    virtual bool change(std::string_view item, std::string_view where, int amount) = 0;
    virtual bool pass(std::string_view item, std::string_view from, std::string_view to, int amount) = 0;
    virtual int count(std::string_view item, std::string_view where) const = 0;
    virtual bool wield(std::string_view item) = 0; // Vazio guarda o empunhado.
    virtual std::string_view wielded() const = 0;
    virtual std::string_view title(std::string_view item) const = 0; // O nome que o jogador lê.

    // O depósito: o que a cena tem no grupo `deposito`. `name` com o artigo, como "a caçamba"; `hint`: como chegar a ele.
    virtual void setDepot(std::string_view name, float reach, std::string_view hint) = 0;
    virtual bool atDepot() const = 0; // O jogador o alcança daqui.
    // O que os botões do inventário fazem, com o aviso na tela. Devolvem a causa da recusa; vazio: feito.
    virtual std::string withdraw(std::string_view item) = 0; // Do depósito para a mão, uma unidade.
    virtual std::string store(std::string_view item) = 0;
    virtual std::string equip(std::string_view item) = 0;
    virtual void unequip() = 0;
    virtual void openBag() = 0;
    virtual void closeBag() = 0;
    virtual bool bagOpen() const = 0;
    virtual void dress(const BagSheet& sheet) = 0; // O que uma ocorrência escreve no inventário; precisa durar até o fim da partida.

    // Itens postos na cena, que são alvos Placed.
    virtual std::string_view placeable(std::string_view item) const = 0;
    virtual std::optional<Target> place(std::string_view item, const Target& at) = 0; // Nulo: falta unidade.
    virtual bool collect(const Target& placed) = 0;                                   // Falso: a mão está cheia.
    struct Watch {
        std::string group; // Um ou mais, separados por vírgula; o primeiro da lista em que ele vê alguém é o que conta.
        float reach{}, every{}, degrees = 360, motion{};
        int from{}, until{}; // Segundos desde a meia-noite; iguais: o dia todo.
    };
    virtual void watch(const Target& placed, Watch watch) = 0;
    // O que os aparelhos registraram neste quadro: um de cada vez por aparelho.
    struct Record {
        std::string_view item;
        Target who;
        glm::vec3 from{}, at{}; // Da lente ao corpo.
    };
    virtual std::span<const Record> records() const = 0;

    struct Blow {
        float reach{};
        int shots = 1;
        float spread{};
        float shake{}; // Quanto o balanço do corpo desvia a mira; 1 é o normal, e 0, nada.
    };
    virtual void strike(const Blow& blow) = 0;
    struct Pellet {
        Target who;            // Vazio: a casa ou nada.
        glm::vec3 from{}, way{};
        float metres{}, solid{}; // Até o que ele pegou e até a casa atrás.
        int part = -1;           // Da espécie, se é uma criatura.
    };
    // Quem cuida dos corpos fora dos blueprints recebe cada golpe na hora, um projétil por vez, na ordem deles.
    virtual void witness(std::function<void(std::span<const Pellet>)> struck) = 0;
    virtual unsigned strikes() const = 0; // Desde a abertura.
    virtual WeaponGesture weaponGesture() const = 0;
    virtual bool blocksWeaponAction(ActionId) const = 0; // Antes que um fio gaste munição ou comece a recarga.
    virtual void brace(bool firm) = 0;
    virtual bool braced() const = 0;
    virtual glm::vec2 aimDrift() const = 0;
    virtual void turnCamera(float steps) = 0;
    bool holdingBreath = false;
    // A tecla de corrida só prende a respiração durante a mira. Esgotar o fôlego não baixa a arma.
    void breathe(bool& sprint) {
        if (!sprint || !braced()) holdingBreath = false;
        else {
            holdingBreath = breath() > (holdingBreath ? 0.f : .15f);
            sprint = false;
        }
    }
    virtual float breath() const = 0;
    virtual void reload(float seconds, const Ticket& ticket) = 0; // Devolve o fio quando a recarga acaba, pela saída 0, ou para, pela 1.
    struct Reload { float left{}, total{}; }; // Segundos; `left` zero: não há recarga.
    virtual Reload reloading() const = 0;
    virtual void lower() = 0; // Solta a mira e larga a recarga no meio.

    // Aparelhos da planta.
    struct Gadget {
        bool on{}, powered{}, held{}, plugged{};
    };
    virtual std::optional<Gadget> gadget(const Target& device) const = 0; // Nulo: não é um aparelho.
    virtual std::string_view power(const Target& device, bool on) = 0;
    virtual bool take(const Target& device) = 0;
    virtual bool rest(const Target& at) = 0;
    virtual Target held(std::string_view group) const = 0; // Vazio: de qualquer tipo.
    virtual void openControls(const Target& device, bool all) = 0; // `all`: com os dos outros aparelhos da casa.
    virtual void openMonitor() = 0;
    virtual bool tape(const Target& recorder, std::string_view command) = 0; // Precisa ser um gravador.
    virtual bool recorder(const Target& device) const = 0;

    virtual void viewfinder(bool open) = 0;
    struct Photo {
        std::uint32_t width{}, height{};
        std::vector<std::uint8_t> rgba;
        std::string caption; // A hora, HH:MM.
        unsigned number{};   // Qual delas nesta partida, a partir de 1.
    };
    virtual const Photo* photo() const = 0; // A última, desde foto.tirada até a próxima; nulo: nenhuma.

    virtual float heat(const Target& target) const = 0;
    virtual void mark(const Target& target, bool on) = 0;

    // Para quem grava, ouve ou mostra os aparelhos e as câmeras fora dos blueprints.
    virtual Devices& gadgets() = 0;
    virtual CameraSurveillance& cameras() = 0;
};

std::span<const NodeEntry> itemNodes();

} // namespace venn
