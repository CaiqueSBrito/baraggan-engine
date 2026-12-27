#pragma once

#include "notebook.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace venn {
// O que dizem as folhas do domínio `caso`: caderno, guia e relatório. Uma ocorrência escreve as dela; sem ela, valem as da partida.
struct Dossier {
    struct Line {
        enum class Kind : std::uint8_t { Section, Text, Item, Quiet } kind;
        std::string text;
    };
    virtual ~Dossier() = default;
    virtual std::string reportTitle() const = 0;
    virtual std::vector<Line> reportLines() const = 0;
    virtual Notebook::Sources sources() = 0;
    virtual std::string controls() const = 0;
    virtual std::string stakes() const = 0; // O que a dificuldade escolhida muda; vazio: nada a dizer.
    virtual std::string tip() const = 0;    // Mais uma tecla do guia, no teclado; vazio: nenhuma.
};
} // namespace venn
