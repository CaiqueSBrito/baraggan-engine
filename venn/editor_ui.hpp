#pragma once

#include "skin.hpp"
#include "workspace.hpp"
#include <imgui_internal.h> // Texto sem a parte depois de ##, dentro dos cabeçalhos e das linhas.
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace venn::ui {
constexpr ImVec4 accent = skin::accent, notice = skin::notice, warning = skin::error;
inline skin::Type type; // Fontes no tamanho de texto escolhido; Editor::draw as troca no começo do quadro.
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
inline void panel(const Area& area, const char* name, ImVec2 padding, const ImVec4& ground = skin::strip) {
    ImGui::SetNextWindowPos(area.at);
    ImGui::SetNextWindowSize(area.size);
    ImGui::PushStyleColor(ImGuiCol_WindowBg,ground);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,padding);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize,{1,1});
    ImGui::Begin(name,nullptr,fixed | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
}

inline ImVec2 centered(const Area& area) { // Uma linha de botões no meio da altura.
    return {px(8),std::max(0.f,(area.size.y-ImGui::GetFrameHeight())*.5f)};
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
    const float column = std::max(px(112),std::floor(ImGui::GetWindowWidth()*.4f)), side = ImGui::GetTextLineHeight();
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(skin::soft,"%s",text);
    bool back = false;
    if (changed) {
        ImGui::SameLine(column-side-px(5));
        ImGui::PushID(text);
        back = ImGui::InvisibleButton("##voltar",{side,ImGui::GetFrameHeight()});
        ImGui::PopID();
        const ImVec2 low = ImGui::GetItemRectMin(), high = ImGui::GetItemRectMax();
        turnIcon(*ImGui::GetWindowDrawList(),{(low.x+high.x)*.5f,(low.y+high.y)*.5f},side*.32f,
                 ImGui::GetColorU32(ImGui::IsItemHovered() ? ImVec4(1,1,1,1) : notice));
        ImGui::SetItemTooltip("Voltar ao valor salvo");
    }
    ImGui::SameLine(column);
    ImGui::SetNextItemWidth(-FLT_MIN);
    return back;
}

// Faixa de borda a borda da janela atual, na altura dada; `mark` acende a barra da escolha à esquerda.
inline void bleed(float top, float bottom, const ImVec4& color, bool mark = false) {
    const ImVec2 at = ImGui::GetWindowPos(), size = ImGui::GetWindowSize();
    const float right = at.x+size.x-(ImGui::GetScrollMaxY() > 0 ? ImGui::GetStyle().ScrollbarSize : 0);
    auto& list = *ImGui::GetWindowDrawList();
    list.PushClipRect(at,{right,at.y+size.y});
    list.AddRectFilled({at.x,top},{right,bottom},ImGui::GetColorU32(color));
    if (mark) list.AddRectFilled({at.x,top},{at.x+px(2),bottom},ImGui::GetColorU32(accent));
    list.PopClipRect();
}

// Cabeçalho dobrável de uma seção; devolve se o conteúdo deve ser desenhado.
inline bool section(const char* title, bool open = true) {
    ImGui::Dummy({0,px(2)});
    auto& stored = *ImGui::GetStateStorage();
    const ImGuiID id = ImGui::GetID(title);
    const float height = ImGui::GetFrameHeight();
    const bool pressed = ImGui::InvisibleButton(title,{std::max(1.f,ImGui::GetContentRegionAvail().x),height});
    bool shown = stored.GetInt(id,open);
    if (pressed) stored.SetInt(id,shown = !shown);
    const ImVec2 low = ImGui::GetItemRectMin();
    bleed(low.y,low.y+height,ImGui::IsItemHovered() ? skin::hover : skin::band);
    ImGui::PushFont(type.bold);
    const float y = low.y+ImGui::GetStyle().FramePadding.y;
    ImGui::PushStyleColor(ImGuiCol_Text,skin::soft);
    ImGui::RenderText({low.x-px(3),y},shown ? ICON_CHEVRON_DOWN : ICON_CHEVRON_RIGHT);
    ImGui::PopStyleColor();
    ImGui::RenderText({low.x+px(15),y},title);
    ImGui::PopFont();
    return shown;
}

