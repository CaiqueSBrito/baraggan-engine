#pragma once

#include "../world/height_grid.hpp"
#include <algorithm>
#include <charconv>
#include <format>
#include <unordered_map>

// Prévia transitória do pincel enquanto o botão está apertado: as fórmulas de scene/terrain_brush.py sobre o relevo
// já composto. O resultado validado e gravado continua sendo o da sessão, que substitui este ao soltar.
namespace venn {

class BrushStroke {
public:
    // Mesma ordem das ferramentas do painel de terreno.
    enum Tool { Raise, Lower, Smooth, Level, Ramp, Noise, Spawn, Paint, Mask };
    struct Setup {
        int tool = Raise;
        float radius = 1, strength = 1, softness = .5f, amount = 1, level = 0;
        float ramp[2] = {0,1};
        float frequency = .1f, amplitude = 1;
        uint32_t seed = 1;
        int channel = -1; // Índice do material pintado na paleta.
    };
    using Protection = std::unordered_map<size_t,float>; // Máscara da camada por índice de vértice; ausente vale 1.

    void begin(std::shared_ptr<const HeightGrid> source, const Setup& values, Protection mask) {
        clear();
        grid = std::move(source);
        setup = values;
        protection = std::move(mask);
    }
    void clear() {
        grid.reset();
        touched.clear();
        protection.clear();
        done = 0;
    }
    bool active() const { return bool(grid); }

    // Vértice como estava antes do traço: o raio do mouse não persegue o relevo que o próprio traço levanta.
    glm::dvec3 vertex(uint32_t i, uint32_t j) const {
        return {grid->origin.x+double(i)*grid->spacing, original(i,j), grid->origin.y+double(j)*grid->spacing};
    }

    // Junta os pontos novos do traçado. O recorte devolvido vale até a próxima chamada, e o chamador o aplica na grade
    // antes dela: os vértices fora do que mudou são relidos de lá. A rampa usa só o primeiro e o último ponto.
    std::optional<HeightRect> extend(std::span<const glm::vec2> path) {
        if (!grid || path.size() <= done) return {};
        Box dirty;
        if (setup.tool == Ramp) {
            for (auto& [key,sample] : touched) {
                sample.distance2 = std::numeric_limits<double>::infinity();
                sample.height = sample.base;
                dirty.add(uint32_t(key%row()),uint32_t(key/row()));
            }
            if (path.front() != path.back()) touch(path.front(),path.back(),dirty);
        } else {
            for (size_t k = done; k < path.size(); ++k) touch(path[k ? k-1 : 0],path[k],dirty);
        }
        done = path.size();
        return cut(dirty);
    }

private:
    using Mix = HeightGrid::Paint; // `Paint` já é a ferramenta.
    struct Sample {
        double distance2 = std::numeric_limits<double>::infinity(); // Menor distância ao traçado.
        float base = 0, height = 0;
        Mix before{}, paint{};
    };
    struct Box {
        uint32_t x0 = UINT32_MAX, z0 = UINT32_MAX, x1 = 0, z1 = 0;
        void add(uint32_t i, uint32_t j) {
            x0 = std::min(x0,i);
            z0 = std::min(z0,j);
            x1 = std::max(x1,i);
            z1 = std::max(z1,j);
        }
    };
    std::shared_ptr<const HeightGrid> grid;
    Setup setup;
    Protection protection;
    std::unordered_map<size_t,Sample> touched;
    std::vector<float> heights;
    std::vector<Mix> paint;
    size_t done = 0;

    size_t row() const { return size_t(grid->nx)+1; }
    float original(uint32_t i, uint32_t j) const {
        const auto found = touched.find(size_t(j)*row()+i);
        return found != touched.end() ? found->second.base : grid->rawHeight(i,j);
    }

