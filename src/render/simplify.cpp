#include "simplify.hpp"
#include "../../scene/vertex.hpp"
#include <glm/glm.hpp>
#include <meshoptimizer.h>
#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <numeric>
#include <thread>

namespace venn {
namespace {
// Metros de desvio equivalentes a uma unidade de cada atributo. A luz é gravada por
// vértice: sem ela no erro, uma parede plana perderia o próprio sombreamento.
constexpr float normalWeight = .05f;
constexpr size_t attributes = 11;
constexpr size_t smallest = 3*128; // abaixo disto o custo do triângulo não aparece

float brightness(uint32_t rgb) {
    return float((rgb & 255) + (rgb>>8 & 255) + (rgb>>16 & 255)) / (3.f*255.f);
}

// Ilhas de UV de uma malha e quantos metros de superfície cada uma estica por unidade de textura.
// Um só fator por malha não serve: num mesmo modelo, um rótulo estica dezenas de vezes mais que o corpo.
struct Charts {
    struct Chart { uint32_t parent; float area, stretch; };
    std::vector<Chart> charts;

    uint32_t root(uint32_t i) {
        while (charts[i].parent != i) i = charts[i].parent = charts[charts[i].parent].parent;
        return i;
    }
    void measure(std::span<const Vertex> vertices, std::span<const uint32_t> indices) {
        constexpr float most = 32.f*32.f;
        charts.resize(vertices.size());
        for (uint32_t i = 0; i < charts.size(); ++i) charts[i] = {i,0,0};
        for (size_t i = 0; i < indices.size(); i += 3)
            for (int k : {1,2}) charts[root(indices[i+k])].parent = root(indices[i]);
        for (size_t i = 0; i < indices.size(); i += 3) {
            const auto &a = vertices[indices[i]], &b = vertices[indices[i+1]], &c = vertices[indices[i+2]];
            const auto p = b.position-a.position, q = c.position-a.position;
            const auto s = b.uv-a.uv, t = c.uv-a.uv;
            const float area = glm::length(glm::cross(p,q)), turn = 1/(s.x*t.y-s.y*t.x);
            const auto u = (p*t.y-q*s.y)*turn, v = (q*s.x-p*t.x)*turn;
            const float uu = glm::dot(u,u), vv = glm::dot(v,v), uv = glm::dot(u,v);
            const float widest = .5f*(uu+vv+std::sqrt((uu-vv)*(uu-vv)+4*uv*uv));
            auto& chart = charts[root(indices[i])];
            chart.area += area;
            chart.stretch += area*std::min(most,widest); // UV sem área fica no teto, inclusive com NaN
        }
    }
    float scale(uint32_t vertex) {
        const auto& chart = charts[root(vertex)];
        return chart.area > 0 ? std::sqrt(chart.stretch/chart.area) : 0;
    }
};

// Distância de cada vértice à camada mais próxima em frente ou atrás dele: rótulo sobre frasco, verso
// de folha. Simplificadas cada uma por si, uma atravessaria a outra e a diferença se vê de longe.
struct Layers {
    static constexpr float reach = simplerErrors.back();
    std::vector<float> gaps;
    std::vector<uint32_t> starts, order;

    static glm::ivec3 cell(glm::vec3 p) { return glm::ivec3(glm::floor(p/(4*reach))); }
    uint32_t bucket(glm::ivec3 c) const {
        return (uint32_t(c.x)*73856093u ^ uint32_t(c.y)*19349663u ^ uint32_t(c.z)*83492791u) & uint32_t(starts.size()-2);
    }
    void measure(std::span<const Vertex> vertices, std::span<const uint32_t> indices) {
        gaps.assign(vertices.size(),reach);
        order.resize(vertices.size());
        starts.assign(std::bit_ceil(vertices.size())+1,0);
        for (const auto& v : vertices) ++starts[bucket(cell(v.position))];
        std::partial_sum(starts.begin(),starts.end(),starts.begin());
        for (uint32_t i = 0; i < vertices.size(); ++i) order[--starts[bucket(cell(vertices[i].position))]] = i;
        for (size_t i = 0; i < indices.size(); i += 3) {
            const auto a = vertices[indices[i]].position;
            const auto p = vertices[indices[i+1]].position-a, q = vertices[indices[i+2]].position-a;
            auto n = glm::cross(p,q);
            const float area = glm::length(n);
            if (area <= 0) continue;
            n /= area;
            const auto across = glm::cross(q,n)/area, along = glm::cross(n,p)/area;
            auto test = [&](uint32_t id) {
                const auto d = vertices[id].position-a;
                const float gap = std::abs(glm::dot(d,n));
                if (gap >= reach || gap < 2e-5f) return; // no mesmo plano não há o que atravessar
                const float u = glm::dot(d,across), v = glm::dot(d,along);
                if (u < -.01f || v < -.01f || u+v > 1.01f || std::abs(glm::dot(vertices[id].normal,n)) < .5f) return;
                gaps[id] = std::min(gaps[id],gap);
                for (int k = 0; k < 3; ++k) gaps[indices[i+k]] = std::min(gaps[indices[i+k]],gap);
            };
            const auto low = cell(a+glm::min(glm::min(p,q),glm::vec3(0))-reach);
            const auto high = cell(a+glm::max(glm::max(p,q),glm::vec3(0))+reach);
            const auto size = glm::vec3(high-low+1);
            if (size.x*size.y*size.z > float(vertices.size())) {
                for (uint32_t id = 0; id < vertices.size(); ++id) test(id);
                continue;
            }
            for (int x = low.x; x <= high.x; ++x)
                for (int y = low.y; y <= high.y; ++y)
                    for (int z = low.z; z <= high.z; ++z) {
                        const auto b = bucket({x,y,z});
                        for (auto k = starts[b]; k < starts[b+1]; ++k) test(order[k]);
                    }
        }
    }
};

using Levels = std::array<std::vector<uint32_t>,simplerErrors.size()>;

struct Reducer {
    std::vector<float> values;
    std::vector<uint32_t> local;
    std::vector<uint8_t> locked;
    Charts charts;
    Layers layers;

