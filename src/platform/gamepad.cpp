#include "gamepad.hpp"
#include "../app/settings.hpp"
#include "../animation/movement.hpp"

#include <SDL3/SDL.h>
#include <glm/geometric.hpp>
#include <imgui.h>
#include <imgui_internal.h> // Encerrar o campo em edição sem descartar o texto, como faria um clique fora.
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <numbers>
#include <string>
#include <string_view>
#include <unordered_map>

namespace venn {
namespace {
using enum PadButton;
constexpr std::size_t buttonCount = std::size_t(Count);
constexpr std::size_t at(PadButton b) { return std::size_t(b); }

constexpr float slack = .17f, rim = .96f;        // Folga do centro e onde o analógico já vale tudo.
constexpr float walkCurve = 1.f, lookCurve = 1.8f, cursorCurve = 1.7f;
constexpr glm::vec2 lookRate{3.f,1.9f};          // rad/s com o analógico no fim.
constexpr float steady = .45f;                   // Com a arma no ombro, o olhar gira mais devagar.
constexpr float cursorRate = 1.1f;               // Alturas de tela por segundo.
constexpr float scrollRate = 14.f;               // Linhas por segundo.
constexpr float noticed = .35f;                  // Inclinação que mostra que o controle está na mão.
constexpr Sint16 pulled = 16000, eased = 10000;  // Gatilho como botão, com histerese.
constexpr float repeatDelay = .4f, repeatStep = .09f, greetingSeconds = 8.f;
constexpr float jitter = 4.f; // Um mouse encostado na mesa não toma as dicas do controle.

constexpr ImU32 ink = IM_COL32(245,237,220,255), muted = IM_COL32(186,191,181,255);
constexpr ImU32 amber = IM_COL32(249,199,131,255), charcoal = IM_COL32(8,16,23,232);
constexpr ImU32 fine = IM_COL32(232,222,199,56), lit = IM_COL32(94,72,48,245);

PadButton mapped(Uint8 button) {
    switch (button) {
    case SDL_GAMEPAD_BUTTON_SOUTH: return A;
    case SDL_GAMEPAD_BUTTON_EAST: return B;
    case SDL_GAMEPAD_BUTTON_WEST: return X;
    case SDL_GAMEPAD_BUTTON_NORTH: return Y;
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return LB;
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return RB;
    case SDL_GAMEPAD_BUTTON_LEFT_STICK: return L3;
    case SDL_GAMEPAD_BUTTON_RIGHT_STICK: return R3;
    case SDL_GAMEPAD_BUTTON_BACK: return Back;
    case SDL_GAMEPAD_BUTTON_START: return Start;
    case SDL_GAMEPAD_BUTTON_DPAD_UP: return Up;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return Down;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return Left;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return Right;
    default: return Count;
    }
}

// A zona morta é radial: tirar a folga por eixo prenderia as diagonais.
glm::vec2 stick(SDL_Gamepad* pad, SDL_GamepadAxis x, SDL_GamepadAxis y, float curve) {
    const glm::vec2 v{SDL_GetGamepadAxis(pad,x)/32767.f,SDL_GetGamepadAxis(pad,y)/32767.f};
    const float tilt = glm::length(v);
    if (tilt <= slack) return {};
    return v/tilt*std::pow(std::min(1.f,(tilt-slack)/(rim-slack)),curve);
}

glm::vec2 stick(SDL_Gamepad* pad, SDL_GamepadAxis x, float curve) {
    return stick(pad,x,SDL_GamepadAxis(x+1),curve);
}

// Textos ----------------------------------------------------------------------------------------------------------

using Names = std::array<const char*,buttonCount>;
constexpr Names xbox{"A","B","X","Y","LB","RB","L3","R3","Back","Start",
                     "D-pad cima","D-pad baixo","D-pad esq.","D-pad dir.","LT","RT"};
constexpr Names playstation{"Cruz","Círculo","Quadrado","Triângulo","L1","R1","L3","R3","Share","Options",
                            "D-pad cima","D-pad baixo","D-pad esq.","D-pad dir.","L2","R2"};
constexpr Names nintendo{"B","A","Y","X","L","R","L3","R3","-","+",
                         "D-pad cima","D-pad baixo","D-pad esq.","D-pad dir.","ZL","ZR"};

Names namesOf(SDL_Gamepad* pad) {
    Names names = xbox;
    switch (SDL_GetGamepadType(pad)) {
    case SDL_GAMEPAD_TYPE_XBOXONE: names[at(Back)] = "View"; names[at(Start)] = "Menu"; break;
    case SDL_GAMEPAD_TYPE_PS3: names = playstation; names[at(Back)] = "Select"; names[at(Start)] = "Start"; break;
    case SDL_GAMEPAD_TYPE_PS4: names = playstation; break;
    case SDL_GAMEPAD_TYPE_PS5: names = playstation; names[at(Back)] = "Create"; break;
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO: case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
    case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT: case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR:
        names = nintendo; break;
    default: break;
    }
    // Quem inverte A e B no aparelho lê o que está escrito nele.
    constexpr const char* faces[]{nullptr,"A","B","X","Y","Cruz","Círculo","Quadrado","Triângulo"};
    constexpr SDL_GamepadButton places[]{SDL_GAMEPAD_BUTTON_SOUTH,SDL_GAMEPAD_BUTTON_EAST,
                                         SDL_GAMEPAD_BUTTON_WEST,SDL_GAMEPAD_BUTTON_NORTH};
    for (std::size_t i = 0; i < std::size(places); ++i) {
        const auto label = std::size_t(SDL_GetGamepadButtonLabel(pad,places[i]));
        if (label && label < std::size(faces)) names[i] = faces[label];
    }
    return names;
}

struct Hash {
    using is_transparent = void;
    std::size_t operator()(std::string_view s) const { return std::hash<std::string_view>{}(s); }
};
using Written = std::unordered_map<std::string,std::string,Hash,std::equal_to<>>;

// O que as dicas consultam; só o controle em uso escreve aqui.
struct Legend {
    bool active = false;
    const PadMap* map = nullptr;
    Names names = xbox;
    Written phrases, lists, own;
    std::string guide;
    void clear() { phrases.clear(); lists.clear(); own.clear(); guide.clear(); }
} legend;

const char* name(PadButton b) { return legend.names[at(b)]; }

struct Chord { SDL_Scancode key = SDL_SCANCODE_UNKNOWN; bool shift = false; };

Chord parse(std::string_view token) {
    Chord chord;
    if (token.starts_with("Shift+")) {
        chord.shift = true;
        token.remove_prefix(6);
    }
    if (token.size() == 1) {
        const char c = token[0];
        if (c >= 'A' && c <= 'Z') chord.key = SDL_Scancode(SDL_SCANCODE_A+(c-'A'));
        else if (c >= '1' && c <= '9') chord.key = SDL_Scancode(SDL_SCANCODE_1+(c-'1'));
        else if (c == '0') chord.key = SDL_SCANCODE_0;
        else if (c == ' ') chord.key = SDL_SCANCODE_LEFTBRACKET; // "[ ]" é o par de teclas do horário.
    } else if (token.size() == 2 && token[0] == 'F' && token[1] >= '1' && token[1] <= '9')
        chord.key = SDL_Scancode(SDL_SCANCODE_F1+(token[1]-'1'));
    else if (token == "Esc") chord.key = SDL_SCANCODE_ESCAPE;
    else if (token == "Tab") chord.key = SDL_SCANCODE_TAB;
    else if (token == "Enter") chord.key = SDL_SCANCODE_RETURN;
    return chord;
}

// Botão de uma tecla; vazio quando o controle não a tem. `brief` omite o nome da ação na roda.
std::string written(Chord chord, bool brief) {
    if (chord.key == SDL_SCANCODE_UNKNOWN || !legend.map) return {};
    for (const auto& b : legend.map->buttons) if (b.key == chord.key && b.shift == chord.shift) return name(b.button);
    if (chord.shift) return {};
    for (const auto& page : legend.map->wheel) for (const auto& choice : page.choices)
        if (choice.key == chord.key) return brief ? std::string(name(LB)) : std::string(name(LB))+": "+choice.label;
    if (chord.key == legend.map->aim) return name(LT);
    if (chord.key == SDL_SCANCODE_ESCAPE) return name(B);
    return {};
}

std::string translate(std::string_view text, bool list) {
    // Letras acentuadas são sempre 0xC3 e mais um byte; "·" e outros sinais usam outros prefixos.
    const auto letter = [&](std::size_t i) {
        const auto c = static_cast<unsigned char>(text[i]);
        return c < 0x80 ? std::isalnum(c) != 0 : c == 0xC3 || (i && static_cast<unsigned char>(text[i-1]) == 0xC3);
    };
    constexpr std::string_view dot = "·", arrow = "→";
    constexpr std::string_view verbs[]{"Segure","segure","Segurar","segurar","Solte","solte","Pressione","pressione"};
    std::string out;
    out.reserve(text.size()+32);
    std::string_view previous;
    bool opening = true; // Começo do texto ou de um trecho separado por "·".
    for (std::size_t i = 0; i < text.size();) {
        const auto rest = text.substr(i);
        if (rest[0] == '[') {
            const auto close = rest.find(']');
            const auto inner = close == rest.npos ? std::string_view{} : rest.substr(1,close-1);
            const auto button = inner == "WASD" ? std::string("LS") : written(parse(inner),false);
            if (!button.empty()) {
                out += '['+button+']';
                i += close+1;
                opening = false;
                previous = {};
                continue;
            }
        } else if (letter(i)) {
            std::size_t end = i;
            while (end < text.size() && (letter(end) || (text[end] == '+' && end+1 < text.size() && letter(end+1)))) ++end;
            const auto token = text.substr(i,end-i), after = text.substr(end);
            const bool alone = after.empty() || after.starts_with(" ·") || after.starts_with(" →") || after[0] == '\n';
            const bool single = token.size() == 1;
            const bool key = after.starts_with("-") ? false : !single ||
                (std::isalpha(static_cast<unsigned char>(token[0])) && std::ranges::contains(verbs,previous)) ||
                (opening && (list || (alone && std::isalpha(static_cast<unsigned char>(token[0])))));
            const auto button = key ? written(parse(token),list && !alone) : std::string{};
            if (button.empty()) out += token; else out += button;
            previous = token;
            opening = false;
            i = end;
            continue;
        }
        if (rest.starts_with(dot) || rest.starts_with(arrow) || rest[0] == '\n') opening = true;
        else if (rest[0] != ' ') opening = false;
        const std::size_t size = rest.starts_with(dot) ? dot.size() : rest.starts_with(arrow) ? arrow.size() : 1;
        out += rest.substr(0,size);
        i += size;
    }
    return out;
}

std::string expand(std::string_view text) {
    std::string out;
    while (!text.empty()) {
        const auto open = text.find('{'), close = open == text.npos ? text.npos : text.find('}',open);
        out += text.substr(0,close == text.npos ? text.size() : open);
        if (close == text.npos) break;
        const auto token = text.substr(open+1,close-open-1);
        const auto found = std::ranges::find(xbox,token,[](const char* s) { return std::string_view(s); });
        out += found == xbox.end() ? token : std::string_view(legend.names[std::size_t(found-xbox.begin())]);
        text.remove_prefix(close+1);
    }
    return out;
}

template<class F> const char* cached(Written& store, const char* text, F&& write) {
    auto found = store.find(std::string_view(text));
    if (found == store.end()) found = store.emplace(text,write(std::string_view(text))).first;
    return found->second.c_str();
}

// Teclado na tela, para notas e marcas do caderno.
constexpr std::array<std::array<const char*,12>,5> letters{{
    {"1","2","3","4","5","6","7","8","9","0","-","/"},
    {"q","w","e","r","t","y","u","i","o","p","á","ã"},
    {"a","s","d","f","g","h","j","k","l","ç","é","ê"},
    {"z","x","c","v","b","n","m","í","ó","ô","õ","ú"},
    {",",".","?","!",":",";","(",")","'","\"","à","â"},
}};

std::string cell(int row, int column, bool upper) {
    std::string text = letters[std::size_t(row)][std::size_t(column)];
    if (upper) {
        if (text.size() == 1) text[0] = char(std::toupper(static_cast<unsigned char>(text[0])));
        else text[1] = char(text[1]-0x20); // Na segunda metade do Latin-1, a maiúscula fica 32 antes.
    }
    return text;
}

void pill(ImDrawList& list, ImVec2 center, const char* text, ImU32 color, ImU32 fill = charcoal) {
    const ImVec2 size = ImGui::CalcTextSize(text);
    const ImVec2 low{center.x-size.x*.5f-9,center.y-size.y*.5f-5}, high{center.x+size.x*.5f+9,center.y+size.y*.5f+5};
    list.AddRectFilled(low,high,fill,4);
    list.AddRect(low,high,fine,4);
    list.AddText({low.x+9,low.y+5},color,text);
}
} // namespace

const char* padHint(const char* text) {
    return legend.active ? cached(legend.phrases,text,[](std::string_view s) { return translate(s,false); }) : text;
}

const char* padKeys(const char* text) {
    return legend.active ? cached(legend.lists,text,[](std::string_view s) { return translate(s,true); }) : text;
}

const char* padHint(const char* keyboard, const char* pad) {
    return legend.active ? cached(legend.own,pad,expand) : keyboard;
}

const char* padGuide() {
    if (!legend.active || !legend.map) return nullptr;
    auto& text = legend.guide;
    if (!text.empty()) return text.c_str();
    text = expand("LS Andar · RS Olhar · {L3} Correr · {B} Agachar");
    if (legend.map->aim != SDL_SCANCODE_UNKNOWN) text += std::string(" · ")+name(LT)+" Mirar (segure)";
    for (const auto& b : legend.map->buttons) text += std::string(" · ")+name(b.button)+' '+b.label;
    text += std::string("\nSegure ")+name(LB)+" e escolha com RS; "+name(RB)+" troca a página:";
    for (const auto& page : legend.map->wheel) {
        text += std::string("\n")+page.title+": ";
        for (std::size_t i = 0; i < page.choices.size(); ++i)
            text += (i ? std::string(" · ") : std::string())+page.choices[i].label;
    }
    return text.c_str();
}

float felt(float distance, float reach) { return std::clamp(1.f-distance/reach,0.f,1.f); }

// Aparelhos -------------------------------------------------------------------------------------------------------

Gamepad::~Gamepad() {
    calm();
    for (auto* pad : pads_) SDL_CloseGamepad(pad);
    if (started_) SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
    if (legend.map == &map_) legend = {};
}

void Gamepad::start(SDL_Window* window, const PadMap& map, bool onlyVirtual) {
    window_ = window;
    map_ = map;
    onlyVirtual_ = onlyVirtual;
    legend.map = &map_;
    legend.clear();
    if (started_) return;
    // Os já ligados chegam como eventos. Sem o subsistema, o jogo segue no teclado.
    started_ = SDL_InitSubSystem(SDL_INIT_GAMEPAD);
    if (!started_) std::fprintf(stderr,"Controle indisponível: %s\n",SDL_GetError());
    queue_.reserve(16);
}

void Gamepad::activate(bool on) {
    if (active_ == on) return;
    active_ = on;
    legend.active = on;
    if (on) greeting_ = greetingSeconds;
    else calm();
}

void Gamepad::select(SDL_Gamepad* pad) {
    if (pad == pad_) return;
    releaseAll();
    down_.fill(false);
    pad_ = pad;
    legend.clear();
    if (pad) legend.names = namesOf(pad);
}

void Gamepad::read(const SDL_Event& event) {
    switch (event.type) {
    case SDL_EVENT_GAMEPAD_ADDED:
        if (onlyVirtual_ && !SDL_IsJoystickVirtual(event.gdevice.which)) break;
        if (auto* pad = SDL_OpenGamepad(event.gdevice.which)) {
            pads_.push_back(pad);
            if (!pad_) select(pad);
        }
        break;
    case SDL_EVENT_GAMEPAD_REMOVED: {
        const auto gone = std::ranges::find(pads_,event.gdevice.which,SDL_GetGamepadID);
        if (gone == pads_.end()) break;
        auto* pad = *gone;
        pads_.erase(gone);
        if (pad == pad_) {
            select(pads_.empty() ? nullptr : pads_.front());
            activate(false);
        }
        SDL_CloseGamepad(pad);
        break;
    }
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP: {
        auto* pad = SDL_GetGamepadFromID(event.gbutton.which);
        const auto button = mapped(event.gbutton.button);
        if (!pad || button == Count || !std::ranges::contains(pads_,pad)) break;
        if (event.gbutton.down) {
            select(pad);
            press(button);
        } else if (pad == pad_) release(button);
        break;
    }
    case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
        const bool right = event.gaxis.axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER;
        if (!right && event.gaxis.axis != SDL_GAMEPAD_AXIS_LEFT_TRIGGER) {
            // Outro aparelho só assume com um movimento claro.
            if (std::abs(int(event.gaxis.value)) > 24000)
                if (auto* pad = SDL_GetGamepadFromID(event.gaxis.which); std::ranges::contains(pads_,pad)) select(pad);
            break;
        }
        auto* pad = SDL_GetGamepadFromID(event.gaxis.which);
        const auto button = right ? RT : LT;
        if (!pad || !std::ranges::contains(pads_,pad)) break;
        if (event.gaxis.value > pulled) {
            select(pad);
            if (!down_[at(button)]) press(button);
        } else if (pad == pad_ && event.gaxis.value < eased && down_[at(button)]) release(button);
        break;
    }
    case SDL_EVENT_WINDOW_FOCUS_LOST: releaseAll(); break;
    case SDL_EVENT_KEY_DOWN: case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_WHEEL: activate(false); break;
    case SDL_EVENT_MOUSE_MOTION:
        if (std::abs(event.motion.xrel)+std::abs(event.motion.yrel) > jitter) activate(false);
        break;
    default: break;
    }
}

