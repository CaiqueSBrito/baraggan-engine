#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <nlohmann/json_fwd.hpp>

namespace venn {

// Trovão sorteado de um clarão da tempestade.
struct StormThunder {
    bool due = false;      // um clarão começou na janela consultada
    double at = 0.;        // instante absoluto do trovão (s)
    float delay = 0.f;     // atraso sorteado desde o início do clarão (s)
    float volume = 0.f;    // 0..1, já escalado pela chuva
};

// Leitura de um instante da tempestade.
struct StormFrame {
    float lightning = 0.f; // clarão 0..1 na escala de brilho nativa
    StormThunder thunder{};
};

enum class WeatherSeason { Summer, Autumn, Winter, Spring };
enum class WeatherPeriod { DawnPre, Dawn, Morning, Afternoon, Dusk, Night };
enum class WeatherRegime { Clear, Broken, Overcast, Rain, Storm };
enum class WeatherOverride { Rule, Explicit };
enum class WeatherPreset { Dry, Rain, Storm };

struct WeatherDailyRule {
    int startSecond, endSecond;
    std::optional<WeatherPreset> inside, outside;
    bool operator==(const WeatherDailyRule&) const = default;
};

struct WeatherCalendar {
    int year, month, day;
    float hour;
    WeatherSeason season;
    WeatherPeriod period;
    float moonPhase, moonLight;
};
struct WeatherConditions {
    float cloud, precipitation, windX, windZ, gust, temperature, humidity, visibility, electrical;
};
struct WeatherSeasonProfile {
    float temperature, humidity;
    int minHours, maxHours;
    std::array<std::array<float, 5>, 5> next;
};
struct WeatherClimate {
    int startYear = 1998, startMonth = 1, startDay = 1;
    std::array<WeatherSeasonProfile, 4> seasons;
    static WeatherClimate temperate();
};
struct WeatherForecast {
    int hoursAhead;
    WeatherRegime tendency;
    float confidence;
};

// Relâmpagos e trovões da tempestade, determinísticos por (tempo, chuva, semente).
// Os valores seguem VennStorm.cs e OccurrenceOpeningVennAuthoring.cs:148.
class Weather {
public:
    static constexpr std::uint32_t defaultSeed = 0x51a7e2d3u;

    explicit Weather(std::uint32_t seed = defaultSeed);

    // R restaura o clima: zera a linha do tempo e volta à semente informada.
    void reset(std::uint32_t seed = defaultSeed);
    std::uint32_t seed() const { return seed_; }

    // Avalia o clarão em `to` e devolve o trovão do clarão iniciado em (from, to].
    // `rain` em 0..1; `from`/`to` em segundos absolutos desde o início do clima.
    StormFrame evaluate(double from, double to, float rain);

    void begin(double worldSeconds, const WeatherClimate& climate = WeatherClimate::temperate());
    void advanceTo(double worldSeconds);
    void setOverride(WeatherOverride source, std::optional<WeatherPreset> preset,
                     std::optional<double> until = {});
    void setDailyRule(std::optional<WeatherDailyRule> rule);
    void clearRules();
    WeatherCalendar calendar() const;
    WeatherConditions conditions() const;
    float groundMoisture() const noexcept;
    float surfaceWater() const noexcept;
    // Integral da intensidade 0..1 por minuto simulado desde begin ou carga antiga; não é molhamento.
    double precipitationMinutes() const noexcept;
    double worldTime() const noexcept;
    std::array<WeatherForecast, 4> forecast() const;
    nlohmann::json save() const;
    void load(const nlohmann::json& data);

private:
    struct Control {
        std::optional<WeatherPreset> preset;
        std::optional<double> until;
    };
    float weatherRoll();
    void newFront();
    WeatherConditions natural(std::int64_t minute) const;
    std::optional<WeatherPreset> presetAt(double at) const;
    WeatherConditions target(std::int64_t minute) const;
    void updateMinute();
    void transition();

    WeatherClimate climate_ = WeatherClimate::temperate();
    bool started_ = false;
    std::uint32_t weatherRng_ = defaultSeed;
    std::int64_t tick_ = 0, frontStart_ = 0, frontEnd_ = 0, blendStart_ = 0;
    double worldSeconds_ = 0.;
    WeatherRegime previous_ = WeatherRegime::Broken, target_ = WeatherRegime::Broken;
    WeatherConditions previousConditions_{}, targetConditions_{}, effective_{}, blendFrom_{};
    float soil_ = 0.f, water_ = 0.f;
    double precipitationMinutes_ = 0., precipitationAnchor_ = 0.;
    Control rule_{}, explicit_{};
    std::optional<WeatherDailyRule> daily_;

    struct Strike {
        double start = 0.;
        float rise = 0.f, hold = 0.f, fall = 0.f, peak = 0.f;
        float thunderDelay = 0.f, thunderVolume = 0.f;
    };

    float roll();
    void rebuild(float rain);
    Strike generate(double start, double& nextStart);

    std::uint32_t seed_ = defaultSeed;
    std::uint32_t rng_ = defaultSeed;
    float rain_ = 0.f;
    double scheduled_ = 0.;   // início do próximo clarão ainda não gerado
    double evaluated_ = -1.;  // maior instante já gerado neste cache
    Strike current_{};
    bool hasStrike_ = false;
    bool cached_ = false;
};

} // namespace venn
