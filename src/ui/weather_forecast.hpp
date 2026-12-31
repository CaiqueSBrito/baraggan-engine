#pragma once

#include "../world/weather.hpp"
#include <string_view>
#include <utility>

namespace venn::ui {

inline std::string_view weatherTendency(WeatherRegime regime) {
    switch (regime) {
    case WeatherRegime::Clear: return "Céu aberto";
    case WeatherRegime::Broken: return "Parcialmente nublado";
    case WeatherRegime::Overcast: return "Encoberto";
    case WeatherRegime::Rain: return "Chuva";
    case WeatherRegime::Storm: return "Tempestade";
    }
    std::unreachable();
}

inline std::string_view weatherConfidence(float confidence) {
    return confidence >= .65f ? "Alta" : confidence >= .35f ? "Moderada" : "Baixa";
}

} // namespace venn::ui