// Botões ----------------------------------------------------------------------------------------------------------

void Gamepad::key(SDL_Scancode key, bool down, bool shift) {
    SDL_Event event{};
    event.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
    event.key.timestamp = SDL_GetTicksNS();
    event.key.windowID = SDL_GetWindowID(window_);
    event.key.scancode = key;
    event.key.key = SDL_GetKeyFromScancode(key,SDL_KMOD_NONE,false);
    event.key.mod = shift ? SDL_KMOD_LSHIFT : SDL_KMOD_NONE;
    event.key.down = down;
    queue_.push_back(event);
}

void Gamepad::click(PadButton button, int mouse) {
    held_[at(button)].mouse = mouse;
    ImGui::GetIO().AddMouseButtonEvent(mouse,true);
}

bool Gamepad::typing() const { return active_ && scene_.panel && ImGui::GetIO().WantTextInput; }

void Gamepad::type(PadButton button) {
    auto& io = ImGui::GetIO();
    const auto stroke = [&](ImGuiKey key) {
        io.AddKeyEvent(key,true);
        io.AddKeyEvent(key,false);
    };
    switch (button) {
    case A: io.AddInputCharactersUTF8(cell(row_,column_,upper_).c_str()); break;
    case X: stroke(ImGuiKey_Backspace); break;
    case Y: io.AddInputCharacter(' '); break;
    case LB: upper_ = !upper_; break;
    case B: finish_ = true; break;
    case Start: stroke(ImGuiKey_Enter); break;
    default: break;
    }
}

