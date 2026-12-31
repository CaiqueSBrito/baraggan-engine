#pragma once

#include <glm/vec3.hpp>
#include <nlohmann/json.hpp>

#include <cmath>
#include <stdexcept>
#include <string>
#include <string_view>

namespace venn::intelligence {
inline constexpr char transientHelpKey[] = "percepcoes_transitorias";
inline constexpr int transientHelpVersion = 4;

struct HelpSnapshot {
    double instant, age;
    float confidence;
    glm::dvec3 global;
    std::string_view source;
    bool fulfilled;
};

template<class Voice>
HelpSnapshot readHelpSnapshot(const nlohmann::json& help, const std::string& at, Voice recognizes, bool transient = false) {
    const auto invalid = [&](std::string_view detail) { throw std::invalid_argument(at + ": " + std::string(detail)); };
    if (!help.is_object() || help.size() != 7) invalid("campos inválidos");
    for (auto* key : {"formato", "instante", "idade", "confianca", "ponto", "fonte", "cumprido"})
        if (!help.contains(key)) invalid("campos inválidos");
    if (!help["formato"].is_number_integer() || help["formato"] != 1) invalid("versão desconhecida");
    const auto number = [&](const nlohmann::json& value) {
        if (!value.is_number()) invalid("número inválido");
        const double parsed = value.get<double>();
        if (!std::isfinite(parsed)) invalid("número inválido");
        return parsed;
    };
    const auto instant = number(help["instante"]), age = number(help["idade"]), confidence = number(help["confianca"]);
    if (instant < 0 || age < 0 || age > 30 || confidence < 0 || confidence > 1) invalid("valores fora da faixa");
    const auto& point = help["ponto"];
    if (!point.is_array() || point.size() != 3) invalid("ponto inválido");
    const glm::dvec3 global{number(point[0]), number(point[1]), number(point[2])};
    if (!help["fonte"].is_string() || help["fonte"].get_ref<const std::string&>().empty() || !help["cumprido"].is_boolean())
        invalid("fonte ou cumprimento inválido");
    const auto& source = help["fonte"].get_ref<const std::string&>();
    if (!recognizes(source)) invalid("voz desconhecida");
    const bool fulfilled = help["cumprido"].get<bool>();
    if (transient && fulfilled) invalid("percepção transitória já cumprida");
    return {instant, age, float(confidence), global, source, fulfilled};
}
} // namespace venn::intelligence
