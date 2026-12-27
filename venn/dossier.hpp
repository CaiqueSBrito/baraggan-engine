#pragma once

#include "notebook.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace venn {
struct SheetLine {
    enum class Kind : std::uint8_t { Section, Text, Item, Quiet } kind;
    std::string text;
};

// O que diz o inventário além dos itens. Uma ocorrência escreve o dela; sem ela, vale este.
struct BagSheet {
    enum class Row : std::uint8_t { Counted, Apart, Hidden }; // Apart: sem quantidade, não se retira nem se guarda.
    virtual ~BagSheet() = default;
    virtual std::string bagTitle() const { return "Inventário"; }
    virtual std::vector<SheetLine> bagLines() const { return {}; } // Depois da lista.
    virtual Row bagRow(std::string_view /*item*/, int held) const { return held > 0 ? Row::Counted : Row::Hidden; } // `held`: na mão e no depósito.
};

// O que dizem as folhas do domínio `caso`: caderno, guia e relatório. Uma ocorrência escreve as dela; sem ela, valem as da partida.
struct Dossier {
    using Line = SheetLine;
    virtual ~Dossier() = default;
    virtual std::string reportTitle() const = 0;
    virtual std::vector<Line> reportLines() const = 0;
    virtual Notebook::Sources sources() = 0;
    virtual std::string controls() const = 0;
    virtual std::string stakes() const = 0; // O que a dificuldade escolhida muda; vazio: nada a dizer.
    virtual std::string tip() const = 0;    // Mais uma tecla do guia, no teclado; vazio: nenhuma.
};
} // namespace venn
