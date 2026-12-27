#pragma once

#include <imgui.h>

namespace venn {
// Tarefa aberta no centro da janela.
enum class Space { Scene, Plan, Blueprint, Creatures, Test, Occurrences, Play };

struct Area {
    ImVec2 at{}, size{};
    bool contains(ImVec2 p) const {
        return p.x >= at.x && p.y >= at.y && p.x < at.x+size.x && p.y < at.y+size.y;
    }
    ImVec2 middle() const { return {at.x+size.x*.5f,at.y+size.y*.5f}; }
};

// Preferências lembradas entre sessões. Medidas em pixels com o texto a 100%.
struct Arrangement {
    float outlineWidth = 240, inspectorWidth = 304, creatureWidth = 560, drawerHeight = 250;
    bool outlineOpen = true, inspectorOpen = true, drawerOpen = false;
    int textSize = 0; // 100, 125 e 150%
    bool operator==(const Arrangement&) const = default;
};

// Lugares fixos da janela do editor, em pixels do ImGui. `arrange` roda no início de cada quadro;
// os painéis e a cena só leem as áreas. Uma área fechada tem largura ou altura zero.
struct Workspace : Arrangement {
    static constexpr float barHeight = 36, toolsHeight = 31, statusHeight = 25;
    // Divisórias arrastáveis entre a lista, o centro, a gaveta e o inspetor.
    struct Divider { Area area; bool vertical; };
    enum Edge { OutlineEdge, InspectorEdge, DrawerEdge, Edges };

    Space space = Space::Scene;
    // A cena 3D aberta ocupa o centro.
    bool scenic() const { return space == Space::Scene || space == Space::Occurrences || space == Space::Test; }
    bool clean = false;    // Só a cena, a barra e o estado.
    bool resizing = false; // Uma divisória está sendo arrastada.
    bool compact = false;  // Janela estreita: a lista e a gaveta abrem por cima do centro.
    Area bar, outline, tools, center, drawer, inspector, status;
    Area place, heading;   // Faixas no alto da lista (o lugar aberto) e do inspetor (o título).
    Area strip;            // Faixa que abre a lista na janela estreita.
    Divider dividers[Edges]{};

    // `scale` é o tamanho do texto em relação a 100%.
    void arrange(ImVec2 window, float scale);
    void drag(Edge edge, float pointer); // Leva a divisória até a posição do cursor.
    void restore();
    void load();
    bool remember(); // Grava as preferências que mudaram; falso se não conseguiu.

private:
    enum class Band { Compact, Medium, Wide } band = Band::Wide;
    bool dockedOutline = true, dockedDrawer = false; // Como estavam antes de a janela estreitar.
    float unit = 1;
    Arrangement written;
    Arrangement chosen() const;
    void limit();
};
} // namespace venn