void Gamepad::step(PadButton button) {
    if (typing()) {
        constexpr int rows = int(letters.size()), columns = int(letters[0].size());
        row_ = (row_+(button == Down)-(button == Up)+rows)%rows;
        column_ = (column_+(button == Right)-(button == Left)+columns)%columns;
        return;
    }
    pointing_ = scene_.cursor;
    tap(button == Up ? SDL_SCANCODE_UP : button == Down ? SDL_SCANCODE_DOWN :
        button == Left ? SDL_SCANCODE_LEFT : SDL_SCANCODE_RIGHT);
}

void Gamepad::choose() {
    chosen_ = true;
    if (std::size_t(page_) >= map_.wheel.size() || choice_ < 0) return;
    const auto picked = map_.wheel[std::size_t(page_)].choices[std::size_t(choice_)].key;
    if (picked != SDL_SCANCODE_UNKNOWN) return tap(picked);
    SDL_Event event{};
    event.type = SDL_EVENT_QUIT;
    queue_.push_back(event);
}

void Gamepad::press(PadButton button) {
    down_[at(button)] = true;
    activate(true);
    if (scene_.idle) return;
    const auto hold = [&](SDL_Scancode code, bool shift = false) {
        held_[at(button)].key = code;
        key(code,true,shift);
    };
    if (wheel_) {
        const int pages = int(map_.wheel.size());
        if (button == A) choose();
        else if (button == B) wheel_ = false;
        else if (button == RB || button == Right || button == Left) {
            page_ = (page_+(button == Left ? pages-1 : 1))%pages;
            choice_ = -1;
        }
        return;
    }
    const bool directional = button == Up || button == Down || button == Left || button == Right;
    if (scene_.panel) {
        if (directional) {
            repeat_ = repeatDelay;
            return step(button);
        }
        if (typing() && button != RT && button != LT) return type(button);
        switch (button) {
        case A: return pointing_ ? click(button,0) : hold(SDL_SCANCODE_RETURN);
        case RT:
            // Sem cursor na tela, o primeiro toque só o mostra: clicar às cegas acertaria qualquer coisa.
            if (pointing_) click(button,0);
            pointing_ = true;
            return;
        case LT: if (pointing_) click(button,1); return;
        case B: return hold(scene_.close);
        case X: return hold(SDL_SCANCODE_E);
        case Y: return hold(SDL_SCANCODE_SPACE);
        case LB: return tap(SDL_SCANCODE_LEFT);
        case RB: return tap(SDL_SCANCODE_RIGHT);
        case Back: case Start: break;
        default: return;
        }
    } else if (scene_.viewfinder) {
        if (button == RT || button == A) return click(button,0);
        if (button == Up || button == Down) return ImGui::GetIO().AddMouseWheelEvent(0,button == Up ? 1.f : -1.f);
        if (button == B) return hold(SDL_SCANCODE_ESCAPE);
    }
    switch (button) {
    case LB:
        wheel_ = !map_.wheel.empty();
        chosen_ = false;
        page_ = 0; // Sempre a mesma primeira página, para a mão decorar o caminho.
        choice_ = -1;
        return;
    case B: crouch_ = !crouch_; sprint_ = false; return;
    case L3: sprint_ = !sprint_; crouch_ = false; return;
    case LT:
        if (map_.aim == SDL_SCANCODE_UNKNOWN) return;
        raised_ = true;
        if (!scene_.aiming) tap(map_.aim);
        return;
    default: break;
    }
    const PadBinding* found = nullptr;
    for (const auto& b : map_.buttons)
        if (b.button == button && (!b.laden || scene_.laden) && (!found || b.laden)) found = &b;
    if (found) hold(found->key,found->shift);
}

