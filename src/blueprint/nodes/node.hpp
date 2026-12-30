#pragma once

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>

#include "../systems.hpp"

namespace venn {

struct Host;
namespace blueprint_detail { struct Slot; }

// Um fio à espera de um sistema. Guarde-o e devolva-o a Machine::resume; carregar a partida o invalida.
struct Ticket {
    std::uint32_t instance{}, wire{}, serial{};
};

// Um nó em execução: lê entradas já avaliadas, escreve saídas e escolhe por onde segue.
// Pinos contam sem os `exec`, na ordem do catálogo; entradas e saídas separadas.
// Os textos valem só durante a chamada: um sistema que os guarda faz a cópia.
class NodeCall {
public:
    // Estado da chamada; definido em blueprint_machine.hpp.
    struct Frame;

    NodeCall(Systems& s, Host& h, Frame& f) : systems(s), host(h), frame_(f) {}

    Systems& systems;
    Host& host;

    std::string_view owner() const;    // Objeto ou regra que tem o blueprint.
    bool given(std::size_t pin) const; // Ligado ou com valor no grafo.
    double number(std::size_t pin, double otherwise = 0) const;
    bool flag(std::size_t pin, bool otherwise = false) const;
    std::string_view text(std::size_t pin) const;
    // Já conferido: existe na cena. Vazio só se o pino não foi dado.
    Target target(std::size_t pin) const;
    void out(std::size_t pin, double value);
    void out(std::size_t pin, bool value);
    void out(std::size_t pin, std::string_view value);
    void out(std::size_t pin, const char* value) { out(pin, std::string_view(value)); }
    void out(std::size_t pin, const Target& value);
    // Segue pela saída `exec` de número `exit`. Sem `go`, o fio termina ali.
    void go(std::size_t exit = 0);
    // Só em nó de ação. O nó demora: o fio espera até Machine::resume, chamado depois que este nó volta, nunca daqui
    // de dentro. Ao carregar a partida, o nó roda de novo.
    Ticket park();
    // Para o grafo; a mensagem recebe o objeto e o nó.
    void stop(std::string reason);
    // Grupos do sistema e propriedades gravadas no alvo.
    bool in(const Target&, std::string_view group) const;
    void each(std::string_view group, const std::function<void(const Target&)>& visit) const;

private:
    blueprint_detail::Slot* slot(std::size_t pin); // Nulo: o catálogo não dá esta saída ao nó, e o grafo parou.
    Frame& frame_;
};

struct NodeEntry {
    std::string_view id;
    void (*run)(NodeCall&);
};

}  // namespace venn
