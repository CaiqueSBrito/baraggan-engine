#include "../../src/case/occurrence_spec.hpp"
#include "../../src/world/weather.hpp"

#include <nlohmann/json.hpp>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <initializer_list>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

// O montador dos bancos de prova conta alocações (`--wrap=_Znwm`); este só repassa.
extern "C" void* __real__Znwm(std::size_t size);
extern "C" void* __wrap__Znwm(std::size_t size) { return __real__Znwm(size); }

namespace {
using Json = nlohmann::json;
using venn::Weather;
using venn::WeatherPreset;

void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

void requireNear(double actual, double expected, const char* message) {
    if (!(std::abs(actual - expected) <= 1e-6)) {
        throw std::runtime_error(std::string(message) + ": esperado " + Json(expected).dump() +
                                 ", obtido " + Json(actual).dump());
    }
}

void advancePartitioned(Weather& weather, double end) {
    // Amostra de ambos os lados de cada fronteira sem parar no segundo inteiro.
    for (double minute = std::floor(weather.worldTime() / 60.) * 60.; minute + .75 < end; minute += 60.) {
        for (double at : {minute + .75, minute + 59.75}) {
            if (weather.worldTime() < at && at < end) weather.advanceTo(at);
        }
    }
    weather.advanceTo(end);
}

void requireRejected(Weather& live, const Json& invalid, const Json& before, const char* message) {
    bool rejected = false;
    try {
        live.load(invalid);
    } catch (const std::invalid_argument&) {
        rejected = true;
    }
    require(rejected, message);
    require(live.save() == before, "carga recusada alterou o clima vivo");
}

void checkDose() {
    constexpr int stormStart = 21 * 3600, stormEnd = 6 * 3600;
    constexpr double midnight = 86400.;
    constexpr double wetStart = stormStart + 31 * 60 + 12.25;
    constexpr double checkpointTime = midnight - 16.75;
    constexpr double afterMidnight = midnight + 12.5;
    constexpr double dryStart = midnight + stormEnd + 31 * 60 + 12.25;
    constexpr double sampleSeconds = 150.;
    constexpr double end = dryStart + sampleSeconds;
    constexpr double stormRate = .9;

    Weather partitioned(41);
    partitioned.begin(stormStart - 16.75, venn::WeatherClimate::temperate());
    partitioned.setDailyRule(venn::WeatherDailyRule{stormStart, stormEnd, WeatherPreset::Storm, WeatherPreset::Dry});
    requireNear(partitioned.precipitationMinutes(), 0., "dose inicial");
    Weather jump = partitioned;

    advancePartitioned(partitioned, wetStart);
    requireNear(partitioned.conditions().precipitation, stormRate, "tempestade não estabilizou");
    const double wetBefore = partitioned.precipitationMinutes();
    advancePartitioned(partitioned, wetStart + sampleSeconds);
    requireNear(partitioned.precipitationMinutes() - wetBefore, stormRate * 2.5, "dose em 150 s de tempestade");

    advancePartitioned(partitioned, checkpointTime);
    const auto checkpoint = partitioned.save();
    const double savedDose = partitioned.precipitationMinutes();
    (void)partitioned.forecast();
    requireNear(partitioned.precipitationMinutes(), savedDose, "consulta mudou a dose");
    require(partitioned.save() == checkpoint, "consultar integral e previsão alterou o save");

    Weather resumed(1);
    resumed.load(checkpoint);
    requireNear(resumed.precipitationMinutes(), savedDose, "dose ao reabrir checkpoint fracionário");
    resumed.advanceTo(afterMidnight);
    const double midnightDose = resumed.precipitationMinutes();
    requireNear(midnightDose - savedDose, stormRate * (afterMidnight - checkpointTime) / 60.,
                "dose retomada ao atravessar meia-noite");

    advancePartitioned(partitioned, dryStart);
    requireNear(partitioned.conditions().precipitation, 0., "estiagem não estabilizou");
    const double dryDose = partitioned.precipitationMinutes();
    require(dryDose >= midnightDose && midnightDose > 0., "estiagem perdeu o histórico de chuva");
    advancePartitioned(partitioned, end);
    const double finalDose = partitioned.precipitationMinutes();
    require(finalDose >= dryDose, "dose recuou em 150 s de estiagem");
    requireNear(finalDose, dryDose, "dose aumentou em 150 s de estiagem");
    jump.advanceTo(end);
    resumed.advanceTo(end);
    requireNear(jump.precipitationMinutes(), finalDose, "dose em salto único difere das partições fracionárias");
    requireNear(resumed.precipitationMinutes(), finalDose, "dose final difere após reabrir e avançar");

    auto legacy = checkpoint;
    legacy.erase("precipitationIntegral");
    Weather oldSave(1);
    oldSave.load(legacy);
    requireNear(oldSave.precipitationMinutes(), 0., "save antigo atribuiu dose retroativa");
    constexpr double sameMinuteSeconds = 6.5;
    oldSave.advanceTo(checkpointTime + sameMinuteSeconds);
    requireNear(oldSave.precipitationMinutes(), stormRate * sameMinuteSeconds / 60.,
                "save antigo não rateou apenas os segundos novos do mesmo minuto");
    oldSave.advanceTo(afterMidnight);
    requireNear(oldSave.precipitationMinutes(), stormRate * (afterMidnight - checkpointTime) / 60.,
                "save antigo incluiu tempo anterior à carga ao cruzar a fronteira do minuto");

    const auto live = partitioned.save();
    auto invalid = checkpoint;
    invalid.at("precipitationIntegral")["anchor"] = checkpointTime + .25;
    requireRejected(partitioned, invalid, live, "carga aceitou uma âncora no futuro");
    invalid = checkpoint;
    invalid.at("precipitationIntegral")["minutes"] = -.5;
    requireRejected(partitioned, invalid, live, "carga aceitou uma dose negativa");
}

Json manifestTraces(const char* path) {
    const auto campaign = venn::CampaignSpec::load(path);
    auto result = Json::array();
    for (const auto& occurrence : campaign.occurrences) {
        auto traces = Json::array();
        for (const auto& trace : occurrence.traces) {
            traces.push_back(Json::array({trace.id,
                trace.group.empty() ? Json(nullptr) : Json(trace.group),
                trace.washMinutes ? Json(*trace.washMinutes) : Json(nullptr)}));
        }
        result.push_back(std::move(traces));
    }
    return result;
}
} // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string_view(argv[1]) == "dose") {
            checkDose();
        } else if (argc == 3 && std::string_view(argv[1]) == "manifesto") {
            std::cout << manifestTraces(argv[2]).dump() << '\n';
        } else {
            throw std::invalid_argument("uso: climate_trace_probe dose | manifesto CAMINHO");
        }
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
