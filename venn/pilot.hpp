#pragma once

#include "exploration.hpp"
#include <SDL3/SDL_scancode.h>
#include <array>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace venn {
class Case;
struct View;

struct Pilot {
    Movement input(Case&, Exploration&, const Room&, View&);
    bool done() const;
    const char* capture() const;
    std::function<void(SDL_Scancode)> release;
    std::function<void(SDL_Scancode)> press; // Como no teclado: passa pelas folhas e pelas regras.
    const char* stage() const;  // Etapa em que o último quadro começou.
    bool flashlight() const;    // O roteiro apertou F neste quadro.

private:
    enum class Stage {
 Cabin, Exit, Tailgate, Stock, Front, Probe, Knock, Enter, Interview, Evacuate, Reopen, Climb, Collect,
        Save, Breach, Change, Restore, Return, Place, Sound, Shoot, Pay, Balance, Close, End
    };

    Movement inspect(Case&, Exploration&, View&);
    void next(Stage, const char* capture = nullptr);

 // Estado da etapa Stock: item atual, fase dentro dele, passo final e a mão e o equipado de antes do J.
 std::size_t stockItem_ = 0;
 int stockPhase_ = 0, stockTail_ = 0;
 static constexpr std::array<std::string_view, 7> stocked{"camera","sensor","gravador","microfone","uv","termica","kit_amostras"};
 std::array<int, stocked.size()> handBefore_{};
 std::string equippedBefore_;
 // Etapa Probe: fase da prova (0 caçamba longe; 1 a 3 armadilha), a direção da parede onde a armadilha foi armada
 // e a próxima direção candidata à segunda recusa.
 int waiting_ = 0; // Quadros à espera da dica do vestígio.
 int probe_ = 0, wallTry_ = 0;
 glm::vec3 trapWall_{};
    [[noreturn]] void fail(const char*, const Case&, const Exploration&, const View&) const;
    bool clearShot(const Case&, const Exploration&, glm::vec3 eye, glm::vec3 point) const;
    bool aimPlacement(const Case&, const Exploration&, View&) const;
 bool aimWall(const Exploration&, View&, glm::vec3 avoid) const;

    Stage stage_ = Stage::Cabin;
    const char* capture_ = nullptr;
    const char* label_ = "";
    bool flashlight_ = false;
    unsigned talk_{}; // Quadros da conversa em curso.
    unsigned frame_{}, ticks_{}, waypoint_{}, attempts_{};
    uint64_t revision_{};
    glm::vec2 savedPosition_{};
    glm::vec3 savedForward_{}, savedAmplifier_{};
    std::string speaker_; // Caixa usada no roteiro.
    int wall_{};
    std::size_t originalBodies_{}, brokenBodies_{};
    int savedLoaded_{}, shotLoaded_{};
    float frozen_{}; // Progresso do socorro congelado ao soltar E.
    int supply_{};   // Estoque clinico antes de cada etapa do tratamento.
    std::size_t detour_{}; // Pontos vencidos entre a chegada e a porta, na inspeção por vestígios.
};
} // namespace venn
