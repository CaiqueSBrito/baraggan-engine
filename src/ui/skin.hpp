#pragma once

#include "icons.hpp"
#include <imgui.h>
#include <SDL3/SDL_filesystem.h>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <stdexcept>
#include <string>

// Identidade da Baraggan Engine: cores, tipografia e medidas do editor e do lançador. O jogo usa `theme`.
namespace venn::skin {
constexpr ImVec4 rgb(unsigned hex, float alpha = 1) {
    return {float(hex >> 16 & 255)/255,float(hex >> 8 & 255)/255,float(hex & 255)/255,alpha};
}

// Fundos, do mais fundo ao mais alto.
inline constexpr ImVec4 edge = rgb(0x0e1113), bar = rgb(0x15181b), center = rgb(0x171c20), foot = rgb(0x191d20),
                        panel = rgb(0x202529), popup = rgb(0x22282d), strip = rgb(0x262c31), band = rgb(0x2b3136);
inline constexpr ImVec4 line = rgb(0x353b40), hover = rgb(0x374047), field = rgb(0x14191d), button = rgb(0x333a40),
                        outline = rgb(0x434a51);
// Textos: comum, rótulo e apoio.
inline constexpr ImVec4 text = rgb(0xe4e9eb), soft = rgb(0xbcc5ca), dim = rgb(0x9ba6ae);
inline constexpr ImVec4 accent = rgb(0x78f5cb), jade = rgb(0x248877), selection = rgb(0x20483f), chosen = rgb(0xe2fff5);
inline constexpr ImVec4 primary = rgb(0x295a4f), primaryHover = rgb(0x357765), primaryLine = rgb(0x3a806e);
inline constexpr ImVec4 danger = rgb(0x6f3534), dangerHover = rgb(0x965048), dangerLine = rgb(0xa4514d);
inline constexpr ImVec4 notice = rgb(0xf8c47e), error = rgb(0xff9487);

// Fundo e linhas do estilo; `unit` é a medida de ui::px(1).
inline void apply(ImGuiStyle& style, float unit) {
    style.WindowPadding = {std::round(11*unit),std::round(9*unit)};
    style.FramePadding = {std::round(8*unit),std::round(4*unit)};
    style.ItemSpacing = {std::round(7*unit),std::round(5*unit)};
    style.ItemInnerSpacing = {std::round(6*unit),std::round(4*unit)};
    style.IndentSpacing = std::round(16*unit);
    style.ScrollbarSize = std::round(10*unit);
    style.GrabMinSize = std::round(8*unit);
    style.WindowRounding = style.ChildRounding = 0;
    style.FrameRounding = style.GrabRounding = style.TabRounding = 2;
    style.PopupRounding = 3;
    style.ScrollbarRounding = 4;
    style.WindowBorderSize = 0;
    style.FrameBorderSize = style.PopupBorderSize = style.ChildBorderSize = 1;
    style.SeparatorTextBorderSize = 1;
    style.DisabledAlpha = .5f;
    auto& c = style.Colors;
    constexpr ImVec4 none{0,0,0,0};
    c[ImGuiCol_Text] = text;
    c[ImGuiCol_TextDisabled] = dim;
    c[ImGuiCol_WindowBg] = panel;
    c[ImGuiCol_ChildBg] = none;
    c[ImGuiCol_PopupBg] = popup;
    c[ImGuiCol_Border] = outline;
    c[ImGuiCol_BorderShadow] = none;
    c[ImGuiCol_FrameBg] = field;
    c[ImGuiCol_FrameBgHovered] = rgb(0x1b2227);
    c[ImGuiCol_FrameBgActive] = rgb(0x18302a);
    c[ImGuiCol_TitleBg] = c[ImGuiCol_TitleBgActive] = c[ImGuiCol_TitleBgCollapsed] = rgb(0x1b2024);
    c[ImGuiCol_MenuBarBg] = strip;
    c[ImGuiCol_ScrollbarBg] = none;
    c[ImGuiCol_ScrollbarGrab] = rgb(0x485158);
    c[ImGuiCol_ScrollbarGrabHovered] = rgb(0x5a656d);
    c[ImGuiCol_ScrollbarGrabActive] = jade;
    c[ImGuiCol_CheckMark] = accent;
    c[ImGuiCol_SliderGrab] = text;
    c[ImGuiCol_SliderGrabActive] = accent;
    c[ImGuiCol_Button] = button;
    c[ImGuiCol_ButtonHovered] = rgb(0x414a51);
    c[ImGuiCol_ButtonActive] = primary;
    c[ImGuiCol_Header] = selection;
    c[ImGuiCol_HeaderHovered] = rgb(0x30383e);
    c[ImGuiCol_HeaderActive] = primary;
    c[ImGuiCol_Separator] = line;
    c[ImGuiCol_SeparatorHovered] = c[ImGuiCol_SeparatorActive] = jade;
    c[ImGuiCol_ResizeGrip] = none;
    c[ImGuiCol_ResizeGripHovered] = c[ImGuiCol_ResizeGripActive] = jade;
    c[ImGuiCol_Tab] = c[ImGuiCol_TabDimmed] = strip;
    c[ImGuiCol_TabHovered] = hover;
    c[ImGuiCol_TabSelected] = c[ImGuiCol_TabDimmedSelected] = selection;
    c[ImGuiCol_TabSelectedOverline] = accent;
    c[ImGuiCol_PlotLines] = c[ImGuiCol_PlotHistogram] = jade;
    c[ImGuiCol_PlotLinesHovered] = c[ImGuiCol_PlotHistogramHovered] = accent;
    c[ImGuiCol_TableHeaderBg] = band;
    c[ImGuiCol_TableBorderStrong] = c[ImGuiCol_TableBorderLight] = line;
    c[ImGuiCol_TableRowBg] = none;
    c[ImGuiCol_TableRowBgAlt] = rgb(0x1b2024);
    c[ImGuiCol_TextSelectedBg] = primary;
    c[ImGuiCol_DragDropTarget] = accent;
    c[ImGuiCol_NavCursor] = accent;
    c[ImGuiCol_ModalWindowDimBg] = rgb(0x080c11,.6f);
}

// Assinatura da engine num tamanho só: símbolo, nome e a palavra ENGINE embaixo.
struct Brand {
    ImFont *mark{}, *word{}, *letters{};
};

// Valor a desenhar numa barra de progresso (0 a 1; `dt` em segundos): alcança `target` aos poucos, igual em qualquer
// taxa de quadros, sem passar dele nem recuar. Um trabalho novo recomeça com `shown` em 0.
inline float smoothProgress(float shown, float target, float dt) {
    if (target <= shown) return shown;
    const float next = target-(target-shown)*std::exp(-4*dt);
    return target-next < .0005f ? target : next;
}

struct Type {
    ImFont *text{}, *bold{}, *mono{}; // Textos com os ícones; `mono` traz números e atalhos.
    ImFont* mark{};                   // Só o símbolo, na altura das barras.
    Brand brand;
};

inline std::string fontFile(const char* name) {
    const char* base = SDL_GetBasePath();
    const auto file = (std::filesystem::path(base ? base : ".")/"../assets/Fonts"/name).string();
    if (!std::filesystem::exists(file)) throw std::runtime_error("Fonte da interface ausente: "+file);
    return file;
}

// Três amostras por pixel na horizontal: a letra que cai entre dois pixels continua nítida, em qualquer tamanho.
inline ImFont* smooth(const char* name, float size, const ImWchar* glyphs) {
    ImFontConfig config;
    config.OversampleH = 3;
    return ImGui::GetIO().Fonts->AddFontFromFileTTF(fontFile(name).c_str(),std::round(size),&config,glyphs);
}

// Latim com acentos, pontuação e sinais de medida; com `icons`, os ícones entram na mesma fonte.
// Desenhe sempre no tamanho carregado (`FontSize`): a textura não tem versões menores e o texto encolhido fica serrilhado.
inline ImFont* load(const char* name, float size, bool icons = false) {
    static constexpr ImWchar letters[] = {0x20,0xff,0x2013,0x2014,0x2018,0x201d,0x2022,0x2022,0x2026,0x2026,0x203a,0x203a,
                                          0x2192,0x2192,0x2212,0x2212,0x2264,0x2265,0};
    static constexpr ImWchar drawn[] = {ICON_FIRST,ICON_LAST-1,0};
    ImFont* font = smooth(name,size,letters);
    if (!icons) return font;
    ImFontConfig merged;
    merged.MergeMode = merged.PixelSnapH = true;
    // O traço do ícone alinha com a altura das maiúsculas.
    merged.GlyphOffset.y = std::round(size*.18f);
    merged.GlyphMinAdvanceX = std::round(size*.94f);
    ImGui::GetIO().Fonts->AddFontFromFileTTF(fontFile("Icones.ttf").c_str(),std::round(size*.94f),&merged,drawn);
    return font;
}

inline ImFont* symbol(float size) {
    static constexpr ImWchar only[] = {ICON_LAST,ICON_LAST,0};
    return ImGui::GetIO().Fonts->AddFontFromFileTTF(fontFile("Icones.ttf").c_str(),std::round(size),nullptr,only);
}

// `size` é a altura do nome; `least`, a menor altura de ENGINE.
inline Brand brand(float size, float least) {
    static constexpr ImWchar capitals[] = {'A','Z',0};
    return {symbol(size*1.5f),smooth("Oxanium-Bold.ttf",size,capitals),
            smooth("IBMPlexMono-Regular.ttf",std::max(size*.27f,least),capitals)};
}

// Conjunto do editor e do lançador; `scale` 1 é o texto a 100%.
inline Type type(float scale) {
    return {load("IBMPlexSans-Regular.ttf",17*scale,true),load("IBMPlexSans-SemiBold.ttf",17*scale,true),
            load("IBMPlexMono-Regular.ttf",15*scale),symbol(24*scale),brand(30*scale,12.5f*scale)};
}
} // namespace venn::skin
