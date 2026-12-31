#pragma once
#include <glm/glm.hpp>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <span>
#include <vector>

namespace venn {
// Índice de caixas no plano do piso, em células quadradas. Quem ocupa várias células é visitado
// mais de uma vez; `gather` devolve cada um uma só, em ordem.
class Nearby {
public:
    // `box(i)` devolve o par de cantos, menor e maior, em XZ.
    template<class F> void build(std::size_t count, F&& box) {
        items = count;
        origin = glm::vec2(1e9f);
        glm::vec2 high(-1e9f);
        for (std::size_t i = 0; i < count; ++i) {
            const auto [a,b] = box(i);
            origin = glm::min(origin,a);
            high = glm::max(high,b);
        }
        if (!count) origin = high = {};
        side = std::max(4.f,std::max(high.x-origin.x,high.y-origin.y)/256);
        size = glm::ivec2((high-origin)/side)+1;
        const auto each = [&](auto&& visit) {
            for (std::size_t i = 0; i < count; ++i) {
                const auto [a,b] = box(i);
                const auto lo = cell(a), hi = cell(b);
                for (int y = lo.y; y <= hi.y; ++y) for (int x = lo.x; x <= hi.x; ++x) visit(x+y*size.x,int(i));
            }
        };
        first.assign(std::size_t(size.x)*size.y+1,0);
        each([&](int at, int) { ++first[at+1]; });
        for (std::size_t i = 1; i < first.size(); ++i) first[i] += first[i-1];
        entries.resize(first.back());
        each([&](int at, int i) { entries[first[at]++] = i; });
        std::copy_backward(first.begin(),first.end()-1,first.end());
        first[0] = 0;
    }
    std::size_t count() const { return items; }
    glm::vec2 gridOrigin() const { return origin; }
    float gridSide() const { return side; }
    glm::ivec2 gridSize() const { return size; }
    std::span<const int> offsets() const { return first; }
    std::span<const int> indices() const { return entries; }

    // Visitam até `f` devolver verdadeiro.
    template<class F> bool in(glm::vec2 a, glm::vec2 b, F&& f) const {
        const auto lo = cell(a), hi = cell(b);
        for (int y = lo.y; y <= hi.y; ++y) if (row(y,lo.x,hi.x,f)) return true;
        return false;
    }
    // Células que o segmento cruza, com folga `pad`.
    template<class F> bool along(glm::vec2 a, glm::vec2 b, float pad, F&& f) const {
        const auto low = glm::min(a,b)-pad, high = glm::max(a,b)+pad;
        const auto lo = cell(low), hi = cell(high);
        const float slope = std::abs(b.y-a.y) > 1e-6f ? (b.x-a.x)/(b.y-a.y) : 0;
        for (int y = lo.y; y <= hi.y; ++y) {
            int from = lo.x, to = hi.x;
            if (slope != 0) {
                // As linhas da borda recebem também o que passa por fora da grade.
                const float top = y == 0 ? low.y : origin.y+side*float(y), end = y == size.y-1 ? high.y : origin.y+side*float(y+1);
                const float p = a.x+slope*(std::clamp(top-pad,std::min(a.y,b.y),std::max(a.y,b.y))-a.y);
                const float q = a.x+slope*(std::clamp(end+pad,std::min(a.y,b.y),std::max(a.y,b.y))-a.y);
                from = column(std::min(p,q)-pad);
                to = column(std::max(p,q)+pad);
            }
            if (row(y,from,to,f)) return true;
        }
        return false;
    }
    void gather(glm::vec2 a, glm::vec2 b, std::vector<int>& out) const {
        in(a,b,[&](int i) { out.push_back(i); return false; });
        unique(out);
    }
    void gather(glm::vec2 a, glm::vec2 b, float pad, std::vector<int>& out) const {
        along(a,b,pad,[&](int i) { out.push_back(i); return false; });
        unique(out);
    }

private:
    static void unique(std::vector<int>& out) {
        std::ranges::sort(out);
        out.erase(std::unique(out.begin(),out.end()),out.end());
    }
    int column(float x) const { return std::clamp(int(std::floor((x-origin.x)/side)),0,size.x-1); }
    glm::ivec2 cell(glm::vec2 p) const {
        return glm::clamp(glm::ivec2(glm::floor((p-origin)/side)),glm::ivec2(0),size-1);
    }
    template<class F> bool row(int y, int from, int to, F& f) const {
        for (int k = first[from+y*size.x], end = first[to+y*size.x+1]; k < end; ++k) if (f(entries[k])) return true;
        return false;
    }
    std::size_t items = 0;
    glm::vec2 origin{};
    float side = 4;
    glm::ivec2 size{1};
    std::vector<int> first{0,0}, entries; // Célula por linhas: `first` marca onde cada uma começa.
};
} // namespace venn
