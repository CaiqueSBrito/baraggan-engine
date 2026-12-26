#pragma once

#include <cstddef>
#include <string>
#include <string_view>

#include "../systems.hpp"

namespace venn {

// Um nó em execução: lê entradas já avaliadas, escreve saídas e escolhe por onde segue.
// Pinos contam sem os `exec`, na ordem do catálogo.
class NodeCall {
public:
    // Estado da chamada; definido em blueprint.cpp.
    struct Frame;

    NodeCall(Systems& s, Frame& f) : systems(s), frame_(f) {}

    Systems& systems;

    double number(std::size_t pin, double otherwise = 0) const;
    bool flag(std::size_t pin) const;
    std::string_view text(std::size_t pin) const;
    void out(bool value);
    // Sem `go`, o fio termina ali.
    void go(std::size_t exit = 0);
    // Para o grafo; a mensagem recebe o objeto e o nó.
    void stop(std::string reason);

private:
    Frame& frame_;
};

struct NodeEntry {
    std::string_view id;
    void (*run)(NodeCall&);
};

}  // namespace venn