// Nome do que o inspetor mostra, com o ícone e, embaixo, o que ele é.
inline void headline(const char* icon, const char* name, const char* detail = "") {
    const float x = ImGui::GetCursorPosX();
    ImGui::PushFont(type.bold);
    ImGui::TextColored(accent,"%s",icon);
    ImGui::SameLine(x+px(22));
    ImGui::PushTextWrapPos();
    ImGui::TextUnformatted(name);
    ImGui::PopTextWrapPos();
    ImGui::PopFont();
    if (*detail) ImGui::TextColored(skin::soft,"%s",detail);
}

// Título de um painel ou de um grupo de linhas.
inline void title(const char* text) {
    ImGui::PushFont(type.bold);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(text);
    ImGui::PopFont();
}

inline void group(const char* text) {
    ImGui::Dummy({0,px(2)});
    ImGui::PushFont(type.bold);
    ImGui::TextColored(skin::dim,"%s",text);
    ImGui::PopFont();
}

// Linha de lista ou de árvore, de borda a borda no painel. O que passa do espaço é cortado antes da nota.
struct Line {
    const char *icon = "", *note = "";
    float indent = 0;
    ImVec4 tint = skin::dim, ink = skin::text;
};
inline bool row(const char* text, bool on, const Line& line = {}) {
    const float height = std::round(ImGui::GetTextLineHeight()+px(7));
    ImGui::PushStyleVarY(ImGuiStyleVar_ItemSpacing,0);
    const bool pressed = ImGui::InvisibleButton(text,{std::max(1.f,ImGui::GetContentRegionAvail().x),height});
    ImGui::PopStyleVar();
    const ImVec2 low = ImGui::GetItemRectMin(), high = ImGui::GetItemRectMax();
    if (on || ImGui::IsItemHovered()) bleed(low.y,high.y,on ? skin::selection : skin::rgb(0x2a3136),on);
    auto& list = *ImGui::GetWindowDrawList();
    const float y = low.y+std::floor((height-ImGui::GetFontSize())*.5f);
    float x = low.x+line.indent, right = high.x;
    if (*line.note) {
        right -= type.mono->CalcTextSizeA(type.mono->FontSize,FLT_MAX,0,line.note).x;
        list.AddText(type.mono,type.mono->FontSize,{right,y+px(1)},ImGui::GetColorU32(on ? accent : skin::dim),line.note);
        right -= px(6);
    }
    if (*line.icon) {
        list.AddText({x,y},ImGui::GetColorU32(on ? accent : line.tint),line.icon);
        x += px(21);
    }
    ImGui::PushStyleColor(ImGuiCol_Text,on ? skin::chosen : line.ink);
    ImGui::RenderTextEllipsis(&list,{x,y},{right,high.y},right,right,text,ImGui::FindRenderedTextEnd(text),nullptr);
    ImGui::PopStyleColor();
    return pressed;
}

// Botão sem moldura das barras; aceso, mostra a escolha atual.
inline bool choice(const char* text, bool on = false, ImVec2 size = {}) {
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize,0);
    ImGui::PushStyleColor(ImGuiCol_Button,on ? skin::selection : ImVec4{});
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered,on ? skin::primary : skin::hover);
    ImGui::PushStyleColor(ImGuiCol_Text,on ? skin::chosen : skin::soft);
    const bool pressed = ImGui::Button(text,size);
    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar();
    return pressed;
}

// Ação principal da tela ou do formulário.
inline bool primary(const char* text, ImVec2 size = {}) {
    ImGui::PushStyleColor(ImGuiCol_Button,skin::primary);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered,skin::primaryHover);
    ImGui::PushStyleColor(ImGuiCol_Border,skin::primaryLine);
    ImGui::PushStyleColor(ImGuiCol_Text,skin::rgb(0xecfff9));
    ImGui::PushFont(type.bold);
    const bool pressed = ImGui::Button(text,size);
    ImGui::PopFont();
    ImGui::PopStyleColor(4);
    return pressed;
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

