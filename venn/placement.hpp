#pragma once

#include <glm/glm.hpp>
#include <cstdint>
#include <string>
#include <string_view>

namespace venn {
enum class DeviceKind : std::uint8_t { Television, Amplifier, Recorder };

// Aparelho posto na casa pelo editor. `position` é a base do modelo.
struct DevicePlacement {
    std::string id;
    DeviceKind kind = DeviceKind::Television;
    glm::vec3 position{0.f};
    float yaw = 0.f;       // Graus.
    glm::vec3 scale{1.f};
};

// Categoria gravada na cena; lança std::runtime_error se for desconhecida.
DeviceKind deviceKind(std::string_view name);
} // namespace venn
