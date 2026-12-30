#pragma once

#include <nlohmann/json.hpp>
#include <string>

namespace venn {

// Ações do jogador no inspetor. Trabalha numa cópia de `studio.actions` (id -> campos) e devolve se mudou e se o gesto
// acabou; o Editor grava no rascunho e refaz o Studio.
class ActionsPanel {
public:
    bool draw(nlohmann::json& actions, bool& ended);

private:
    std::string chosen; // Ação aberta nos campos; vazio sem ações.
};

} // namespace venn