// Rodapé de um diálogo: os botões, na ordem dada, terminam na borda direita.
inline void foot(std::initializer_list<const char*> names) {
    const auto& style = ImGui::GetStyle();
    float width = style.ItemSpacing.x*float(names.size()-1);
    for (const char* name : names) width += ImGui::CalcTextSize(name,nullptr,true).x+2*style.FramePadding.x;
    ImGui::Dummy({0,px(6)});
    ImGui::SetCursorPosX(ImGui::GetCursorPosX()+std::max(0.f,ImGui::GetContentRegionAvail().x-width));
}

// Cores de quem apaga; termina com ImGui::PopStyleColor(4).
inline void redButton() {
    ImGui::PushStyleColor(ImGuiCol_Button,skin::danger);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered,skin::dangerHover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive,skin::danger);
    ImGui::PushStyleColor(ImGuiCol_Border,skin::dangerLine);
}

inline float menuWidth(const char* text) {
    return ImGui::CalcTextSize(text,nullptr,true).x+2*ImGui::GetStyle().FramePadding.x+px(17);
}

// Botão que abre um menu, com a seta à direita; `bare` tira a moldura, como nas barras.
inline bool menuArrow(const char* text, float width = 0, bool bare = false) {
    const auto& style = ImGui::GetStyle();
    const ImVec2 size{width > 0 ? width : menuWidth(text),0};
    ImGui::PushID(text);
    const bool pressed = bare ? choice("##menu",false,size) : ImGui::Button("##menu",size);
    ImGui::PopID();
    const ImVec2 low = ImGui::GetItemRectMin(), high = ImGui::GetItemRectMax();
    const float x = high.x-px(20), y = low.y+style.FramePadding.y;
    auto& list = *ImGui::GetWindowDrawList();
    const ImU32 ink = ImGui::GetColorU32(bare ? skin::soft : skin::text);
    list.PushClipRect(low,{x,high.y},true);
    list.AddText({low.x+style.FramePadding.x,y},ink,text);
    list.PopClipRect();
    list.AddText({x,y},ImGui::GetColorU32(skin::soft),ICON_CHEVRON_DOWN);
    return pressed;
}

// ImGui::BeginCombo com a seta da engine; termina com ImGui::EndCombo.
inline bool beginCombo(const char* id, const char* shown, ImGuiComboFlags flags = 0) {
    auto& list = *ImGui::GetWindowDrawList(); // Aberto, a janela atual passa a ser a lista.
    const ImVec2 low = ImGui::GetCursorScreenPos();
    const ImVec2 high{low.x+ImGui::CalcItemWidth(),low.y+ImGui::GetFrameHeight()};
    const float y = low.y+ImGui::GetStyle().FramePadding.y;
    const ImU32 ink = ImGui::GetColorU32(skin::soft);
    const ImU32 ground = ImGui::GetColorU32(ImGui::IsMouseHoveringRect(low,high) ? ImGuiCol_FrameBgHovered : ImGuiCol_FrameBg);
    const bool open = ImGui::BeginCombo(id,shown,flags | ImGuiComboFlags_NoArrowButton);
    list.AddRectFilled({high.x-px(23),low.y+1},{high.x-1,high.y-1},ground,ImGui::GetStyle().FrameRounding);
    list.AddText({high.x-px(20),y},ink,ICON_CHEVRON_DOWN);
    return open;
}