    void touch(glm::vec2 from, glm::vec2 to, Box& dirty) {
        const glm::dvec2 a(from), b(to), edge = b-a;
        const double radius = setup.radius, spacing = grid->spacing, length2 = glm::dot(edge,edge);
        const auto low = [&](double v, double origin) { return int64_t(std::max(0.,std::ceil((v-radius-origin)/spacing))); };
        const auto high = [&](double v, double origin, uint32_t count) {
            return int64_t(std::min(double(count),std::floor((v+radius-origin)/spacing)));
        };
        const int64_t i0 = low(std::min(a.x,b.x),grid->origin.x), i1 = high(std::max(a.x,b.x),grid->origin.x,grid->nx);
        const int64_t j0 = low(std::min(a.y,b.y),grid->origin.y), j1 = high(std::max(a.y,b.y),grid->origin.y,grid->nz);
        for (int64_t j = j0; j <= j1; ++j) {
            const double z = grid->origin.y+double(j)*spacing;
            for (int64_t i = i0; i <= i1; ++i) {
                const double x = grid->origin.x+double(i)*spacing;
                const double t = length2 > 0 ? std::clamp(((x-a.x)*edge.x+(z-a.y)*edge.y)/length2,0.,1.) : 0.;
                const glm::dvec2 gap = glm::dvec2(x,z)-(a+t*edge);
                const double distance2 = glm::dot(gap,gap);
                if (distance2 > radius*radius) continue;
                const size_t key = size_t(j)*row()+size_t(i);
                const auto [found,fresh] = touched.try_emplace(key);
                Sample& sample = found->second;
                if (fresh) {
                    sample.base = sample.height = grid->rawHeight(uint32_t(i),uint32_t(j));
                    if (!grid->paint.empty()) sample.before = sample.paint = grid->paint[key];
                }
                if (!(distance2 < sample.distance2)) continue; // Empate fica com o primeiro trecho.
                sample.distance2 = distance2;
                apply(sample,uint32_t(i),uint32_t(j),x,z,t);
                dirty.add(uint32_t(i),uint32_t(j));
            }
        }
    }

    double falloff(double distance) const {
        const double radius = setup.radius, softness = setup.softness;
        if (softness == 0) return distance <= radius ? 1 : 0;
        const double ratio = distance/radius, edge = 1-softness;
        if (ratio >= 1) return 0;
        if (ratio <= edge) return 1;
        const double x = (ratio-edge)/softness;
        return 1-x*x*(3-2*x);
    }

    void apply(Sample& sample, uint32_t i, uint32_t j, double x, double z, double t) const {
        double weight = double(setup.strength)*falloff(std::sqrt(sample.distance2));
        if (const auto found = protection.find(size_t(j)*row()+i); found != protection.end()) weight *= found->second;
        if (setup.tool == Paint) {
            if (setup.channel < 0 || grid->paint.empty()) return;
            sample.paint = blend(sample.before,weight);
            return;
        }
        if (setup.tool > Noise) return;
        const double current = sample.base;
        double delta = 0;
        switch (setup.tool) {
        case Raise: delta = setup.amount; break;
        case Lower: delta = -double(setup.amount); break;
        case Smooth: delta = mean(i,j)-current; break;
        case Level: delta = setup.level-current; break;
        case Ramp: delta = setup.ramp[0]+(double(setup.ramp[1])-setup.ramp[0])*t-current; break;
        default: delta = double(setup.amplitude)*noise(x*setup.frequency,z*setup.frequency); break;
        }
        const float next = float(current+delta*weight);
        if (std::isfinite(next)) sample.height = next;
    }

    // Média 3x3 das alturas anteriores ao traço, recortada à grade.
    double mean(uint32_t i, uint32_t j) const {
        double total = 0;
        int count = 0;
        for (uint32_t z = j ? j-1 : 0; z <= std::min(grid->nz,j+1); ++z)
            for (uint32_t x = i ? i-1 : 0; x <= std::min(grid->nx,i+1); ++x, ++count) total += original(x,z);
        return total/count;
    }

    // O material escolhido toma `weight` da mistura; os pesos seguem somando 255. Um sétimo material na amostra
    // não cabe: a prévia a deixa como está, e a gravação recusa a região.
    Mix blend(const Mix& before, double weight) const {
        const auto chosen = uint8_t(setup.channel);
        std::array<std::pair<uint8_t,double>,7> exact{};
        size_t count = 0;
        bool present = false;
        for (size_t k = 0; k < before.ids.size(); ++k) {
            if (!before.weights[k]) continue;
            double share = before.weights[k]*(1-weight);
            if (before.ids[k] == chosen) {
                share += 255*weight;
                present = true;
            }
            exact[count++] = {before.ids[k],share};
        }
        if (!present) exact[count++] = {chosen,255*weight};
        std::sort(exact.begin(),exact.begin()+std::ptrdiff_t(count)); // Ordem do catálogo, como na publicação.
        std::array<int,7> units{};
        int total = 0;
        for (size_t k = 0; k < count; ++k) total += units[k] = int(exact[k].second);
        for (; total < 255; ++total) { // O que o corte deixou vai aos maiores restos.
            size_t best = 0;
            for (size_t k = 1; k < count; ++k) if (exact[k].second-units[k] > exact[best].second-units[best]) best = k;
            ++units[best];
            exact[best].second = units[best];
        }
        Mix out;
        out.weights = {};
        size_t used = 0;
        for (size_t k = 0; k < count; ++k) {
            if (!units[k]) continue;
            if (used == out.ids.size()) return before;
            out.ids[used] = exact[k].first;
            out.weights[used++] = uint8_t(units[k]);
        }
        return out;
    }