void Gamepad::release(PadButton button) {
    down_[at(button)] = false;
    auto& held = held_[at(button)];
    if (held.key != SDL_SCANCODE_UNKNOWN) key(held.key,false);
    if (held.mouse >= 0) ImGui::GetIO().AddMouseButtonEvent(held.mouse,false);
    held = {};
    if (button == LB && wheel_) {
        wheel_ = false;
        if (!chosen_ && !scene_.idle) choose();
    }
    if (button == LT && raised_) {
        raised_ = false;
        lowering_ = true;
    }
}

void Gamepad::releaseAll() {
    wheel_ = false;
    for (std::size_t i = 0; i < buttonCount; ++i) {
        // O estado físico fica: um gatilho ainda puxado não dispara de novo quando a janela volta.
        const bool down = down_[i];
        release(PadButton(i));
        down_[i] = down;
    }
    sprint_ = crouch_ = false;
    calm();
}

// Quadro ----------------------------------------------------------------------------------------------------------

void Gamepad::watch(const PadScene& scene) {
    if (scene.panel && !scene_.panel) {
        int width = 0, height = 0;
        SDL_GetWindowSize(window_,&width,&height);
        cursor_ = {width*.5f,height*.5f};
        pointing_ = scene.cursor;
        sprint_ = false;
    }
    scene_ = scene;
}

