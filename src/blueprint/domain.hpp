#pragma once

#include <nlohmann/json_fwd.hpp>

#include <glm/vec3.hpp>

#include <cstdint>
#include <string_view>

namespace venn {

struct Stance;
struct View;

// O que um sistema põe por cima do jogo agora. Com mais de um, vale o maior.
enum class Cover : std::uint8_t {
    None,
    Mark,   // Só desenha: as teclas e o mouse seguem com o jogo.
    Finder, // As teclas passam por ele; o mouse ainda olha em volta.
    Panel,  // As teclas e o mouse são dele, com cursor. O jogador não anda; o tempo corre.
    Pause,  // Painel com o jogo parado.
};

// Um sistema da cena com estado na partida, gravado em `mundo.<key>`. A cena o liga em Systems::domains.
struct Domain {
    virtual ~Domain() = default;
    virtual std::string_view key() const = 0;
    virtual void advance(float) {}                          // Tempo do jogo, já sem as pausas.
    virtual void translate(glm::vec3) {}                    // A base da cena mudou: soma o deslocamento às posições locais.
    virtual void save(nlohmann::json& out) const = 0;       // Nulo: nada a gravar.
    virtual void check(const nlohmann::json& in) const = 0; // std::invalid_argument com a causa; não muda nada.
    virtual void load(const nlohmann::json& in) = 0;        // Depois de `check`. Nulo: a partida não tinha o campo.

    // Abre ou fecha o painel deste nome. Falso: não é deste sistema.
    virtual bool panel(std::string_view, bool) { return false; }
    virtual bool shows(std::string_view) const { return false; } // O painel deste nome está aberto.
    virtual Cover cover() const { return Cover::None; }
    // A tecla apertada (SDL_Scancode), com Esc, de Cover::Finder em diante. Verdadeiro: ficou com ela.
    virtual bool key(int) { return false; }
    // O painel aberto já mostra esta fala do NPC: a legenda não a repete.
    virtual bool says(std::string_view /*npc*/, std::string_view /*speech*/) const { return false; }
    virtual void render(View&) {}         // Antes da interface: telas e imagens fora do quadro. Só com o jogo à vista.
    virtual void draw(const View&) {}     // ImGui com o quadro aberto e a vista desenhada; só com `cover`.
    virtual void stance(Stance&) const {} // O corpo e as mãos do jogador; cada sistema muda só o que é dele.
};

} // namespace venn
