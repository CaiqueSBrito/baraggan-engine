#pragma once
#include "height_grid.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <glm/geometric.hpp>
#include <glm/vec3.hpp>
#include <limits>
#include <optional>
#include <utility>

namespace venn {

// Interseção do raio `eye + t * direction` com a superfície da grade. `distance` é o parâmetro t;
// `normal` é unitária e voltada para cima.
struct HeightHit {
    float distance;
    glm::vec3 normal;
};

namespace detail {

inline constexpr double kParallelEps = 1e-12;
inline constexpr double kBaryEps = 1e-9;

// Intervalo aceito por cellCoord em um eixo, incluindo a mesma tolerância nas bordas.
struct AxisRange {
    double low;
    double high;
};

inline AxisRange axisRange(double origin, double spacing, uint32_t count) {
    const double end = origin + static_cast<double>(count) * spacing;
    const double low = std::min(origin, static_cast<double>(static_cast<float>(origin)));
    const double high = std::max(end, static_cast<double>(static_cast<float>(end)));
    const double lowTol = 4.0 * (std::nextafter(std::fabs(low), INFINITY) - std::fabs(low));
    const double highTol = 4.0 * (std::nextafter(std::fabs(high), INFINITY) - std::fabs(high));
    return {low - lowTol, high + highTol};
}

// Restringe [t0, t1] aos instantes em que `p + t * v` fica dentro de `r`. Eixo paralelo só vale se `p` estiver dentro.
inline bool clipAxis(double p, double v, AxisRange r, double& t0, double& t1) {
    if (v == 0.0) return p >= r.low && p <= r.high;
    double a = (r.low - p) / v;
    double b = (r.high - p) / v;
    if (a > b) std::swap(a, b);
    t0 = std::max(t0, a);
    t1 = std::min(t1, b);
    return t0 <= t1;
}

// Estado de um eixo no percurso DDA: passo em células, instante da próxima fronteira e intervalo entre fronteiras.
struct AxisDda {
    long long step;
    double tMax;
    double tDelta;
};

inline AxisDda axisDda(double p, double v, double origin, double spacing, long long cell) {
    if (v == 0.0) return {0, std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity()};
    if (v > 0.0) {
        return {1, (origin + static_cast<double>(cell + 1) * spacing - p) / v, spacing / v};
    }
    return {-1, (origin + static_cast<double>(cell) * spacing - p) / v, -spacing / v};
}

// Célula inicial de `value`, limitada ao intervalo válido do eixo.
inline long long startCell(double value, double origin, double spacing, uint32_t count) {
    const double f = std::floor((value - origin) / spacing);
    return static_cast<long long>(std::clamp(f, 0.0, static_cast<double>(count) - 1.0));
}

// Acerto de um triângulo: plano por produto escalar, domínio baricêntrico medido em XZ (a grade é um campo de alturas).
inline bool triangleHit(glm::dvec3 eye, glm::dvec3 direction, glm::dvec3 a, glm::dvec3 b, glm::dvec3 c,
                        double limit, double& t, glm::dvec3& normal) {
    const glm::dvec3 n = glm::cross(b - a, c - a);
    const double denom = glm::dot(n, direction);
    if (std::fabs(denom) <= kParallelEps * glm::length(n) * glm::length(direction)) return false;

    t = glm::dot(n, a - eye) / denom;
    if (!(t >= 0.0 && t <= limit)) return false;

    const glm::dvec3 q = eye + t * direction;
    const double den = (b.z - c.z) * (a.x - c.x) + (c.x - b.x) * (a.z - c.z);
    const double l1 = ((b.z - c.z) * (q.x - c.x) + (c.x - b.x) * (q.z - c.z)) / den;
    const double l2 = ((c.z - a.z) * (q.x - c.x) + (a.x - c.x) * (q.z - c.z)) / den;
    const double l3 = 1.0 - l1 - l2;
    if (l1 < -kBaryEps || l2 < -kBaryEps || l3 < -kBaryEps) return false;

    normal = n / glm::length(n);
    if (normal.y < 0.0) normal = -normal;
    return true;
}

// Testa os dois triângulos da célula (i, j); ACB tem prioridade no empate da diagonal.
template<class Vertex>
inline bool hitCell(const Vertex& vertex, glm::dvec3 eye, glm::dvec3 direction, double limit,
                    uint32_t i, uint32_t j, HeightHit& out) {
    const glm::dvec3 A = vertex(i, j);
    const glm::dvec3 B = vertex(i + 1, j);
    const glm::dvec3 C = vertex(i, j + 1);
    const glm::dvec3 D = vertex(i + 1, j + 1);

    double t = 0.0;
    glm::dvec3 n(0.0);
    if (triangleHit(eye, direction, A, C, B, limit, t, n) ||
        triangleHit(eye, direction, D, B, C, limit, t, n)) {
        out = HeightHit{static_cast<float>(t), glm::vec3(n)};
        return true;
    }
    return false;
}

template<class V>
inline bool finite(const V& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

} // namespace detail

// Primeiro acerto do raio com a grade para t em [0, limit]. Percorre só as células cruzadas pela projeção XZ do raio.
// `vertex(i, j)` dá o vértice testado: a prévia do pincel usa o relevo anterior ao traço.
template<class Vertex>
inline std::optional<HeightHit> heightRay(const HeightGrid& grid, glm::dvec3 eye, glm::vec3 direction, float limit,
                                          const Vertex& vertex) {
    if (!detail::finite(eye) || !detail::finite(direction) || !std::isfinite(limit) || limit < 0.0f) {
        return std::nullopt;
    }
    const glm::dvec3 o(eye);
    const glm::dvec3 d(direction);
    if (!(glm::dot(d, d) > 0.0)) return std::nullopt;
    const double L = static_cast<double>(limit);

    const detail::AxisRange xr = detail::axisRange(grid.origin.x, grid.spacing, grid.nx);
    const detail::AxisRange zr = detail::axisRange(grid.origin.y, grid.spacing, grid.nz);
    double t0 = 0.0;
    double t1 = L;
    if (!detail::clipAxis(o.x, d.x, xr, t0, t1) || !detail::clipAxis(o.z, d.z, zr, t0, t1)) {
        return std::nullopt;
    }

    const glm::dvec3 p0 = o + t0 * d;
    long long i = detail::startCell(p0.x, grid.origin.x, grid.spacing, grid.nx);
    long long j = detail::startCell(p0.z, grid.origin.y, grid.spacing, grid.nz);
    detail::AxisDda dx = detail::axisDda(o.x, d.x, grid.origin.x, grid.spacing, i);
    detail::AxisDda dz = detail::axisDda(o.z, d.z, grid.origin.y, grid.spacing, j);

    while (true) {
        HeightHit hit{};
        if (detail::hitCell(vertex, o, d, L, static_cast<uint32_t>(i), static_cast<uint32_t>(j), hit)) {
            return hit;
        }

        const double tNext = std::min(dx.tMax, dz.tMax);
        if (tNext > t1) return std::nullopt;

        // Empate de canto avança os dois eixos; eixo paralelo nunca tem tMax finito e não avança.
        if (dx.tMax <= tNext) {
            i += dx.step;
            dx.tMax += dx.tDelta;
        }
        if (dz.tMax <= tNext) {
            j += dz.step;
            dz.tMax += dz.tDelta;
        }
        if (i < 0 || i >= static_cast<long long>(grid.nx) || j < 0 || j >= static_cast<long long>(grid.nz)) {
            return std::nullopt;
        }
    }
}

inline std::optional<HeightHit> heightRay(const HeightGrid& grid, glm::dvec3 eye, glm::vec3 direction, float limit) {
    return heightRay(grid, eye, direction, limit, [&](uint32_t i, uint32_t j) { return grid.vertex(i, j); });
}

} // namespace venn
