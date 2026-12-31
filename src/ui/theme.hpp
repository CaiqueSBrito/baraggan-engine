#pragma once

#include <imgui.h>
#include <algorithm>
#include <cfloat>
#include <string_view>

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
inline ImFont* serif = nullptr;
inline ImFont* display = nullptr;
inline ImFont* mono = nullptr;
inline float captionScale = 1.f; // O tamanho de legenda das opções; vale para toda fala escrita.
inline constexpr ImU32 ivoryInk = IM_COL32(231, 223, 201, 255);
inline constexpr ImU32 amberInk = IM_COL32(243, 189, 121, 255);
inline constexpr ImU32 graphite = IM_COL32(8, 16, 23, 255);
inline constexpr ImU32 hairline = IM_COL32(231, 223, 201, 100);

inline float gameScale(ImVec2 size) {
    return std::clamp(std::min(size.x / 1280.f, size.y / 720.f), .76f, 2.f);
}

inline ImVec2 measure(ImFont* font, float px, std::string_view s, float wrap = 0.f) {
    return s.empty() ? ImVec2{} : font->CalcTextSizeA(px, FLT_MAX, wrap, s.data(), s.data()+s.size());
}

inline void ink(ImDrawList& draw, ImFont* font, float px, ImVec2 at, ImU32 color, std::string_view s, float wrap = 0.f) {
    if (!s.empty()) draw.AddText(font, px, at, color, s.data(), s.data()+s.size(), wrap);
}
inline void label(ImFont* font, float px, ImU32 color, std::string_view text) {
    if (!font) font = ImGui::GetFont();
    ink(*ImGui::GetWindowDrawList(),font,px,ImGui::GetCursorScreenPos(),color,text);
    ImGui::Dummy(measure(font,px,text));
}

inline void fieldText(ImDrawList& draw, ImFont* font, float px, ImVec2 at, ImU32 color, std::string_view text) {
    ink(draw,font,px,{at.x+1.f,at.y+1.f},graphite,text);
    ink(draw,font,px,at,color,text);
}


inline std::string_view splitKey(std::string_view& text) {
    if (text.starts_with('[')) {
        const auto end = text.find(']');
        if (end > 1 && end <= 14 && end + 2 < text.size() && text[end+1] == ' ') {
            const auto key = text.substr(1,end-1);
            text.remove_prefix(end+2);
            return key;
        }
    }
    const auto space = text.find(' ');
    if (space == text.npos) return {};
    const auto key = text.substr(0,space);
    if ((key.size() == 1 && ((key[0] >= 'A' && key[0] <= 'Z') || (key[0] >= '0' && key[0] <= '9'))) ||
        key == "Esc" || key == "Enter" || (key.size() >= 2 && key.size() <= 3 && key.front() == 'F' &&
        std::all_of(key.begin()+1,key.end(),[](char c) { return c >= '0' && c <= '9'; }))) {
        text.remove_prefix(space+1);
        return key;
    }
    return {};
}

// Comando espacial junto à peça; empurra a legenda para dentro da tela sem mover a mira.
inline void atTarget(ImDrawList& draw, ImVec2 target, ImVec2 size, std::string_view text, float k) {
    const auto key = splitKey(text);
    auto* face = serif ? serif : ImGui::GetFont();
    auto* keys = mono ? mono : ImGui::GetFont();
    const float px = 20.f*k, lead = key.empty() ? 0.f : measure(keys,15.f*k,key).x+13.f*k;
    const float wrap = std::max(1.f,size.x*.45f-lead);
    const ImVec2 body = measure(face,px,text,wrap);
    const float x = std::clamp(target.x+22.f*k,12.f*k,std::max(12.f*k,size.x-lead-body.x-12.f*k));
    const float y = std::clamp(target.y-px*.5f,12.f*k,std::max(12.f*k,size.y-body.y-12.f*k));
    constexpr ImU32 dark = IM_COL32(8,16,23,191), none = IM_COL32(8,16,23,0);
    draw.AddRectFilledMultiColor({x-12.f*k,y-4.f*k},{x+lead+body.x+15.f*k,y+body.y+5.f*k},dark,none,none,dark);
    if (!key.empty()) fieldText(draw,keys,15.f*k,{x,y+2.f*k},amberInk,key);
    ink(draw,face,px,{x+lead+1.f,y+1.f},graphite,text,wrap);
    ink(draw,face,px,{x+lead,y},ivoryInk,text,wrap);
}
// Faixa sem foco: a ação continua no jogo e as legendas não viram uma janela de controles.
inline float fieldLine(ImDrawList& draw, float center, float bottom, float maxWidth, std::string_view text,
                       float k, bool prompt = false, ImU32 color = ivoryInk, float textScale = 1.f) {
    if (text.empty()) return bottom;
    auto* face = serif ? serif : ImGui::GetFont();
    auto* keys = mono ? mono : ImGui::GetFont();
    const auto key = prompt ? splitKey(text) : std::string_view{};
    const float px = 20.f*k*textScale, keyPx = 14.f*k, pad = 10.f*k;
    const float keyWidth = key.empty() ? 0.f : std::max(23.f*k, measure(keys,keyPx,key).x+12.f*k);
    const float lead = keyWidth > 0.f ? keyWidth+9.f*k : 0.f;
    const float wrap = std::max(20.f*k,maxWidth - lead - 2.f*pad);
    const ImVec2 body = measure(face,px,text,wrap);
    const float width = body.x+lead;
    const float y = bottom - std::max(body.y,23.f*k) - 2.f*pad;
    const float x = center-width*.5f;
    const ImU32 fill = IM_COL32(8, 16, 23, 232), transparent = IM_COL32(8, 16, 23, 0);
    const float lo = x-pad, hi = x+width+pad, fade = 20.f*k;
    draw.AddRectFilled({lo,y},{hi,bottom},fill);
    draw.AddRectFilledMultiColor({lo-fade,y},{lo,bottom},transparent,fill,fill,transparent);
    draw.AddRectFilledMultiColor({hi,y},{hi+fade,bottom},fill,transparent,transparent,fill);
    if (!key.empty()) {
        const float ky = y+pad+(std::max(body.y,23.f*k)-23.f*k)*.5f;
        draw.AddRect({x,ky},{x+keyWidth,ky+23.f*k},amberInk);
        const float advance = measure(keys,keyPx,key).x;
        ink(draw,keys,keyPx,{x+(keyWidth-advance)*.5f,ky+(23.f*k-keyPx)*.5f},amberInk,key);
    }
    ink(draw,face,px,{x+lead,y+pad+(std::max(body.y,23.f*k)-body.y)*.5f},color,text,wrap);
    return y-5.f*k;
}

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
    colors[ImGuiCol_Border] = colors[ImGuiCol_Separator] = {.91f,.87f,.78f,.26f};
    colors[ImGuiCol_Button] = {.10f,.14f,.16f,1.f};
    colors[ImGuiCol_ButtonHovered] = frameHovered;
    colors[ImGuiCol_ButtonActive] = frameActive;
    colors[ImGuiCol_Header] = {.13f,.19f,.20f,1.f};
    colors[ImGuiCol_HeaderHovered] = frameHovered;
    colors[ImGuiCol_HeaderActive] = frameActive;
    colors[ImGuiCol_NavCursor] = amber;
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
