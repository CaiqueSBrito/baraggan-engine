#pragma once

#include <imgui.h>

namespace venn {
// Tarefa aberta no centro da janela.
enum class Space { Scene, Plan, Blueprint, Creatures, Play };

struct Area {
    ImVec2 at{}, size{};
    bool contains(ImVec2 p) const {
        return p.x >= at.x && p.y >= at.y && p.x < at.x+size.x && p.y < at.y+size.y;
    }
    ImVec2 middle() const { return {at.x+size.x*.5f,at.y+size.y*.5f}; }
};

// Lugares fixos da janela do editor, em pixels do ImGui. `arrange` roda no início de cada quadro;
// os painéis e a cena só leem as áreas. Uma área fechada tem largura ou altura zero.
struct Workspace {
    static constexpr float barHeight = 44, toolsHeight = 36, drawerTab = 30, statusHeight = 28;
    // Preferências lembradas entre sessões.
    float outlineWidth = 280, inspectorWidth = 340, creatureWidth = 734, drawerHeight = 282;
    bool outlineOpen = true, inspectorOpen = true, drawerOpen = false;

    Space space = Space::Scene;
    bool clean = false; // Só a cena, a barra e o estado.
    Area bar, outline, tools, center, drawer, inspector, status;

    void arrange(ImVec2 window);
};
} // namespace venn
