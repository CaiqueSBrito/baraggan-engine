#pragma once

#include "../world/origin_frame.hpp"
#include <nlohmann/json_fwd.hpp>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>

namespace venn {
class Machine;
namespace intelligence { class Package; }

namespace diagnostics {
// O início pedido cai fora da cena, sem piso perto dos pés ou onde o corpo não cabe.
struct IntelligenceStartError : std::runtime_error { using std::runtime_error::runtime_error; };

class IntelligenceStage {
public:
    IntelligenceStage(const nlohmann::json& scenario, std::shared_ptr<const intelligence::Package> candidate);
    ~IntelligenceStage();
    IntelligenceStage(const IntelligenceStage&) = delete;
    IntelligenceStage& operator=(const IntelligenceStage&) = delete;
    const Machine* machine() const;
    const std::filesystem::path& scenePackage() const;
    GlobalPoint global(glm::vec3 local) const;
    // O que a cena tem e o ensaio não simula, e cada blueprint que parou; sem repetição.
    std::span<const std::string> notes() const;
    void step(std::uint32_t tick);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace diagnostics
} // namespace venn
