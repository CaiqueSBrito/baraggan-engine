#pragma once

#include <SDL3/SDL_scancode.h>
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
    {"brace", SDL_SCANCODE_Z, false, false, "Z Firmar mira", 6},
    {"fire", SDL_SCANCODE_RETURN, false, false, "Enter Disparar", 6},
    {"watch", SDL_SCANCODE_X, false, false, "X Vigília até o horário escolhido", 7},
    {"speed", SDL_SCANCODE_V, false, false, "V Velocidade", 7},
    {"earlier", SDL_SCANCODE_LEFTBRACKET, false, false, "[ / ] Ajustar horário", 7},
    {"later", SDL_SCANCODE_RIGHTBRACKET, false, false, nullptr, 7},
    {"rescue", SDL_SCANCODE_E, false, true, "Segure E para socorrer", 8},
    {"carry", SDL_SCANCODE_E, true, false, "Shift+E Carregar vítima", 8},
    {"settle", SDL_SCANCODE_G, false, false, "G Acomodar onde mira", 8},
    {"shelter", SDL_SCANCODE_G, true, false, "Shift+G F-1000", 8},
    {"cab", SDL_SCANCODE_E, false, false, "E Entrar / sair da cabine", 9},
    {"interact", SDL_SCANCODE_E, false, false, "E Interagir", 9},
    {"place-box", SDL_SCANCODE_E, false, false, "E apoia a caixa onde mirar", 9},
    {"clear-rubble", SDL_SCANCODE_E, false, false, "E retira escombro em repouso", 9},
    {"amplifier", SDL_SCANCODE_T, false, false, "T Painel do amplificador", 9},
    {"hammer", SDL_SCANCODE_H, false, false, "H Equipar martelo", 9},
    {"flashlight", SDL_SCANCODE_F, false, false, "F Lanterna", 9},
    {"drag", SDL_SCANCODE_G, false, true, "segure G para arrastar", 9},
};

constexpr const CaseAction* findAction(std::string_view id) {
    for (const auto& action : caseActions)
        if (id == action.id) return &action;
    return nullptr;
}
} // namespace venn
