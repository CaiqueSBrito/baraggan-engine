#pragma once

#include <imgui.h>
#include <algorithm>

namespace venn::theme {

// Paleta da interface do jogo (contraste >= 4,5:1 contra seus fundos). O editor e o lançador usam `skin`.
inline constexpr ImVec4 background{.03f, .06f, .09f, 1.f};
inline constexpr ImVec4 titleBg{.13f, .18f, .20f, 1.f};
inline constexpr ImVec4 text{.91f, .88f, .79f, 1.f};
inline constexpr ImVec4 textMuted{.73f, .74f, .68f, 1.f};
inline constexpr ImVec4 frame{.18f, .25f, .27f, 1.f};
inline constexpr ImVec4 frameHovered{.27f, .36f, .38f, 1.f};
inline constexpr ImVec4 frameActive{.40f, .27f, .19f, 1.f};
inline constexpr ImVec4 amber{.95f, .74f, .47f, 1.f};

inline void apply(ImGuiStyle& style) {
    style.WindowPadding = {16, 12};
    style.ItemSpacing = {8, 5};
    auto& colors = style.Colors;
    colors[ImGuiCol_WindowBg] = background;
    colors[ImGuiCol_TitleBg] = colors[ImGuiCol_TitleBgActive] = titleBg;
    colors[ImGuiCol_Text] = text;
    colors[ImGuiCol_TextDisabled] = textMuted;
    colors[ImGuiCol_FrameBg] = frame;
    colors[ImGuiCol_FrameBgHovered] = frameHovered;
    colors[ImGuiCol_FrameBgActive] = frameActive;
    colors[ImGuiCol_CheckMark] = colors[ImGuiCol_SliderGrab] = amber;
    colors[ImGuiCol_SliderGrabActive] = text;
    colors[ImGuiCol_Tab] = colors[ImGuiCol_TabDimmed] = titleBg;
    colors[ImGuiCol_TabHovered] = frameHovered;
    colors[ImGuiCol_TabSelected] = colors[ImGuiCol_TabDimmedSelected] = frameActive;
    colors[ImGuiCol_TabSelectedOverline] = amber;
}

// O painel do inventário e o da entrevista: uma folha à esquerda, da altura da janela. Entre as duas chamadas, um Begin.
inline constexpr ImVec4 fieldAmber{.96f, .76f, .48f, 1.f};
inline constexpr ImVec4 fieldMuted{.73f, .75f, .71f, 1.f};
inline constexpr ImGuiWindowFlags fieldFlags = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoMove |
                                               ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoNavInputs;

inline void pushField() {
    const ImGuiViewport& screen = *ImGui::GetMainViewport();
    const ImVec2 work = screen.WorkSize;
    const float edge = std::clamp(work.x * .025f, 6.f, 24.f);
    ImGui::SetNextWindowPos({screen.WorkPos.x + edge, screen.WorkPos.y + edge});
    ImGui::SetNextWindowSize({std::max(1.f, std::min(work.x - 2.f * edge, 640.f)), std::max(1.f, work.y - 2.f * edge)});
    ImGui::PushStyleColor(ImGuiCol_WindowBg, {.082f, .102f, .101f, .98f});
    ImGui::PushStyleColor(ImGuiCol_Text, {.93f, .90f, .84f, 1.f});
    ImGui::PushStyleColor(ImGuiCol_Button, {.17f, .24f, .24f, 1.f});
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, {.25f, .34f, .33f, 1.f});
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, {.38f, .29f, .20f, 1.f});
    ImGui::PushStyleColor(ImGuiCol_Header, {.32f, .25f, .17f, 1.f});
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, {.25f, .34f, .33f, 1.f});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {15.f, 12.f});
}

inline void popField() {
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(7);
}

inline void fieldHeading(const char* text) {
    ImGui::Spacing();
    ImGui::SeparatorText(text);
}

inline void fieldHint(const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, fieldMuted);
    ImGui::TextWrapped("%s", text);
    ImGui::PopStyleColor();
}

} // namespace venn::theme
