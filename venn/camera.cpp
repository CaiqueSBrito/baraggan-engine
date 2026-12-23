#include "renderer.hpp"
#include "exploration.hpp"
#include <SDL3/SDL.h>
#include <nlohmann/json.hpp>
#include <filesystem>
#include <fstream>

namespace venn {
Pose cameraIn(const Renderer& renderer, std::string_view room) {
    std::ifstream index(std::filesystem::path(SDL_GetBasePath()) / "casa.edit.json");
    const auto metadata = nlohmann::json::parse(index);
    const auto& names = metadata.at("rooms");
    const auto name = names.value(std::string(room),std::string(room));
    // No bairro a zona leva a casa no nome; sem casa no pedido, vale a primária, que vem antes.
    const auto local = "/" + std::string(room);
    for (const auto& zone : renderer.room().zones) {
        if (name != zone.name && !std::string_view(zone.name).ends_with(local)) continue;
        const auto& initial = renderer.initial;
        if (renderer.room().zone(initial.eye) == &zone) return {initial.eye,initial.forward};
        auto center = .5f*(zone.low+zone.high);
        glm::vec3 eye(center.x,zone.floor+1.58f,center.y);
        auto size = zone.high-zone.low;
        glm::vec3 forward = size.x > size.y ? glm::vec3(1,-.16f,0) : glm::vec3(0,-.16f,1);
        eye -= glm::vec3(forward.x,0,forward.z)*(.32f*std::max(size.x,size.y));
        return {eye,glm::normalize(forward)};
    }
    throw std::runtime_error("Ambiente ausente no pacote: " + name);
}
}