void Gamepad::begin(const PadScene& scene) {
    if (shifted_) {
        SDL_SetModState(SDL_GetModState() & ~SDL_KMOD_LSHIFT);
        shifted_ = false;
    }
    if (legend.phrases.size()+legend.lists.size() > 256) legend.clear(); // Frases com números não se acumulam.
    if (scene.panel) wheel_ = false;
    watch(scene);
    // Baixar a mira espera a simulação dizer se ela subiu: a tecla alterna.
    if (lowering_ && !scene.idle) {
        lowering_ = false;
        if (scene.aiming) tap(map_.aim);
    }
}

bool Gamepad::poll(SDL_Event& event, const PadScene& scene) {
    watch(scene);
    if (next_ < queue_.size()) {
        event = queue_[next_++];
        // A ocorrência lê o Shift do sistema ao executar a tecla, já na simulação deste quadro.
        if (event.type == SDL_EVENT_KEY_DOWN && event.key.mod & SDL_KMOD_LSHIFT && !(SDL_GetModState() & SDL_KMOD_LSHIFT)) {
            SDL_SetModState(SDL_GetModState() | SDL_KMOD_LSHIFT);
            shifted_ = true;
        }
        return true;
    }
    queue_.clear();
    next_ = 0;
    if (!SDL_PollEvent(&event)) return false;
    if (started_) read(event);
    return true;
}

