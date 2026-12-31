#pragma once

#include "../platform/gamepad.hpp"
#include <SDL3/SDL_scancode.h>
#include <algorithm>
#include <string_view>

namespace venn {
// Ações do caso por nome. O guia, o controle local e os cenários leem esta tabela; mantenha uma ação por linha.
// `label` é o texto do guia e `line`, a linha em que ele aparece. Sem texto, a ação divide o rótulo da anterior.
struct CaseAction { const char* id; SDL_Scancode key; bool shift, hold; const char* label; int line; };

inline constexpr CaseAction caseActions[]{
    {"notebook", SDL_SCANCODE_N, false, false, "N Caderno", 1},
    {"inventory", SDL_SCANCODE_TAB, false, false, "Tab Inventário", 1},
    {"clinic", SDL_SCANCODE_I, false, false, "I Clínica", 1},
    {"guide", SDL_SCANCODE_F1, false, false, "F1 Guia", 1},
    {"report", SDL_SCANCODE_F6, false, false, "F6 Relatório", 1},
    {"leave", SDL_SCANCODE_F7, false, false, "F7 Sair da propriedade", 1},
    {"save", SDL_SCANCODE_F5, false, false, "F5 Salvar", 1},
    {"load", SDL_SCANCODE_F9, false, false, "F9 Carregar", 1},
    {"talk", SDL_SCANCODE_E, false, false, "E Bater / conversar / receber", 2},
    {"collect", SDL_SCANCODE_O, false, false, "O Coletar vestígio", 2},
    {"supply", SDL_SCANCODE_J, false, false, "J Kit na caçamba", 2},
    {"shotgun", SDL_SCANCODE_0, false, false, "0 Espingarda", 3},
    {"install", SDL_SCANCODE_P, false, false, "P Instalar / recolher câmera ou sensor", 3},
    {"lock", SDL_SCANCODE_L, false, false, "L Trancar / destrancar porta mirada", 4},
    {"seal", SDL_SCANCODE_Y, false, false, "Y Vedar fresta / armar armadilha na parede", 4},
    {"breaker", SDL_SCANCODE_B, false, false, "B Disjuntor", 4},
    {"feedback", SDL_SCANCODE_Q, false, false, "Q Microfonia", 4},
    {"evacuate", SDL_SCANCODE_K, false, false, "K Pedir evacuação", 5},
    {"monitor", SDL_SCANCODE_M, false, false, "M Monitor de câmeras", 5},
    {"photo", SDL_SCANCODE_C, false, false, "C Foto", 5},
    {"reload", SDL_SCANCODE_R, false, false, "R Recarregar", 6},
    {"brace", SDL_SCANCODE_Z, false, false, "Z ou segure o botão direito para mirar", 6},
    {"fire", SDL_SCANCODE_RETURN, false, false, "Enter ou clique esquerdo para disparar", 6},
    {"clock", SDL_SCANCODE_U, false, false, "U Relógio e despertador", 7},
    {"watch", SDL_SCANCODE_X, false, false, "X Vigília até o horário escolhido", 7},
    {"speed", SDL_SCANCODE_V, false, false, "V Velocidade", 7},
    {"earlier", SDL_SCANCODE_LEFTBRACKET, false, false, "[ / ] Ajustar horário", 7},
    {"later", SDL_SCANCODE_RIGHTBRACKET, false, false, nullptr, 7},
    {"rescue", SDL_SCANCODE_E, false, true, "Segure E para socorrer", 8},
    {"carry", SDL_SCANCODE_E, true, false, "Shift+E Carregar vítima", 8},
    {"settle", SDL_SCANCODE_G, false, false, "G Acomodar onde mira", 8},
    {"shelter", SDL_SCANCODE_G, true, false, "Shift+G Abrigo", 8},
    {"cab", SDL_SCANCODE_E, false, false, "E Entrar / sair da cabine", 9},
    {"interact", SDL_SCANCODE_E, false, false, "E Interagir", 9},
    {"place-box", SDL_SCANCODE_E, false, false, "E apoia a caixa onde mirar", 9},
    {"clear-rubble", SDL_SCANCODE_E, false, false, "E retira escombro em repouso", 9},
    {"amplifier", SDL_SCANCODE_T, false, false, "T Painel do amplificador", 9},
    {"hammer", SDL_SCANCODE_H, false, false, "H Equipar martelo", 9},
    {"flashlight", SDL_SCANCODE_F, false, false, "F Lanterna", 9},
    {"drag", SDL_SCANCODE_G, false, true, "segure G para arrastar", 9},
    // No veículo (gameplay/driving.hpp): valem dentro dele ou junto dele e dividem a tecla com as ações a pé.
    {"accelerate", SDL_SCANCODE_W, false, true, "W / S Acelerar e frear (parado, S de novo: ré)", 10},
    {"brake", SDL_SCANCODE_S, false, true, nullptr, 10},
    {"steer-left", SDL_SCANCODE_A, false, true, "A / D Esterçar", 10},
    {"steer-right", SDL_SCANCODE_D, false, true, nullptr, 10},
    {"handbrake", SDL_SCANCODE_SPACE, false, true, "Espaço Freio de mão", 10},
    {"horn", SDL_SCANCODE_H, false, true, "segure H para buzinar", 10},
    {"ignition", SDL_SCANCODE_R, false, false, "R Ligar / desligar", 11},
    {"headlights", SDL_SCANCODE_L, false, false, "L Faróis", 11},
    {"camera-view", SDL_SCANCODE_Z, false, false, "Z Câmera", 11},
    {"wipers", SDL_SCANCODE_Q, false, false, "Q Limpadores", 11},
    {"hazard", SDL_SCANCODE_Y, false, false, "Y Pisca-alerta", 11},
    {"radio", SDL_SCANCODE_T, false, false, "T Rádio", 11},
    {"cabin-rest", SDL_SCANCODE_F12, false, false, "F12 Descansar / encerrar descanso", 12},
    {"recover", SDL_SCANCODE_B, false, false, "B Desvirar o veículo", 12},
    {"load-creature", SDL_SCANCODE_G, false, false, "G Embarcar / descarregar criatura", 12},
    {"shift-down", SDL_SCANCODE_O, false, false, "O / P Marchas", 12},
    {"shift-up", SDL_SCANCODE_P, false, false, nullptr, 12},
};

constexpr const CaseAction* findAction(std::string_view id) {
    for (const auto& action : caseActions)
        if (id == action.id) return &action;
    return nullptr;
}

// As mesmas ações no controle: as frequentes têm botão; as demais ficam na roda, aberta com LB.
inline constexpr PadBinding casePadButtons[]{
    {PadButton::A, SDL_SCANCODE_E, "Interagir (segure para socorrer)"},
    {PadButton::X, SDL_SCANCODE_R, "Recarregar"},
    {PadButton::Y, SDL_SCANCODE_F, "Lanterna"},
    {PadButton::RB, SDL_SCANCODE_G, "Arrastar (segure) ou pôr no chão"},
    {PadButton::R3, SDL_SCANCODE_E, "Carregar", true},
    {PadButton::R3, SDL_SCANCODE_G, "Acomodar quem carrega", true, true},
    {PadButton::RT, SDL_SCANCODE_RETURN, "Disparar"},
    {PadButton::Up, SDL_SCANCODE_O, "Coletar vestígio"},
    {PadButton::Down, SDL_SCANCODE_P, "Instalar ou recolher"},
    {PadButton::Left, SDL_SCANCODE_C, "Foto"},
    {PadButton::Right, SDL_SCANCODE_M, "Monitor"},
    {PadButton::Back, SDL_SCANCODE_N, "Caderno"},
    {PadButton::Start, SDL_SCANCODE_PAUSE, "Pausa"},
};
inline constexpr PadChoice casePadGear[]{
    {SDL_SCANCODE_TAB, "Inventário"}, {SDL_SCANCODE_0, "Espingarda"}, {SDL_SCANCODE_J, "Kit"}, {SDL_SCANCODE_Y, "Vedar / armadilha"},
    {SDL_SCANCODE_H, "Martelo"}, {SDL_SCANCODE_F3, "Aparelhos"}, {SDL_SCANCODE_T, "Amplificador"},
    {SDL_SCANCODE_Q, "Microfonia"}, {SDL_SCANCODE_I, "Clínica"},
};
inline constexpr PadChoice casePadHouse[]{
    {SDL_SCANCODE_X, "Vigiar"}, {SDL_SCANCODE_V, "Velocidade"}, {SDL_SCANCODE_RIGHTBRACKET, "Horário +"},
    {SDL_SCANCODE_LEFTBRACKET, "Horário -"}, {SDL_SCANCODE_L, "Trancar porta"}, {SDL_SCANCODE_B, "Disjuntor"},
    {SDL_SCANCODE_K, "Evacuar"}, {SDL_SCANCODE_U, "Relógio"},
};
inline constexpr PadChoice casePadSystem[]{
    {SDL_SCANCODE_F1, "Guia"}, {SDL_SCANCODE_F6, "Relatório"}, {SDL_SCANCODE_F5, "Salvar"},
    {SDL_SCANCODE_F9, "Carregar"}, {SDL_SCANCODE_F2, "Pular instruções"}, {SDL_SCANCODE_F4, "Contratos"},
    {SDL_SCANCODE_F7, "Sair da propriedade"}, {SDL_SCANCODE_UNKNOWN, "Fechar o jogo"},
};
inline constexpr PadChoice casePadDriving[]{
    {SDL_SCANCODE_W, "Acelerar"}, {SDL_SCANCODE_S, "Frear e ré"}, {SDL_SCANCODE_A, "Esterçar à esquerda"},
    {SDL_SCANCODE_D, "Esterçar à direita"}, {SDL_SCANCODE_SPACE, "Freio de mão"},
    {SDL_SCANCODE_F12, "Descansar"},
};
inline constexpr PadPage casePadWheel[]{
    {"Equipamento", casePadGear}, {"Casa e vigília", casePadHouse}, {"Ocorrência", casePadSystem}, {"Direção", casePadDriving},
};
inline constexpr PadMap casePad{casePadButtons, casePadWheel, SDL_SCANCODE_Z};

// Ao volante: os gatilhos aceleram e freiam na medida do curso e o analógico esquerdo esterça.
inline constexpr PadBinding drivePadButtons[]{
    {PadButton::A, SDL_SCANCODE_E, "Sair do veículo"},
    {PadButton::X, SDL_SCANCODE_R, "Ligar / desligar"},
    {PadButton::Y, SDL_SCANCODE_L, "Faróis"},
    {PadButton::RB, SDL_SCANCODE_SPACE, "Freio de mão (segure)"},
    {PadButton::R3, SDL_SCANCODE_Z, "Câmera"},
    {PadButton::Up, SDL_SCANCODE_Q, "Limpadores"},
    {PadButton::Down, SDL_SCANCODE_H, "Buzina (segure)"},
    {PadButton::Left, SDL_SCANCODE_O, "Marcha abaixo"},
    {PadButton::Right, SDL_SCANCODE_P, "Marcha acima"},
    {PadButton::Back, SDL_SCANCODE_N, "Caderno"},
    {PadButton::Start, SDL_SCANCODE_PAUSE, "Pausa"},
};
inline constexpr PadChoice drivePadCab[]{
    {SDL_SCANCODE_T, "Rádio"}, {SDL_SCANCODE_Y, "Pisca-alerta"}, {SDL_SCANCODE_B, "Desvirar"},
    {SDL_SCANCODE_M, "Monitor"}, {SDL_SCANCODE_C, "Foto"}, {SDL_SCANCODE_X, "Vigiar"}, {SDL_SCANCODE_V, "Velocidade"},
    {SDL_SCANCODE_F12, "Descansar"},
};
inline constexpr PadPage drivePadWheel[]{{"Cabine", drivePadCab}, {"Ocorrência", casePadSystem}};
inline constexpr PadMap drivePad{drivePadButtons, drivePadWheel, SDL_SCANCODE_UNKNOWN};

// Ação nova na tabela de cima precisa de um lugar no controle.
static_assert(std::ranges::all_of(caseActions, [](const CaseAction& action) {
    return action.key == casePad.aim ||
           std::ranges::any_of(casePad.buttons, [&](const PadBinding& b) { return b.key == action.key && b.shift == action.shift; }) ||
           std::ranges::any_of(casePad.wheel, [&](const PadPage& page) {
               return std::ranges::contains(page.choices, action.key, &PadChoice::key); });
}));
} // namespace venn
