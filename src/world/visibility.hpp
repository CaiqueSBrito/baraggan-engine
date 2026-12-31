#pragma once

#include "../render/simplify.hpp"
#include <glm/glm.hpp>
#include <algorithm>
#include <array>
#include <cstdint>
#include <chrono>
#include <cstdlib>
#include <string_view>
#include <vector>

namespace venn {
// Byte de movimento a partir do qual o lote é peça articulada do veículo (rigSlot+i; scene/vehicle.py: RIG).
inline constexpr uint32_t rigSlot = 200;
inline constexpr float rigReach = 1.5f; // Metros que a peça aberta pode passar da caixa de repouso.

// VG10: intervalos contíguos de índices, em coordenadas de repouso.
struct Batch {
    glm::vec3 center, half;
    // Removed é transitório; Detail só afeta a representação de fachadas distantes.
    // Hidden é só do editor: escondida na vista de autoria, sem desenho nem oclusão.
    // Pane é pano de janela de um setor: sai no passe de vidro, como o trecho transparente do VG10.
    enum : uint32_t { Occludes = 1, Removed = 2, Detail = 4, Glass = 8, Hidden = 16, Closed = 32, Small = 64, Pane = 128 };
    uint32_t end, motion, layer, flags;
    bool removed() const { return flags & Removed; }
    bool skipped() const { return flags & (Removed | Hidden); }
    bool glass() const { return flags & Glass; }
    bool rigged() const { return motion >= rigSlot; }
    glm::vec3 reach() const { return half + glm::vec3(rigged() ? rigReach : 0.f); }
};
static_assert(sizeof(Batch) == 40);

// O que entra num mapa de sombra. Still e Live repartem a cena entre o parado e o que se move; Fixed e Moving também,
// com o tecido do lado parado, para os mapas de longe, que não o animam.
enum class Layer { All, Still, Live, Fixed, Moving };
inline bool layered(Layer layer, bool cloth, bool mover) {
    switch (layer) {
        case Layer::Still: return !cloth && !mover;
        case Layer::Live: return cloth || mover;
        case Layer::Fixed: return !mover;
        case Layer::Moving: return mover;
        default: return true;
    }
}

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
    // Um oclusor que toca o recorte próximo não pode emprestar toda a sua face à pirâmide.
    bool beyondNear(const Bounds& box) const {
        const auto& p = planes[4];
        const glm::vec3 n(p);
        return glm::dot(n,box.center) + p.w - glm::dot(glm::abs(n),box.half) > .001f * glm::length(n);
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

// Uma faixa do heightfield no LOD assado (RDG1); não depende da grade
// de colisão, que pode ter alturas diferentes sob as ruas.
struct Ridge {
    uint32_t chunk, axis;
    float front, back, left, right, ceiling, floor;
};
static_assert(sizeof(Ridge) == 32);

struct Horizon {
    using Clock = std::chrono::steady_clock;
    static bool configured() {
        const char* setting = std::getenv("VIGILIA_OCCLUSION_TERRAIN");
        return !setting || std::string_view(setting) != "0";
    }
    bool enabled = configured();
    uint32_t tested{}, hidden{};
    Clock::duration cpu{};
    std::vector<Occluder> cones;

    void reset() {
        cones.clear();
        tested = hidden = 0;
        cpu = {};
    }
    // `over`: o olho está comprovadamente acima deste mesmo bloco de terreno. A própria vista
    // faz então o papel da primeira seção: basta passar abaixo da segunda.
    void add(const Ridge& r, glm::vec3 eye, bool over = false) {
        if (!enabled || r.axis > 2 || r.axis == 1) return;
        const int axis = int(r.axis), side = 2-axis;
        const float sign = r.back > r.front ? 1.f : -1.f;
        const float a = sign*(r.front-eye[axis]), b = sign*(r.back-eye[axis]);
        over = over && r.left < eye[side] && eye[side] < r.right;
        if (!(over ? b > .5f : a > .5f && b > a)) return;
        // Os raios devem passar ACIMA de toda a primeira seção e ABAIXO
        // da segunda, sem sair da faixa em nenhuma delas. Continuidade
        // garante interseção entre as duas, mesmo olhando de cima.
        const float pad = .02f + .000002f*std::max({std::abs(eye.x),std::abs(eye.y),std::abs(eye.z),b});
        const float l = r.left-eye[side]+pad, h = r.right-eye[side]-pad;
        const float low = over ? l/b : std::max(l/a,l/b), high = over ? h/b : std::min(h/a,h/b);
        // Mais íngreme do que -64 já não alcança a segunda seção dentro da vista.
        const float bottom = over ? -64.f : (r.ceiling-eye.y+pad)/a, top = (r.floor-eye.y-pad)/b;
        if (!(low < high && bottom < top)) return;
        cones.push_back({axis,sign,b+pad,axis ? glm::vec2(low,bottom) : glm::vec2(bottom,low),
                                        axis ? glm::vec2(high,top) : glm::vec2(top,high)});
    }
    void limit() {
        constexpr size_t budget = 64;
        if (cones.size() <= budget) return;
        std::ranges::nth_element(cones,cones.begin()+budget,std::greater{},[](const Occluder& o) {
            const auto span = o.high-o.low;
            return span.x*span.y;
        });
        cones.resize(budget);
    }
    bool covers(const Bounds& box, glm::vec3 eye) {
        if (cones.empty()) return false;
        const auto start = Clock::now();
        ++tested;
        const auto relative = box.center-eye;
        const auto half = box.half+glm::vec3(.02f)+glm::abs(box.center)*.000002f;
        const bool hit = std::ranges::any_of(cones,[&](const Occluder& o) { return o.hides(relative,half); });
        hidden += hit;
        cpu += Clock::now()-start;
        return hit;
    }
};

struct Visibility {
    Horizon horizon;
    // Candidatos antes da oclusão; não misturar lotes e blocos inteiros.
    uint32_t rejectedFrustum{}, rejectedDistance{}, fading{}, rejectedChunks{}, distantChunks{};
    std::array<uint32_t,simplerErrors.size()+1> lod{};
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
        horizon.reset();
        rejectedFrustum = rejectedDistance = fading = rejectedChunks = distantChunks = 0;
        lod.fill(0);
        status.resize(batches.size());
        level.resize(batches.size());
        for (size_t i = 0; i < batches.size(); ++i) {
            const auto& b = bounds[i];
            const float away = b.distance(eye);
            const bool distant = away > (batches[i].flags & Batch::Detail ? facade : reach);
            level[i] = settle(level[i],deviation*away);
            status[i] = Outside;
            if (batches[i].skipped()) continue;
            if (distant) { ++rejectedDistance; continue; }
            if (!frustum.sees(b)) { ++rejectedFrustum; continue; }
            status[i] = Visible;
            ++lod[level[i]];
            if ((batches[i].flags & Batch::Occludes) && frustum.beyondNear(b)) add(b,.03f);
        }
    }

    void hide(const std::vector<Bounds>& bounds, const std::vector<MeshLevels>& levels,
              const std::vector<Batch>& batches) {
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
            if (covers(bounds[i]) || (!batches[i].motion && horizon.covers(bounds[i],eye))) {
                status[i] = Occluded;
                ++hidden;
            } else triangles += levels[i][level[i]].count/3;
        }
    }
};
}