glm::vec2 Gamepad::turn(float dt, float zoom, bool swapVehicleHorizontal) {
    if (!pad_) return {};
    const auto right = stick(pad_,SDL_GAMEPAD_AXIS_RIGHTX,lookCurve);
    const auto left = stick(pad_,SDL_GAMEPAD_AXIS_LEFTX,cursorCurve);
    if (std::max(glm::length(left),glm::length(stick(pad_,SDL_GAMEPAD_AXIS_RIGHTX,1.f))) > noticed) activate(true);
    if (active_) greeting_ = std::max(0.f,greeting_-dt);
    if (left == glm::vec2(0)) sprint_ = false;
    if (scene_.idle) return {};
    if (scene_.panel) {
        for (const auto button : {Up,Down,Left,Right}) if (down_[at(button)] && (repeat_ -= dt) <= 0) {
            repeat_ = repeatStep;
            step(button);
        }
        if (left != glm::vec2(0)) {
            int width = 0, height = 0;
            SDL_GetWindowSize(window_,&width,&height);
            cursor_ = glm::clamp(cursor_+left*(cursorRate*height*dt),glm::vec2(0),glm::vec2(width-1,height-1));
            pointing_ = true;
        }
        if (right != glm::vec2(0)) {
            ImGui::GetIO().AddMouseWheelEvent(-right.x*scrollRate*dt,-right.y*scrollRate*dt);
            pointing_ = true;
        }
        return {};
    }
    if (wheel_) {
        const auto way = stick(pad_,SDL_GAMEPAD_AXIS_RIGHTX,1.f);
        const auto count = map_.wheel[std::size_t(page_)].choices.size();
        // A escolha fica quando o polegar volta ao centro para soltar o botão.
        if (glm::length(way) > .5f && count) {
            constexpr float turn = 2*std::numbers::pi_v<float>;
            const float angle = std::atan2(way.x,-way.y);
            const int picked = int(std::lround((angle < 0 ? angle+turn : angle)/turn*float(count)))%int(count);
            if (picked != choice_) chosen_ = false;
            choice_ = picked;
        }
        return {};
    }
    const auto look = swapVehicleHorizontal ? stick(pad_,SDL_GAMEPAD_AXIS_LEFTX,SDL_GAMEPAD_AXIS_RIGHTY,lookCurve) : right;
    const glm::vec2 delta = look*lookRate*config_.sensitivity*(dt*(scene_.aiming ? steady : 1.f)/std::max(zoom,1.f));
    return config_.invertY ? glm::vec2(delta.x,-delta.y) : delta;
}

