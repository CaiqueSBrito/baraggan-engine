#pragma once

#include "systems.hpp"

#include <SDL3/SDL_scancode.h>

#include <bitset>

namespace venn {

// A ação desta tecla em case_actions.hpp; nulo: nenhuma. Com Shift e sem linha própria, vale a da tecla sozinha: quem
// corre continua usando o E.
std::optional<ActionId> actionOf(SDL_Scancode key, bool shift);

// As ações do jogador para os blueprints. Ações na mesma tecla, com o mesmo Shift, são uma só.
class PlayerActions final : public Actions {
public:
    std::optional<ActionId> find(std::string_view id) const override;
    // A tecla da ação está apertada. Soltar só o Shift não a interrompe.
    bool held(ActionId action) const override;

    // Quem recebe as teclas anota aqui, venham do teclado, do controle ou do canal local.
    void press(SDL_Scancode key) { down_.set(key); taken_.reset(key); }
    void release(SDL_Scancode key) { down_.reset(key); taken_.reset(key); }
    // Interrompe o que estava segurado, menos `kept`. A tecla tomada continua tomada: o dedo ainda pode estar nela.
    void clear(SDL_Scancode kept = SDL_SCANCODE_UNKNOWN) {
        const bool keep = down_[kept];
        down_.reset();
        down_[kept] = keep;
    }
    // Uma regra ficou com a tecla: até a soltura, segurá-la não faz o de sempre.
    void take(SDL_Scancode key) { taken_.set(key); }
    bool taken(SDL_Scancode key) const { return taken_[key]; }

private:
    std::bitset<SDL_SCANCODE_COUNT> down_, taken_;
};

} // namespace venn
