#include "renderer.hpp"
#include "../world/room.hpp"
#include "../app/packages.hpp"
#include <SDL3/SDL.h>
#include <nlohmann/json.hpp>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>

namespace venn {
Pose cameraIn(const Renderer& renderer, std::string_view room) {
    std::ifstream index(packagesDir() / "casa.edit.json");
    const auto metadata = nlohmann::json::parse(index);
    const auto& names = metadata.at("rooms");
    const auto name = names.value(std::string(room),std::string(room));
    // No bairro a zona leva a casa no nome; sem casa no pedido, vale a primária, que vem antes.
    const auto local = "/" + std::string(room);
    for (const auto& zone : renderer.room().zones) {
        if (name != zone.name && !std::string_view(zone.name).ends_with(local)) continue;
        const auto& initial = renderer.initial;
        if (renderer.room().zone(initial.eye) == &zone) return {renderer.room().frame.toGlobal(LocalPoint{initial.eye}),initial.forward};
        auto center = .5f*(zone.low+zone.high);
        glm::vec3 eye(center.x,zone.floor+1.58f,center.y);
        auto size = zone.high-zone.low;
        glm::vec3 forward = size.x > size.y ? glm::vec3(1,-.16f,0) : glm::vec3(0,-.16f,1);
        eye -= glm::vec3(forward.x,0,forward.z)*(.32f*std::max(size.x,size.y));
        return {renderer.room().frame.toGlobal(LocalPoint{eye}),glm::normalize(forward)};
    }
    throw std::runtime_error("Ambiente ausente no pacote: " + name);
}

Pose lookPose(glm::dvec3 eye, glm::dvec3 look) {
    const auto finite = [](const auto& v) {
        return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
    };
    if (!finite(eye) || !finite(look))
        throw std::runtime_error("Coordenadas da câmera devem ser finitas");
    const glm::dvec3 delta = look - eye;
    const double length = glm::length(delta);
    if (!std::isfinite(length) || length <= 1e-6)
        throw std::runtime_error("Olho e alvo da câmera não podem coincidir");
    glm::dvec3 dir = delta / length;
    // Renderer::State::camera usa up=(0,1,0); evita colinearidade e NaN em glm::lookAt/cross.
    constexpr double minHorizontal = 2e-3;
    const double horizontal = std::hypot(dir.x, dir.z);
    if (horizontal < minHorizontal) {
        const double sign = dir.y < 0.0 ? -1.0 : 1.0;
        const double vertical = std::sqrt(1.0 - minHorizontal * minHorizontal);
        if (horizontal > 1e-12) {
            const double scale = minHorizontal / horizontal;
            dir = {dir.x * scale, sign * vertical, dir.z * scale};
        } else {
            dir = {0.0, sign * vertical, -minHorizontal};
        }
    }
    constexpr double maxFloat = std::numeric_limits<float>::max();
    if (std::abs(eye.x) > maxFloat || std::abs(eye.y) > maxFloat || std::abs(eye.z) > maxFloat)
        throw std::runtime_error("Olho da câmera fora da faixa local de float");
    return {GlobalPoint{eye}, glm::normalize(glm::vec3(dir))};
}
}
