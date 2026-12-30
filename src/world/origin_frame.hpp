#pragma once

#include <cmath>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

namespace venn {

// Pontos em coordenadas de mundo (double) e na base local (float), sem misturar os dois espaços por engano.
struct GlobalPoint {
    glm::dvec3 value;
};
struct LocalPoint {
    glm::vec3 value;
};
struct GlobalXZ {
    glm::dvec2 value;
};
struct LocalXZ {
    glm::vec2 value;
};

// Base horizontal que desloca o mundo para perto do jogador. A altura não entra na base: y passa direto.
// Cada rebase incrementa a revisão, para quem guarda coordenadas locais saber que a base mudou.
class OriginFrame {
public:
    OriginFrame() = default;

    glm::dvec3 global() const { return {origin.x, 0.0, origin.y}; }
    uint64_t revision() const noexcept { return rev; }

    LocalPoint toLocal(GlobalPoint point) const {
        return {{narrow(point.value.x - origin.x), narrow(point.value.y), narrow(point.value.z - origin.y)}};
    }
    LocalXZ toLocal(GlobalXZ point) const {
        return {{narrow(point.value.x - origin.x), narrow(point.value.y - origin.y)}};
    }
    GlobalPoint toGlobal(LocalPoint point) const {
        return {{origin.x + double(point.value.x), double(point.value.y), origin.y + double(point.value.z)}};
    }
    GlobalXZ toGlobal(LocalXZ point) const {
        return {{origin.x + double(point.value.x), origin.y + double(point.value.y)}};
    }

    // Mantém esta base se o jogador ainda estiver dentro do limiar horizontal; senão recentra no ponto exato dele.
    OriginFrame candidate(GlobalPoint player, double threshold) const {
        if (!(threshold > 0.0) || !std::isfinite(threshold))
            throw std::invalid_argument("Limiar da base deve ser positivo e finito");
        if (!std::isfinite(player.value.x) || !std::isfinite(player.value.y) || !std::isfinite(player.value.z))
            throw std::invalid_argument("Ponto do jogador não finito");
        const double dx = player.value.x - origin.x;
        const double dz = player.value.z - origin.y;
        if (std::hypot(dx, dz) <= threshold) return *this;
        OriginFrame next;
        next.origin = {player.value.x, player.value.z};
        next.rev = rev + 1;
        return next;
    }

private:
    static float narrow(double value) {
        if (!std::isfinite(value)) throw std::out_of_range("Coordenada local não finita");
        if (std::abs(value) > double(std::numeric_limits<float>::max()))
            throw std::out_of_range("Coordenada local estoura float");
        return float(value);
    }

    glm::dvec2 origin{};
    uint64_t rev{};
};

} // namespace venn
