#pragma once

#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "node.hpp"

namespace venn {

// Tela do jogo: avisos ao jogador. A cena implementa e liga em Systems::screen.
struct Screen {
    virtual ~Screen() = default;
    virtual void notice(std::string_view text, float seconds) = 0;
    // Uma por `owner`, o objeto do blueprint que a mostrou; vale a última, e a vazia devolve a que estava antes. Ver Tips.
    virtual void hint(std::string_view text, std::string_view owner) = 0;
    virtual std::string_view tip() const { return {}; } // A dica de agora.
    virtual std::string_view shown() const { return {}; } // O aviso que ainda está na tela; vazio: nenhum.
};

// As dicas pedidas, para quem implementa a tela.
struct Tips {
    void put(std::string_view text, std::string_view owner) {
        if (!all.empty() && all.back().first == owner && all.back().second == text) return;
        std::erase_if(all, [&](const auto& one) { return one.first == owner; });
        if (!text.empty()) all.emplace_back(owner, text);
    }
    std::string_view top() const { return all.empty() ? std::string_view{} : std::string_view(all.back().second); }

    std::vector<std::pair<std::string, std::string>> all; // Dono e texto; a última é a que se vê.
};

std::span<const NodeEntry> screenNodes();

}  // namespace venn