Gamepad::VehicleAnalog Gamepad::vehicle(const VehicleAxes& axes) const {
    if (!pad_ || scene_.idle || scene_.panel || scene_.viewfinder || wheel_) return {};
    const auto x = axes.steer == VehicleSteer::Right ? SDL_GAMEPAD_AXIS_RIGHTX : SDL_GAMEPAD_AXIS_LEFTX;
    const auto control = stick(pad_,x,SDL_GAMEPAD_AXIS_LEFTY,walkCurve);
    const float up = std::max(0.f,-control.y), down = std::max(0.f,control.y);
    const auto pull = [&](SDL_GamepadAxis axis) { return std::clamp(SDL_GetGamepadAxis(pad_,axis)/32767.f,0.f,1.f); };
    const auto pedal = [&](VehiclePedal binding, bool brake) {
        switch (binding) {
        case VehiclePedal::LeftTrigger: return pull(SDL_GAMEPAD_AXIS_LEFT_TRIGGER);
        case VehiclePedal::RightTrigger: return pull(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER);
        case VehiclePedal::StickUp: return up;
        case VehiclePedal::StickDown: return down;
        case VehiclePedal::Default:
            return brake ? std::max(down,pull(SDL_GAMEPAD_AXIS_LEFT_TRIGGER)) : std::max(up,pull(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER));
        }
        return 0.f;
    };
    return {axes.invertSteer ? -control.x : control.x,pedal(axes.throttle,false),pedal(axes.brake,true)};
}

void Gamepad::steer(Movement& movement) const {
    movement.crouch |= crouch_;
    if (!pad_ || scene_.idle || scene_.panel) return;
    if (movement.direction == glm::vec2(0)) {
        const auto left = stick(pad_,SDL_GAMEPAD_AXIS_LEFTX,walkCurve);
        movement.direction = {left.x,-left.y};
    }
    movement.sprint |= sprint_;
    movement.grab |= std::ranges::contains(held_,SDL_SCANCODE_G,&Held::key);
}

void Gamepad::setConfig(Config config) {
    config_.sensitivity = std::isfinite(config.sensitivity) ? std::clamp(config.sensitivity,.2f,3.f) : 1.f;
    config_.invertY = config.invertY;
    config_.vibration = config.vibration;
    if (!config_.vibration) calm();
}

void Gamepad::setMap(const PadMap& map) {
    map_ = map;
    wheel_ = false;
    page_ = 0;
    choice_ = -1;
    legend.map = &map_;
    legend.clear();
}

void Gamepad::rumble(float low, float high, float seconds) {
    if (!config_.vibration) return;
    const float strength = std::max(low,high);
    const auto now = SDL_GetTicksNS();
    if (!pad_ || !active_ || strength < .05f || (now < until_ && strength < strength_)) return;
    strength_ = strength;
    until_ = now+uint64_t(seconds*1e9f);
    SDL_RumbleGamepad(pad_,Uint16(65535*std::min(low,1.f)),Uint16(65535*std::min(high,1.f)),Uint32(1000*seconds));
}

void Gamepad::calm() {
    if (!until_) return;
    until_ = 0;
    if (pad_) SDL_RumbleGamepad(pad_,0,0,0);
}

// Tela ------------------------------------------------------------------------------------------------------------

