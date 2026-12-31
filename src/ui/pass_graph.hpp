#pragma once
#include "../render/renderer.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <tuple>
#include <imgui.h>
#include <utility>

namespace venn {
// Custo da GPU por passe nos últimos quadros: colunas empilhadas, a linha do quadro inteiro e a tabela com as médias.
class PassGraph {
public:
    // Os tempos da GPU são de um quadro já apresentado, dois ou três antes do `ms` que chega com eles.
    void push(double ms, const Metrics& m) {
        if (!m.detailed) return;
        auto& row = rows_[next_];
        row = {};
        row.frame = float(ms);
        for (size_t i = 0; i < groups.size(); ++i)
            for (const Effect effect : groups[i].effects)
                if (effect != EffectCount) row.pass[i] += float(m.effects[effect]);
        next_ = (next_+1)%rows_.size();
        count_ = std::min(count_+1,rows_.size());
    }
    void clear() { next_ = count_ = 0; }

    void draw(float width, float height) const {
        if (!count_) {
            ImGui::TextDisabled("Medindo os passes da GPU...");
            return;
        }
        Row mean;
        std::array<float,std::tuple_size_v<decltype(rows_)>> longest;
        for (size_t i = 0; i < count_; ++i) {
            for (size_t g = 0; g < groups.size(); ++g) mean.pass[g] += at(i).pass[g]/float(count_);
            longest[i] = std::max(at(i).frame,total(at(i)));
        }
        // Um pico isolado sai pelo alto em vez de achatar os outros quadros.
        const auto usual = longest.begin()+ptrdiff_t(count_*95/100);
        std::nth_element(longest.begin(),usual,longest.begin()+ptrdiff_t(count_));
        float top = 20;
        for (const float next : {30.f,40.f,60.f,90.f,130.f}) if (top < *usual*1.15f) top = next;
        columns(width,height,top);
        table(width,mean);
    }

private:
    struct Group { const char* name; ImU32 color; std::array<Effect,4> effects; };
    static constexpr std::array<Group,10> groups{{
        {"Materiais",       IM_COL32(120,245,203,255), {Materials,EffectCount,EffectCount,EffectCount}},
        {"Vidro",           IM_COL32( 92,168,236,255), {Glass,EffectCount,EffectCount,EffectCount}},
        {"Sombra do sol",   IM_COL32(248,196,126,255), {Sun,EffectCount,EffectCount,EffectCount}},
        {"Sombra de luzes", IM_COL32(222,128, 74,255), {MainLamp,Lamp,Beam,EffectCount}},
        {"Sonda de reflexo",IM_COL32(196,148,240,255), {Probe,EffectCount,EffectCount,EffectCount}},
        {"Iluminação",      IM_COL32(244,236,150,255), {Reflection,Lighting,EffectCount,EffectCount}},
        {"Névoa e poeira",  IM_COL32(152,166,176,255), {FogPass,Dust,EffectCount,EffectCount}},
        {"Personagens",     IM_COL32(255,148,135,255), {Characters,EffectCount,EffectCount,EffectCount}},
        {"Carga de texturas",IM_COL32( 60,148,130,255),{SectorStreaming,Streaming,EffectCount,EffectCount}},
        {"Efeitos finais",  IM_COL32(222,120,176,255), {Meter,DefocusPass,BloomPass,Resolve}},
    }};
    struct Row { std::array<float,groups.size()> pass{}; float frame = 0; };
    std::array<Row,180> rows_{};
    size_t next_ = 0, count_ = 0;

    const Row& at(size_t i) const { return rows_[(next_+rows_.size()-count_+i)%rows_.size()]; }
    static float total(const Row& row) {
        float sum = 0;
        for (const float ms : row.pass) sum += ms;
        return sum;
    }

