#pragma once

#include "../gameplay/exploration.hpp"
#include "../world/navigation.hpp"
#include <SDL3/SDL_scancode.h>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

namespace venn {
class Case;
struct View;

// Joga uma ocorrência sozinho, com as entradas do jogador. Este cumpre as sem elenco: registra os vestígios do manifesto,
// salva, recebe uma única vez e recarrega. O módulo do projeto deriva o do elenco dele.
struct Pilot {
    explicit Pilot(unsigned fps) : step(1. / fps), fps_(fps) {}
    virtual ~Pilot() = default;
    Pilot(const Pilot&) = delete;
    Pilot& operator=(const Pilot&) = delete;
    const double step;
    Movement input(Case&, Exploration&, const Room&, View&);
    bool done() const { return done_; }
    const char* capture() const { return capture_; }
    std::function<void(SDL_Scancode)> release;
    std::function<void(SDL_Scancode)> press; // Como no teclado: passa pelas folhas e pelas regras.
    const char* stage() const { return label_; }        // Etapa em que o último quadro começou.
    bool flashlight() const { return flashlight_; }     // O roteiro apertou F neste quadro.

protected:
    virtual Movement play(Case&, Exploration&, const Room&, View&); // Um quadro do roteiro.
    virtual std::string situation(const Case&) const { return {}; } // O que juntar ao relato de uma falha.
    [[noreturn]] void fail(const char* reason, const Case&, const Exploration&, const View&) const;
    // Durações do roteiro original a 60 Hz. A resposta a uma tecla continua no quadro seguinte.
    unsigned frames(unsigned original) const { return (original * fps_ + 30) / 60; }
    static void look(View& view, glm::vec3 target);
    // Verdadeiro: chegou. Senão, `move` leva até lá.
    static bool walk(glm::vec2 current, glm::vec2 target, View& view, Movement& move, bool sprint = false);

    const unsigned fps_;
    const char* capture_ = nullptr;
    const char* label_ = "";
    bool flashlight_ = false, done_ = false;
    unsigned frame_{}, ticks_{}, waypoint_{}, attempts_{};
    int probe_ = 0; // Fase dentro da etapa.
    uint64_t revision_{};
    glm::vec2 savedPosition_{};

private:
    int waiting_ = 0; // Quadros à espera da dica do vestígio.
    std::optional<Route> route_; // Até o vestígio da vez.
};
} // namespace venn