    // BLAKE2s de um bloco com saída de 4 bytes: o mesmo sorteio de cantos de terrain_brush._corner.
    static uint32_t blake2s(std::string_view text) {
        static constexpr uint32_t iv[8] = {0x6A09E667,0xBB67AE85,0x3C6EF372,0xA54FF53A,0x510E527F,0x9B05688C,0x1F83D9AB,0x5BE0CD19};
        static constexpr uint8_t sigma[10][16] = {
            {0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15},{14,10,4,8,9,15,13,6,1,12,0,2,11,7,5,3},
            {11,8,12,0,5,2,15,13,10,14,3,6,7,1,9,4},{7,9,3,1,13,12,11,14,2,6,5,10,4,0,15,8},
            {9,0,5,7,2,4,10,15,14,1,11,12,6,8,3,13},{2,12,6,10,0,11,8,3,4,13,7,5,15,14,1,9},
            {12,5,1,15,14,13,4,10,0,7,6,3,9,2,8,11},{13,11,7,14,12,1,3,9,5,0,15,4,8,6,2,10},
            {6,15,14,9,11,3,0,8,12,2,13,7,1,4,10,5},{10,2,8,4,7,6,1,5,15,11,9,14,3,12,13,0}};
        uint32_t m[16]{};
        for (size_t i = 0; i < std::min<size_t>(text.size(),64); ++i) m[i/4] |= uint32_t(uint8_t(text[i])) << (8*(i%4));
        const uint32_t start = iv[0]^0x01010004u;
        uint32_t v[16] = {start,iv[1],iv[2],iv[3],iv[4],iv[5],iv[6],iv[7],iv[0],iv[1],iv[2],iv[3],
                          iv[4]^uint32_t(text.size()),iv[5],~iv[6],iv[7]};
        const auto mix = [&](int a, int b, int c, int d, uint32_t x, uint32_t y) {
            v[a] += v[b]+x;
            v[d] = std::rotr(v[d]^v[a],16);
            v[c] += v[d];
            v[b] = std::rotr(v[b]^v[c],12);
            v[a] += v[b]+y;
            v[d] = std::rotr(v[d]^v[a],8);
            v[c] += v[d];
            v[b] = std::rotr(v[b]^v[c],7);
        };
        for (const auto& s : sigma) {
            mix(0,4,8,12,m[s[0]],m[s[1]]);
            mix(1,5,9,13,m[s[2]],m[s[3]]);
            mix(2,6,10,14,m[s[4]],m[s[5]]);
            mix(3,7,11,15,m[s[6]],m[s[7]]);
            mix(0,5,10,15,m[s[8]],m[s[9]]);
            mix(1,6,11,12,m[s[10]],m[s[11]]);
            mix(2,7,8,13,m[s[12]],m[s[13]]);
            mix(3,4,9,14,m[s[14]],m[s[15]]);
        }
        return start^v[0]^v[8];
    }

    double noise(double px, double pz) const {
        const double i = std::floor(px), j = std::floor(pz);
        const auto smooth = [](double t) { return t*t*(3-2*t); };
        const double fx = smooth(px-i), fz = smooth(pz-j);
        const auto corner = [&](int64_t x, int64_t z) {
            char text[64];
            const auto end = std::format_to_n(text,sizeof(text),"{}:{}:{}",setup.seed,x,z).out;
            return blake2s({text,end})/2147483647.5-1.;
        };
        const auto x = int64_t(i), z = int64_t(j);
        const double a = corner(x,z), b = corner(x+1,z), c = corner(x,z+1), d = corner(x+1,z+1);
        const double near = a+(b-a)*fx, far = c+(d-c)*fx;
        return near+(far-near)*fz;
    }

    std::optional<HeightRect> cut(const Box& box) {
        const bool sculpting = setup.tool <= Noise;
        const bool painting = setup.tool == Paint && setup.channel >= 0 && !grid->paint.empty();
        if (box.x0 > box.x1 || (!sculpting && !painting)) return {};
        const uint32_t width = box.x1-box.x0+1, depth = box.z1-box.z0+1;
        heights.clear();
        paint.clear();
        for (uint32_t j = box.z0; j <= box.z1; ++j)
            for (uint32_t i = box.x0; i <= box.x1; ++i) {
                const size_t key = size_t(j)*row()+i;
                const auto found = touched.find(key);
                const bool kept = found == touched.end();
                if (sculpting) heights.push_back(kept ? grid->rawHeight(i,j) : found->second.height);
                else paint.push_back(kept ? grid->paint[key] : found->second.paint);
            }
        return HeightRect{box.x0,box.z0,width,depth,std::as_bytes(std::span(heights)),std::as_bytes(std::span(paint))};
    }
};
}
