#pragma once

#include <span>
#include <string_view>

#include "node.hpp"

namespace venn {

// Tela do jogo: avisos ao jogador. A cena implementa e liga em Systems::screen.
struct Screen {
    virtual ~Screen() = default;
    virtual void notice(std::string_view text, float seconds) = 0;
    virtual void hint(std::string_view text) = 0; // Fica até a próxima; vazia tira.
};

std::span<const NodeEntry> screenNodes();

}  // namespace venn