    void reduce(std::span<const Vertex> vertices, std::span<const uint32_t> source, float light, Levels& levels) {
        const auto [low,high] = std::ranges::minmax(source);
        const auto part = vertices.subspan(low,high-low+1);
        local.assign(source.begin(),source.end());
        for (auto& i : local) i -= low;
        charts.measure(part,local);
        layers.measure(part,local);
        values.clear();
        for (uint32_t i = 0; i < part.size(); ++i) {
            const auto& v = part[i];
            const auto uv = v.uv*charts.scale(i);
            values.insert(values.end(),{v.normal.x,v.normal.y,v.normal.z,uv.x,uv.y,v.occlusion,v.sky,
                brightness(v.day),brightness(v.dusk),brightness(v.night),brightness(v.lamp)});
        }
        const float* positions = &part[0].position.x;
        // A biblioteca mede os atributos na escala normalizada da malha.
        const float extent = meshopt_simplifyScale(positions,part.size(),sizeof(Vertex));
        if (extent <= 0) return;
        std::array<float,attributes> scaled{normalWeight,normalWeight,normalWeight,1,1,
            light,light,light,light,light,light};
        for (auto& w : scaled) w /= extent;
        float reached = 0;
        locked.resize(part.size());
        for (size_t l = 0; l < levels.size(); ++l) {
            std::ranges::transform(layers.gaps,locked.begin(),[&](float gap) {
                return uint8_t(gap < simplerErrors[l] ? meshopt_SimplifyVertex_Lock : 0);
            });
            auto& out = levels[l];
            out.resize(local.size());
            out.resize(meshopt_simplifyWithAttributes(out.data(),local.data(),local.size(),positions,part.size(),
                sizeof(Vertex),values.data(),attributes*sizeof(float),scaled.data(),attributes,locked.data(),0,
                simplerErrors[l]-reached,meshopt_SimplifyErrorAbsolute | meshopt_SimplifyPrune,nullptr));
            reached = simplerErrors[l];
            local = out;
            for (auto& i : out) i += low;
        }
    }
};
}

SimplerMeshes simplify(std::span<const Vertex> vertices, std::span<const uint32_t> indices,
                       std::span<const MeshSource> meshes, float light, uint32_t workers, std::stop_token stop) {
    std::vector<Levels> reduced(meshes.size());
    {
        std::atomic<size_t> next{0};
        auto work = [&] {
            Reducer reducer;
            for (size_t i; !stop.stop_requested() && (i = next.fetch_add(1,std::memory_order_relaxed)) < meshes.size();)
                if (const auto& [range,whole] = meshes[i]; !whole && range.count >= smallest)
                    reducer.reduce(vertices,indices.subspan(range.first,range.count),light,reduced[i]);
        };
        std::vector<std::jthread> threads(std::max(workers ? workers : std::thread::hardware_concurrency(),1u)-1);
        for (auto& t : threads) t = std::jthread(work);
        work();
    }
    SimplerMeshes result;
    result.levels.resize(meshes.size());
    for (size_t i = 0; i < meshes.size(); ++i) result.levels[i].fill(meshes[i].range);
    for (size_t l = 0; l < simplerErrors.size(); ++l)
        for (size_t i = 0; i < meshes.size(); ++i) {
            const auto& [range,whole] = meshes[i];
            if (whole) continue;
            std::span<const uint32_t> source = reduced[i][l];
            if (range.count < smallest) source = indices.subspan(range.first,range.count);
            result.levels[i][l+1] = {uint32_t(indices.size()+result.indices.size()),uint32_t(source.size())};
            result.indices.insert(result.indices.end(),source.begin(),source.end());
        }
    return result;
}
}
