#pragma once

#include <span>
#include <string_view>

#include "node.hpp"

namespace venn {

// Tela do jogo: avisos ao jogador. A cena implementa e liga em Systems::screen.
struct Screen {
    virtual ~Screen() = default;
    virtual void notice(std::string_view text, float seconds) = 0;
    // Fica até a próxima; vazia tira só a do mesmo `owner`, o objeto do blueprint que a mostrou.
    virtual void hint(std::string_view text, std::string_view owner) = 0;
    virtual std::string_view tip() const { return {}; } // A dica de agora.
    virtual std::string_view shown() const { return {}; } // O aviso que ainda está na tela; vazio: nenhum.
};

std::span<const NodeEntry> screenNodes();

}  // namespace venn
