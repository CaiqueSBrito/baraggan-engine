#pragma once

#include <nlohmann/json_fwd.hpp>
#include <cstdint>
#include <iosfwd>
#include <memory>
#include <string_view>

namespace venn::intelligence { class Package; }

namespace venn::diagnostics {
void validateIntelligenceScenario(const nlohmann::json& scenario);
nlohmann::json explainIntelligence(std::string_view individual, const nlohmann::json& trace);
nlohmann::json compareIntelligenceReplay(const nlohmann::json& expected, const nlohmann::json& actual);
nlohmann::json measureIntelligenceScenario(const nlohmann::json& scenario,
    std::shared_ptr<const intelligence::Package> package, std::uint32_t population, std::uint32_t warmupTicks);
int intelligenceTool(std::istream& in, std::ostream& out, std::string_view engine, std::string_view logicRevision);
} // namespace venn::diagnostics