    void columns(float width, float height, float top) const {
        const ImVec2 low = ImGui::GetCursorScreenPos(), high{low.x+width,low.y+height};
        ImGui::InvisibleButton("##passes",{width,height});
        auto& list = *ImGui::GetWindowDrawList();
        list.PushClipRect(low,high,true);
        list.AddRectFilled(low,high,IM_COL32(10,14,17,200));
        const float step = width/float(rows_.size()), start = high.x-step*float(count_);
        const auto y = [&](float ms) { return high.y-height*std::min(ms/top,1.f); };
        for (size_t i = 0; i < count_; ++i) {
            const float x = start+step*float(i);
            float sum = 0;
            for (size_t g = 0; g < groups.size(); ++g) {
                const float ms = at(i).pass[g];
                if (ms <= 0) continue;
                list.AddRectFilled({x,y(sum+ms)},{x+step,y(sum)},groups[g].color);
                sum += ms;
            }
        }
        for (const auto [ms,name] : {std::pair{1000.f/60,"60 FPS"},std::pair{1000.f/30,"30 FPS"}}) {
            const float line = y(ms);
            // Fora da escala, ou tão perto da base que os nomes se cobririam.
            if (ms >= top || high.y-line < ImGui::GetTextLineHeight()) continue;
            list.AddLine({low.x,line},{high.x,line},IM_COL32(228,233,235,110));
            // Fundo próprio: o texto cruza colunas claras.
            const auto size = ImGui::CalcTextSize(name);
            list.AddRectFilled({low.x,line-size.y},{low.x+size.x+6,line},IM_COL32(10,14,17,210));
            list.AddText({low.x+3,line-size.y},IM_COL32(228,233,235,255),name);
        }
        for (size_t i = 1; i < count_; ++i)
            list.AddLine({start+step*(float(i)-.5f),y(at(i-1).frame)},{start+step*(float(i)+.5f),y(at(i).frame)},
                         IM_COL32(255,255,255,255),1.5f);
        list.PopClipRect();
        if (!ImGui::IsItemHovered()) return;
        const float from = (ImGui::GetIO().MousePos.x-start)/step;
        if (from < 0) return;
        const auto& row = at(std::min(size_t(from),count_-1));
        ImGui::BeginTooltip();
        ImGui::Text("Quadro %.2f ms   GPU %.2f ms",row.frame,total(row));
        for (size_t g = 0; g < groups.size(); ++g)
            if (row.pass[g] >= .005f) ImGui::Text("%s  %.2f ms",groups[g].name,row.pass[g]);
        ImGui::EndTooltip();
    }

    void table(float width, const Row& mean) const {
        ImGui::TextDisabled("Média de %zu quadros, em ms. Linha branca: quadro inteiro.",count_);
        const float mark = std::round(ImGui::GetTextLineHeight()*.6f), gap = std::round(mark*.8f), half = width/2;
        const float left = ImGui::GetCursorPosX();
        const size_t lines = (groups.size()+1)/2;
        for (size_t i = 0; i < groups.size(); ++i) {
            // Lê-se por coluna, na mesma ordem das camadas do gráfico.
            const size_t g = i/2+(i%2)*lines;
            const float x = left+(i%2 ? half : 0);
            if (i%2) ImGui::SameLine();
            ImGui::SetCursorPosX(x);
            const auto at = ImGui::GetCursorScreenPos();
            const float y = at.y+std::round((ImGui::GetTextLineHeight()-mark)/2);
            ImGui::GetWindowDrawList()->AddRectFilled({at.x,y},{at.x+mark,y+mark},groups[g].color);
            ImGui::SetCursorPosX(x+mark+gap);
            ImGui::TextUnformatted(groups[g].name);
            char value[16];
            std::snprintf(value,sizeof(value),"%.2f",mean.pass[g]);
            ImGui::SameLine();
            ImGui::SetCursorPosX(x+half-gap-ImGui::CalcTextSize(value).x);
            ImGui::TextUnformatted(value);
        }
    }
};
} // namespace venn
