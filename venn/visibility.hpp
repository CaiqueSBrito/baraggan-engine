#pragma once

#include "simplify.hpp"
#include <glm/glm.hpp>
#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

namespace venn {
// VIG9: intervalos contíguos de índices, em coordenadas de repouso.
struct Batch {
    glm::vec3 center, half;
    // Removed é transitório; Detail só afeta a representação de fachadas distantes.
    // Hidden é só do editor: escondida na vista de autoria, sem desenho nem oclusão.
    enum : uint32_t { Occludes = 1, Removed = 2, Detail = 4, Glass = 8, Hidden = 16 };
    uint32_t end, motion, layer, flags;
    bool removed() const { return flags & Removed; }
    bool skipped() const { return flags & (Removed | Hidden); }
    bool glass() const { return flags & Glass; }
};
static_assert(sizeof(Batch) == 40);

struct Bounds {
    glm::vec3 center, half;

    void place(const Batch& b, glm::vec4 pose) {
        const glm::mat2 rotation{{pose.x,pose.y},{-pose.y,pose.x}};
        auto c = rotation * glm::vec2(b.center.x,b.center.z) + glm::vec2(pose.z,pose.w);
        auto r = glm::abs(rotation[0])*b.half.x + glm::abs(rotation[1])*b.half.z;
        center = {c.x,b.center.y,c.y};
        half = {r.x,b.half.y,r.y};
    }
    float distance(glm::vec3 from) const {
        return glm::length(glm::max(glm::abs(center-from)-half,glm::vec3(0)));
    }
};

// Metros cobertos por um pixel a 1 m do olho; em projeção ortográfica, a qualquer distância.
inline float pixelSize(const glm::mat4& vp, float width, float height) {
    const auto rows = glm::transpose(vp);
    return 2.f / std::max(width*glm::length(glm::vec3(rows[0])),height*glm::length(glm::vec3(rows[1])));
}

struct Frustum {
    std::array<glm::vec4,6> planes;

    explicit Frustum(const glm::mat4& vp) {
        // Em Vulkan o plano próximo é z = 0, não z = -w.
        auto r = glm::transpose(vp);
        planes = {r[3]+r[0],r[3]-r[0],r[3]+r[1],r[3]-r[1],r[2],r[3]-r[2]};
    }
    bool sees(const Bounds& box) const {
        for (const auto& p : planes) {
            glm::vec3 n(p);
            if (glm::dot(n,box.center) + p.w + glm::dot(glm::abs(n),box.half) < 0) return false;
        }
        return true;
    }
};

// Pirâmide de oclusão de uma face maciça. Testar a caixa inteira, não
// apenas o centro: um vão parcial ou uma fresta nunca basta para descartá-la.
struct Occluder {
    int axis;
    float sign, distance;
    glm::vec2 low, high;

    static glm::vec2 plane(glm::vec3 p, int axis) {
        return axis == 0 ? glm::vec2(p.y,p.z) : axis == 1 ? glm::vec2(p.x,p.z) : glm::vec2(p.x,p.y);
    }
    bool hides(glm::vec3 relative, glm::vec3 half) const {
        float z = relative[axis]*sign, h = half[axis];
        if (z-h <= distance) return false;
        auto p = plane(relative,axis), r = plane(half,axis);
        return glm::all(glm::greaterThan(p-r,low*z + glm::abs(low)*h)) &&
               glm::all(glm::lessThan(p+r,high*z - glm::abs(high)*h));
    }
};

struct Visibility {
    enum Status : uint8_t { Outside, Visible, Occluded };
    glm::vec3 eye{};
    std::vector<Occluder> walls;
    std::vector<Status> status;
    std::vector<uint8_t> level; // Nível de detalhe de cada lote, igual em todos os passes da câmera.
    uint32_t triangles = 0, hidden = 0;

    void add(const Bounds& b, float near) {
        auto d = b.center-eye;
        int a = b.half.x < b.half.y ? 0 : 1;
        if (b.half.z < b.half[a]) a = 2;
        float z = std::abs(d[a]);
        if (z <= b.half[a]+near) return;
        auto center = Occluder::plane(d,a);
        auto half = Occluder::plane(b.half,a) - .001f;
        walls.push_back({a,glm::sign(d[a]),z,(center-half)/z,(center+half)/z});
    }
    bool covers(const Bounds& b) const {
        for (const auto& wall : walls) if (wall.hides(b.center-eye,b.half)) return true;
        return false;
    }
    // Paredes vistas de uma luz ou sonda; o recorte de cada face fica com quem desenha.
    // `near` é o plano próximo da projeção: o que ele corta não pode ocultar nada.
    // Além de `reach`, o fim da projeção, uma parede também não.
    void gather(const std::vector<Batch>& batches, const std::vector<Bounds>& bounds, glm::vec3 from, float near,
                float reach) {
        eye = from;
        walls.clear();
        for (size_t i = 0; i < batches.size(); ++i)
            if ((batches[i].flags & Batch::Occludes) && !batches[i].skipped() && bounds[i].distance(from) < reach*1.75f)
                add(bounds[i],near);
    }

    // `deviation` é o desvio tolerado a 1 m do olho; `facade`, o alcance dos lotes de detalhe; `reach`, o da vista.
    // Quem mais ocultar a cena entra em `walls` antes de `hide`.
    void select(const std::vector<Batch>& batches, const std::vector<Bounds>& bounds, const Frustum& frustum,
                glm::vec3 from, float deviation, float facade, float reach) {
        eye = from;
        walls.clear();
        status.resize(batches.size());
        level.resize(batches.size());
        for (size_t i = 0; i < batches.size(); ++i) {
            const auto& b = bounds[i];
            const float away = b.distance(eye);
            const bool distant = away > (batches[i].flags & Batch::Detail ? facade : reach);
            level[i] = settle(level[i],deviation*away);
            status[i] = !batches[i].skipped() && !distant && frustum.sees(b) ? Visible : Outside;
            if (status[i] == Visible && (batches[i].flags & Batch::Occludes)) add(b,.03f);
        }
    }

    void hide(const std::vector<Bounds>& bounds, const std::vector<MeshLevels>& levels) {
        // Poucas paredes grandes escondem quase tudo; testar todas as de várias casas custa mais do que poupa.
        constexpr size_t limit = 192;
        if (walls.size() > limit) {
            const auto size = [](const Occluder& w) { return (w.high.x-w.low.x)*(w.high.y-w.low.y); };
            std::ranges::nth_element(walls,walls.begin()+limit,std::greater{},size);
            walls.resize(limit);
        }
        triangles = hidden = 0;
        for (size_t i = 0; i < bounds.size(); ++i) {
            if (status[i] != Visible) continue;
            if (covers(bounds[i])) {
                status[i] = Occluded;
                ++hidden;
            } else triangles += levels[i][level[i]].count/3;
        }
    }
};
}
