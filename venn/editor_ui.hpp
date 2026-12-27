#pragma once

#include "workspace.hpp"
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <initializer_list>

namespace venn::ui {
constexpr ImVec4 amber{.95f,.74f,.47f,1};
constexpr ImVec4 warning{1,.59f,.46f,1};
constexpr ImGuiWindowFlags fixed = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
    ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing;

// Medida pensada para o texto a 100% (15 px), na escala do texto atual.
inline float px(float v) { return v*ImGui::GetFontSize()/15.f; }

// Mesma ordem de MODES em scene/render.py. Falta a última, `structure`, que exige um arquivo.
inline constexpr const char* debugViews[] = {
    "Cena final","Normais","Cor da superfície","Rugosidade","Profundidade","Sombras","Luz indireta","Reflexos",
    "Pixels repetidos","Visibilidade","Nível de detalhe","Colisão",
};

// Janela fixa numa área da moldura; termina com ImGui::End.
inline void panel(const Area& area, const char* name, ImVec2 padding) {
    ImGui::SetNextWindowPos(area.at);
    ImGui::SetNextWindowSize(area.size);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,padding);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize,{1,1});
    ImGui::Begin(name,nullptr,fixed | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar(2);
}

inline ImVec2 centered(const Area& area) { // Uma linha de botões no meio da altura.
    return {px(12),std::max(0.f,(area.size.y-ImGui::GetFrameHeight())*.5f)};
}

inline float buttonWidth(const char* text) {
    return ImGui::CalcTextSize(text,nullptr,true).x+2*ImGui::GetStyle().FramePadding.x;
}

// Seta de voltar (ou avançar, espelhada) em torno de `middle`.
inline void turnIcon(ImDrawList& list, ImVec2 middle, float radius, ImU32 color, bool forward = false) {
    const float side = forward ? -1.f : 1.f;
    for (int k = 0; k <= 12; ++k) {
        const float a = -2.5f+4.3f*float(k)/12.f;
        list.PathLineTo({middle.x+side*radius*std::cos(a),middle.y+radius*std::sin(a)});
    }
    list.PathStroke(color,0,radius*.28f);
    const ImVec2 tip{middle.x-side*radius*.8f,middle.y-radius*.6f};
    const ImVec2 up{tip.x-side*radius*.35f,tip.y-radius*.75f}, low{tip.x-side*radius*.25f,tip.y+radius*.55f},
                 far{tip.x+side*radius*.75f,tip.y+radius*.1f};
    forward ? list.AddTriangleFilled(up,low,far,color) : list.AddTriangleFilled(up,far,low,color);
}

// Rótulo de um campo; o próximo item fica na coluna comum e ocupa o resto da largura.
// Com `changed`, mostra o botão que devolve o valor salvo; verdadeiro quando ele é usado.
inline bool label(const char* text, bool changed = false) {
    const float column = px(112), side = ImGui::GetTextLineHeight();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(text);
    bool back = false;
    if (changed) {
        ImGui::SameLine(column-side-px(5));
        ImGui::PushID(text);
        back = ImGui::InvisibleButton("##voltar",{side,ImGui::GetFrameHeight()});
        ImGui::PopID();
        const ImVec2 low = ImGui::GetItemRectMin(), high = ImGui::GetItemRectMax();
        turnIcon(*ImGui::GetWindowDrawList(),{(low.x+high.x)*.5f,(low.y+high.y)*.5f},side*.32f,
                 ImGui::GetColorU32(ImGui::IsItemHovered() ? ImVec4(1,1,1,1) : amber));
        ImGui::SetItemTooltip("Voltar ao valor salvo");
    }
    ImGui::SameLine(column);
    ImGui::SetNextItemWidth(-FLT_MIN);
    return back;
}

// Cabeçalho dobrável de uma seção; devolve se o conteúdo deve ser desenhado.
inline bool section(const char* title, bool open = true) {
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::PushStyleColor(ImGuiCol_Text,amber);
    const bool shown = ImGui::TreeNodeEx(title,ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_FramePadding |
        ImGuiTreeNodeFlags_NoTreePushOnOpen | (open ? ImGuiTreeNodeFlags_DefaultOpen : 0));
    ImGui::PopStyleColor();
    return shown;
}

// Botão da linha de ações, apagado com o motivo na dica.
inline bool act(const char* text, const char* why, const char* hint, float width) {
    ImGui::BeginDisabled(*why);
    const bool pressed = ImGui::Button(text,{width,0});
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s",*why ? why : hint);
    return pressed;
}

// Os botões do topo dividem a largura; em duas linhas quando os textos não cabem numa só.
inline float actionWidth(std::initializer_list<const char*> names, bool& single) {
    const float gap = ImGui::GetStyle().ItemSpacing.x, room = ImGui::GetContentRegionAvail().x;
    float widest = 0;
    for (const char* name : names) widest = std::max(widest,ImGui::CalcTextSize(name).x+px(10));
    const float one = (room-gap*float(names.size()-1))/float(names.size());
    single = one >= widest;
    return std::floor(single ? one : (room-gap)*.5f);
}

// Cores de quem apaga; termina com ImGui::PopStyleColor(3).
inline void redButton() {
    ImGui::PushStyleColor(ImGuiCol_Button,{.36f,.17f,.14f,1});
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered,{.50f,.21f,.16f,1});
    ImGui::PushStyleColor(ImGuiCol_ButtonActive,{.29f,.12f,.10f,1});
}

inline float menuWidth(const char* text) {
    return ImGui::CalcTextSize(text,nullptr,true).x+2*ImGui::GetStyle().FramePadding.x+px(16);
}

// Botão que abre um menu: a seta é desenhada, sem depender da fonte, e o texto para antes dela.
inline bool menuArrow(const char* text, float width = 0) {
    const auto& style = ImGui::GetStyle();
    ImGui::PushID(text);
    const bool pressed = ImGui::Button("##menu",{width > 0 ? width : menuWidth(text),0});
    ImGui::PopID();
    const ImVec2 low = ImGui::GetItemRectMin(), high = ImGui::GetItemRectMax();
    const float r = px(3.5f), x = high.x-style.FramePadding.x-r, y = (low.y+high.y)*.5f;
    const ImU32 ink = ImGui::GetColorU32(ImGuiCol_Text);
    auto& list = *ImGui::GetWindowDrawList();
    list.PushClipRect(low,{x-r-px(3),high.y},true);
    list.AddText({low.x+style.FramePadding.x,low.y+style.FramePadding.y},ink,text);
    list.PopClipRect();
    list.AddTriangleFilled({x-r,y-r*.5f},{x+r,y-r*.5f},{x,y+r*.7f},ink);
    return pressed;
}
} // namespace venn::ui
