#pragma once

#include "case_actions.hpp"
#include "../blueprint/systems.hpp"

#include <SDL3/SDL_scancode.h>
#include <nlohmann/json_fwd.hpp>

#include <bitset>
#include <deque>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace venn {

// As ações do jogador para os blueprints: as de case_actions.hpp, com as trocas e as novas do projeto por cima.
// Ações na mesma tecla, com o mesmo Shift, são uma só.
class PlayerActions final : public Actions {
public:
    // Teclas e botões que um projeto pode dar a uma ação. As mesmas de scene/player_actions.py.
    static constexpr const char* keys[]{
        "B", "C", "E", "F", "G", "H", "I", "J", "K", "L", "M", "N", "O", "P", "Q", "R", "T", "U", "V", "X", "Y", "Z",
        "0", "1", "2", "3", "4", "5", "6", "7", "8", "9", "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "Tab", "Enter",
    };
    static constexpr std::pair<const char*, PadButton> buttons[]{
        {"X", PadButton::X}, {"R3", PadButton::R3}, {"RT", PadButton::RT}, {"Cima", PadButton::Up}, {"Baixo", PadButton::Down},
        {"Esquerda", PadButton::Left}, {"Direita", PadButton::Right}, {"Voltar", PadButton::Back},
    };
    static SDL_Scancode keyNamed(std::string_view name); // De `keys`.
    static const char* keyName(SDL_Scancode key);        // Como o guia a escreve; vazio se nenhuma ação a usa.
    // O jogo as atende sem regra nenhuma, cada uma na sua tecla; o guia as mostra sempre.
    static bool native(std::string_view id) { return id == "interact" || id == "flashlight" || id == "drag"; }

    PlayerActions() { adopt(nullptr); }

    // A partida que começa: `studio.actions` e as ações que os blueprints dela pedem, de Room::blueprints. Nulo: numa
    // ocorrência ou sem blueprint, valem só as de fábrica.
    void adopt(const nlohmann::json* blueprints);
    const CaseAction* named(std::string_view id) const; // Vale até o próximo `adopt`.
    static ActionId idOf(SDL_Scancode key, bool shift) { return ActionId(std::uint16_t(key | (shift ? shifted : 0))); }
    // A ação desta tecla; nulo: nenhuma. Com Shift e sem linha própria, vale a da tecla sozinha: quem corre continua
    // usando o E.
    std::optional<ActionId> at(SDL_Scancode key, bool shift) const;
    // `base` com as ações desta partida: as frequentes nos botões, o resto na roda. Vale até o próximo `adopt`.
    PadMap pad(const PadMap& base);

    std::optional<ActionId> find(std::string_view id) const override;
    // A tecla da ação está apertada. Soltar só o Shift não a interrompe.
    bool held(ActionId action) const override;
    std::string_view label(std::string_view id) const override;
    std::string key(std::string_view id) const override;
    std::string guide() const override;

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
    static constexpr std::uint16_t shifted = 1u << 15;
    static_assert(SDL_SCANCODE_COUNT <= shifted);

    // O que um botão ou a roda mostra de cada ação; o lugar é o da de fábrica, se o projeto não escolheu outro.
    struct Place { std::optional<PadButton> button; const char* name; bool asked, laden; };
    const char* keep(std::string text);

    std::vector<CaseAction> table_;
    std::vector<Place> places_; // Uma por linha de `table_`.
    std::deque<std::string> texts_;
    std::vector<PadBinding> buttons_;
    std::vector<PadChoice> choices_;
    std::vector<PadPage> pages_;
    std::bitset<SDL_SCANCODE_COUNT> down_, taken_;
};

} // namespace venn