void Gamepad::point() const {
    if (!started_) return;
    auto& io = ImGui::GetIO();
    io.MouseDrawCursor = active_ && scene_.panel && pointing_;
    if (io.MouseDrawCursor) io.AddMousePosEvent(cursor_.x,cursor_.y);
    // No visor não há cursor: o disparo não pode cair sobre uma janela.
    else if (active_ && scene_.viewfinder) io.AddMousePosEvent(io.DisplaySize.x*.5f,io.DisplaySize.y*.5f);
}

bool Gamepad::visible() const { return active_ && (wheel_ || scene_.panel || (greeting_ > 0 && !scene_.idle)); }

void Gamepad::draw() {
    if (finish_) {
        ImGui::ClearActiveID();
        finish_ = false;
    }
    if (!visible()) return;
    if (wheel_) drawWheel();
    if (typing()) drawKeyboard();
    drawLegend();
}

void Gamepad::drawWheel() const {
    auto& list = *ImGui::GetForegroundDrawList();
    const auto size = ImGui::GetIO().DisplaySize;
    const ImVec2 center{size.x*.5f,size.y*.46f};
    const float radius = std::min(size.x,size.y)*.27f;
    const auto& page = map_.wheel[std::size_t(page_)];
    list.AddCircleFilled(center,radius*.62f,charcoal,48);
    list.AddCircle(center,radius*.62f,fine,48);
    char title[96];
    std::snprintf(title,sizeof title,"%s  %d/%zu",page.title,page_+1,map_.wheel.size());
    const char* lines[]{title,padHint("","{RB} outra página"),padHint("","{A} usar"),padHint("","{B} cancelar")};
    const float step = ImGui::GetTextLineHeightWithSpacing();
    for (std::size_t i = 0; i < std::size(lines); ++i) {
        const float width = ImGui::CalcTextSize(lines[i]).x;
        list.AddText({center.x-width*.5f,center.y+(float(i)-2.f)*step},i ? muted : amber,lines[i]);
    }
    for (std::size_t i = 0; i < page.choices.size(); ++i) {
        const float angle = 2*std::numbers::pi_v<float>*float(i)/float(page.choices.size());
        const bool on = int(i) == choice_;
        // Os rótulos são largos: a roda abre mais para os lados.
        pill(list,{center.x+std::sin(angle)*radius*1.45f,center.y-std::cos(angle)*radius},page.choices[i].label,
             on ? amber : ink,on ? lit : charcoal);
    }
}

void Gamepad::drawKeyboard() const {
    auto& list = *ImGui::GetForegroundDrawList();
    const auto size = ImGui::GetIO().DisplaySize;
    constexpr float side = 34;
    const ImVec2 area{side*float(letters[0].size()),side*float(letters.size())};
    const ImVec2 low{(size.x-area.x)*.5f,size.y-area.y-54};
    list.AddRectFilled({low.x-8,low.y-8},{low.x+area.x+8,low.y+area.y+8},charcoal,4);
    list.AddRect({low.x-8,low.y-8},{low.x+area.x+8,low.y+area.y+8},fine,4);
    for (int r = 0; r < int(letters.size()); ++r) for (int c = 0; c < int(letters[0].size()); ++c) {
        const auto text = cell(r,c,upper_);
        const ImVec2 corner{low.x+side*float(c),low.y+side*float(r)}, width = ImGui::CalcTextSize(text.c_str());
        const bool on = r == row_ && c == column_;
        if (on) list.AddRectFilled(corner,{corner.x+side,corner.y+side},lit,3);
        list.AddText({corner.x+(side-width.x)*.5f,corner.y+(side-width.y)*.5f},on ? amber : ink,text.c_str());
    }
}

void Gamepad::drawLegend() const {
    const auto size = ImGui::GetIO().DisplaySize;
    auto& list = *ImGui::GetForegroundDrawList();
    if (scene_.panel) {
        const char* text = typing()
            ? padHint("","D-pad escolher · {A} escrever · {X} apagar · {Y} espaço · {LB} maiúsculas · {Start} Enter · {B} concluir")
            : pointing_ ? padHint("","LS cursor · {A} clicar · {LT} botão direito · RS rolar · {B} fechar")
                        : padHint("","D-pad navegar · {A} confirmar · LS cursor · {LB}/{RB} página · {B} fechar");
        pill(list,{size.x*.5f,size.y-18},text,amber);
        return;
    }
    if (wheel_ || greeting_ <= 0) return;
    std::string text = map_.wheel.empty() ? std::string{} : std::string(name(LB))+" Ações";
    for (const auto& b : map_.buttons) if (b.button == Back || b.button == Start)
        text += std::string(text.empty() ? "" : " · ")+name(b.button)+' '+b.label;
    if (!text.empty()) pill(list,{size.x*.5f,22},text.c_str(),amber);
}
} // namespace venn