// Escolha numa lista fixa de nomes; verdadeiro quando ela muda.
inline bool combo(const char* id, int* at, std::span<const char* const> names) {
    if (!beginCombo(id,*at >= 0 && *at < int(names.size()) ? names[size_t(*at)] : "")) return false;
    bool changed = false;
    for (int i = 0; i < int(names.size()); ++i) {
        if (ImGui::Selectable(names[size_t(i)],i == *at) && i != *at) {
            *at = i;
            changed = true;
        }
        if (i == *at) ImGui::SetItemDefaultFocus();
    }
    ImGui::EndCombo();
    return changed;
}

// Texto numa linha só, cortado em `right`; o que não coube aparece ao passar o mouse.
inline void clipped(ImVec2 at, float right, ImU32 color, std::string_view value) {
    const ImVec4 clip{at.x,at.y,right,at.y+ImGui::GetTextLineHeight()};
    ImGui::GetWindowDrawList()->AddText(nullptr,0,at,color,value.data(),value.data()+value.size(),0,&clip);
    if (at.x+ImGui::CalcTextSize(value.data(),value.data()+value.size()).x > right &&
        ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(at,{right,clip.w}))
        ImGui::SetTooltip("%.*s",static_cast<int>(value.size()),value.data());
}

// Janela pequena sobre a cena ou o quadro; termina com ImGui::End.
inline void floating(const char* name, ImVec2 at, ImVec2 pivot, ImVec2 padding) {
    ImGui::SetNextWindowPos(at,ImGuiCond_Always,pivot);
    ImGui::PushStyleColor(ImGuiCol_WindowBg,skin::rgb(0x15191c,.92f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,padding);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize,1);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding,2);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize,{1,1});
    ImGui::Begin(name,nullptr,fixed | ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::PopStyleVar(4);
    ImGui::PopStyleColor();
}

// Aproximação no canto de um quadro; devolve o fator pedido neste instante, ou 0.
inline float zoomer(const char* name, const Area& area, float now) {
    float wanted = 0;
    const float inset = px(10), square = px(24);
    floating(name,{area.at.x+area.size.x-inset,area.at.y+area.size.y-inset},{1,1},{px(3),px(2)});
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,{px(2),0});
    if (choice(ICON_MINUS,false,{square,0})) wanted = now/1.25f;
    ImGui::SameLine();
    char percent[16];
    std::snprintf(percent,sizeof(percent),"%.0f %%##agora",now*100);
    if (choice(percent,false,{px(52),0})) wanted = 1;
    ImGui::SetItemTooltip("Voltar a 100 %%");
    ImGui::SameLine();
    if (choice(ICON_PLUS,false,{square,0})) wanted = now*1.25f;
    ImGui::PopStyleVar();
    ImGui::End();
    return wanted;
}

// Faixa com o título de um grupo de campos, sem dobrar.
inline void band(const char* text) {
    ImGui::Dummy({0,px(2)});
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float height = ImGui::GetFrameHeight();
    bleed(at.y,at.y+height,skin::band);
    title(text);
}

// Etiqueta desenhada num canto do quadro, sem receber o mouse; devolve a largura.
inline float chip(ImDrawList& list, ImVec2 at, const char* icon, const char* text, const ImVec4& ink = skin::text) {
    const float side = px(9), mark = *icon ? px(22) : 0;
    const ImVec2 far{at.x+2*side+mark+ImGui::CalcTextSize(text).x,at.y+ImGui::GetFrameHeight()};
    list.AddRectFilled(at,far,ImGui::GetColorU32(skin::rgb(0x15191c,.92f)),2);
    list.AddRect(at,far,ImGui::GetColorU32(skin::outline),2);
    const float y = at.y+ImGui::GetStyle().FramePadding.y;
    if (mark > 0) list.AddText({at.x+side,y},ImGui::GetColorU32(accent),icon);
    list.AddText({at.x+side+mark,y},ImGui::GetColorU32(ink),text);
    return far.x-at.x;
}

