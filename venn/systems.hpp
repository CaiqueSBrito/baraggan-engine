#pragma once

#include "target.hpp"

#include <array>
#include <cstddef>
#include <vector>

namespace venn {

struct Power;
struct Screen;

enum class ActionId : std::uint16_t {};
// Ações do jogador, pelos IDs que a autoria usa.
struct Actions {
    virtual ~Actions() = default;
    virtual std::optional<ActionId> find(std::string_view id) const = 0;
    virtual bool held(ActionId) const = 0;
};

struct Clock {
    virtual ~Clock() = default;
    virtual double now() const = 0; // Segundos do jogo desde o começo da partida; o jogo os guarda no save.
};

// Valor que corre num fio. O texto aponta para um lugar que vale até o fim da chamada.
struct Value {
    double number{};
    std::string_view text;
    bool boolean{};
    Target target;
};

using EventId = std::uint16_t;
// Evento do catálogo pelo ID do nó; falha se não existe. Guarde o resultado: a busca percorre o catálogo.
EventId eventNamed(std::string_view node);

// Um fato para os grafos: `out` na ordem das saídas de valor do evento.
struct Signal {
    EventId event{};
    std::array<Value, 5> out;
    std::string_view filter; // Comparado com o primeiro pino de texto do evento, fora `grupo`.
    Target about;            // Conferido com o pino `grupo` do evento.
};

// Fatos deste quadro, na ordem em que aconteceram. Copia os textos; não aloca depois de criada.
class SignalQueue {
public:
    static constexpr std::size_t kPlaces = 256, kText = 65536;

    SignalQueue();
    SignalQueue(const SignalQueue&) = delete; // Os fatos apontam para o texto daqui.
    SignalQueue& operator=(const SignalQueue&) = delete;
    // Falso: não coube, e a máquina para a primeira regra que ouve o evento.
    bool push(const Signal&);
    bool fits(const Signal&) const;
    const Signal* next(); // O próximo por entregar; vale até `clear`.
    std::optional<EventId> takeLost();
    void clear(); // Quem troca de partida também chama: o que sobrou é da anterior.

private:
    std::vector<Signal> places_;
    std::vector<char> text_;
    std::size_t read_{};
    std::optional<EventId> lost_;
};

// Sistemas que a cena oferece aos nós. Ponteiro nulo = este jogo não tem o sistema.
struct Systems {
    Power* power{};
    Screen* screen{};
    Targets* targets{};
    Actions* actions{};
    Clock* clock{};
    SignalQueue signals;
};

} // namespace venn
