#pragma once

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_gamepad.h>
#include <glm/vec2.hpp>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

struct SDL_Window;

namespace venn {
struct Movement;
struct VehicleAxes;

enum class PadButton : uint8_t { A, B, X, Y, LB, RB, L3, R3, Back, Start, Up, Down, Left, Right, LT, RT, Count };

// O que cada botão faz: a tecla que o jogo já atende. Os dados são de quem chama e precisam durar mais que o controle.
// Analógicos, B (agachar), L3 (correr), LT (mirar) e LB (roda de ações) são do próprio módulo.
struct PadBinding {
    PadButton button;
    SDL_Scancode key;
    const char* label;
    bool shift = false;
    bool laden = false; // Vale só com os braços ocupados e, nesse caso, no lugar do outro uso do botão.
};
struct PadChoice { SDL_Scancode key; const char* label; }; // Sem tecla, fecha o jogo.
struct PadPage { const char* title; std::span<const PadChoice> choices; };
struct PadMap {
    std::span<const PadBinding> buttons;
    std::span<const PadPage> wheel;
    SDL_Scancode aim = SDL_SCANCODE_UNKNOWN; // Tecla que alterna a mira; o gatilho a segura.
};

// O que está em jogo neste quadro; decide o que os botões significam.
struct PadScene {
    bool idle = false;       // Ninguém joga agora: só a soltura chega.
    bool panel = false;      // Painel com cursor.
    bool cursor = false;     // O painel não atende ao teclado: só o cursor o opera.
    bool viewfinder = false; // Visor de foto: o gatilho é o disparador.
    bool aiming = false, laden = false;
    SDL_Scancode close = SDL_SCANCODE_ESCAPE; // Tecla que fecha o painel.
};

// Traduz o controle em teclas de SDL e em ponteiro do ImGui: o jogo não sabe de onde veio a entrada.
class Gamepad {
public:
    struct Config { float sensitivity = 1.f; bool invertY = false, vibration = true; };
    ~Gamepad();
    // `onlyVirtual` ignora os aparelhos ligados na máquina.
    void start(SDL_Window* window, const PadMap& map, bool onlyVirtual = false);
    void setConfig(Config config);
    void setMap(const PadMap& map);
    // Uma vez por quadro, antes dos eventos.
    void begin(const PadScene& scene);
    // No lugar de SDL_PollEvent: devolve também as teclas que o controle apertou ou soltou.
    bool poll(SDL_Event& event, const PadScene& scene);
    // Analógicos do quadro. Devolve quanto virar o olhar, em radianos: direita e baixo.
    glm::vec2 turn(float dt, float zoom, bool swapVehicleHorizontal);
    void steer(Movement& movement) const; // Soma-se ao teclado, que tem preferência.
    struct VehicleAnalog { float steer{}, throttle{}, brake{}; };
    VehicleAnalog vehicle(const VehicleAxes& axes) const;
    // Vibração curta, de 0 a 1 por motor; a mais forte em curso prevalece.
    void rumble(float low, float high, float seconds);
    void calm();
    void point() const; // Depois do NewFrame da plataforma, antes do NewFrame do ImGui.
    void draw();
    bool visible() const; // Tem algo próprio a desenhar.
    bool active() const { return active_; } // A última entrada veio do controle.

private:
    struct Held { SDL_Scancode key = SDL_SCANCODE_UNKNOWN; int mouse = -1; };
    void watch(const PadScene& scene); // O painel abre no meio dos eventos: todo quadro novo de cena passa por aqui.
    void read(const SDL_Event& event);
    void select(SDL_Gamepad* pad);
    void activate(bool on);
    void press(PadButton button);
    void release(PadButton button);
    void releaseAll();
    void step(PadButton button); // Direcional num painel; repete enquanto segurado.
    void key(SDL_Scancode key, bool down, bool shift = false);
    void tap(SDL_Scancode key) { this->key(key,true); this->key(key,false); }
    void click(PadButton button, int mouse);
    void choose();
    void type(PadButton button);
    bool typing() const;
    void drawWheel() const;
    void drawKeyboard() const;
    void drawLegend() const;

    SDL_Window* window_ = nullptr;
    PadMap map_;
    Config config_{};
    bool started_ = false, onlyVirtual_ = false, active_ = false;
    std::vector<SDL_Gamepad*> pads_;
    SDL_Gamepad* pad_ = nullptr; // O último usado.
    std::vector<SDL_Event> queue_;
    std::size_t next_ = 0;
    PadScene scene_;
    std::array<bool,std::size_t(PadButton::Count)> down_{};
    std::array<Held,std::size_t(PadButton::Count)> held_{};
    bool shifted_ = false;                  // Shift emprestado até o quadro seguinte.
    bool raised_ = false, lowering_ = false; // Mira pedida pelo gatilho e a caminho de baixar.
    bool sprint_ = false, crouch_ = false;
    bool wheel_ = false, chosen_ = false;
    int page_ = 0, choice_ = -1;
    glm::vec2 cursor_{};
    bool pointing_ = false; // No painel, o cursor foi usado por último; senão, o direcional.
    int row_ = 1, column_ = 0;
    bool upper_ = false, finish_ = false;
    float repeat_ = 0, greeting_ = 0;
    float strength_ = 0;
    uint64_t until_ = 0;
};

// Quanto se sente a `distance` metros, de 1 a 0 em `reach`.
float felt(float distance, float reach);

// Textos de tela. Com o controle em uso, trocam a tecla pelo botão; senão, devolvem o próprio texto.
// O ponteiro vale até o quadro seguinte.
const char* padHint(const char* text);     // Frases: só o que não se confunde com palavra, como [E], F5 ou "Segure E".
const char* padKeys(const char* text); // Listas de teclas: "E Desembarcar · F6 Relatório".
// Texto próprio para o controle, com botões entre chaves: "{A} clicar".
const char* padHint(const char* keyboard, const char* pad);
// Todos os comandos do controle; nulo com o teclado em uso.
const char* padGuide();
} // namespace venn