// Caixa de marcar menor que o campo, no meio da linha.
inline bool checkbox(const char* text, bool* value) {
    const float side = px(16), height = ImGui::GetFrameHeight(), wide = ImGui::CalcTextSize(text,nullptr,true).x;
    const bool pressed = ImGui::InvisibleButton(text,{side+(wide > 0 ? px(8)+wide : 0),height});
    if (pressed) {
        *value = !*value;
        ImGui::MarkItemEdited(ImGui::GetItemID());
    }
    const ImVec2 low = ImGui::GetItemRectMin();
    const float y = std::round(low.y+(height-side)*.5f);
    auto& list = *ImGui::GetWindowDrawList();
    list.AddRectFilled({low.x,y},{low.x+side,y+side},ImGui::GetColorU32(*value ? skin::jade : skin::field),2);
    list.AddRect({low.x,y},{low.x+side,y+side},ImGui::GetColorU32(*value || ImGui::IsItemHovered() ? skin::rgb(0x3f9c86) : skin::outline),2);
    if (*value) {
        const ImVec2 points[] = {{low.x+side*.24f,y+side*.52f},{low.x+side*.43f,y+side*.71f},{low.x+side*.77f,y+side*.31f}};
        list.AddPolyline(points,3,ImGui::GetColorU32(ImVec4{1,1,1,1}),0,px(1.7f));
    }
    if (wide > 0) ImGui::RenderText({low.x+side+px(8),low.y+ImGui::GetStyle().FramePadding.y},text);
    return pressed;
}

// Símbolo e nome da engine; `size` é a altura das letras.
inline void signature(ImDrawList& list, ImVec2 at, float size) {
    list.AddText(type.mark,size*1.5f,{at.x,at.y-size*.12f},ImGui::GetColorU32(accent),ICON_BRAND);
    const float x = at.x+size*2, wide = type.word->CalcTextSizeA(size,FLT_MAX,0,"BARAGGAN").x;
    list.AddText(type.word,size,{x,at.y},ImGui::GetColorU32(skin::chosen),"BARAGGAN");
    const float small = std::max(size*.27f,px(11)), step = small*1.25f, total = step*5+small*.6f, y = at.y+size*1.12f;
    const float from = x+(wide-total)*.5f, middle = std::round(y+small*.6f);
    for (int i = 0; i < 6; ++i) {
        const char letter[] = {"ENGINE"[i],0};
        list.AddText(type.mono,small,{std::round(from+step*float(i)),std::round(y)},ImGui::GetColorU32(accent),letter);
    }
    const ImU32 trace = ImGui::GetColorU32(skin::jade);
    list.AddRectFilled({x,middle},{from-small,middle+1},trace);
    list.AddRectFilled({from+total+small,middle},{x+wide,middle+1},trace);
}

// Janela "Sobre a engine"; `open` pede a abertura e volta a falso.
inline void about(bool& open, const char* version, const char* renderer) {
    constexpr const char* window = "Sobre a engine";
    if (std::exchange(open,false)) ImGui::OpenPopup(window);
    const auto& screen = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos({screen.x*.5f,screen.y*.5f},ImGuiCond_Always,{.5f,.5f});
    ImGui::SetNextWindowSize({px(420),0});
    if (!ImGui::BeginPopupModal(window,nullptr,ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove)) return;
    const ImVec2 low = ImGui::GetCursorScreenPos();
    const float wide = ImGui::GetContentRegionAvail().x, high = px(110);
    auto& list = *ImGui::GetWindowDrawList();
    list.AddRectFilled(low,{low.x+wide,low.y+high},ImGui::GetColorU32(skin::rgb(0x051516)));
    signature(list,{low.x+px(86),low.y+px(38)},px(28));
    ImGui::Dummy({wide,high});
    const auto line = [](const char* name, const char* value) {
        label(name);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(value);
    };
    line("Baraggan Engine",version);
    line("Renderizador",renderer);
    line("Licença","MIT");
    ImGui::Dummy({0,px(4)});
    const float side = buttonWidth("Fechar")+px(12);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX()+wide-side);
    if (primary("Fechar",{side,0}) || ImGui::IsKeyPressed(ImGuiKey_Escape,false)) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}
} // namespace venn::ui
