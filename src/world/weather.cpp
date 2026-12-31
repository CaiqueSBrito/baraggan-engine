#include "weather.hpp"

#include <algorithm>
#include <cmath>
#include <chrono>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <nlohmann/json.hpp>

namespace venn {
namespace {

// Mathf.SmoothStep(0, 1, t) da Unity: satura t e aplica a curva cúbica.
float smooth(float t) {
    t = std::clamp(t, 0.f, 1.f);
    return t * t * (3.f - 2.f * t);
}

} // namespace

Weather::Weather(std::uint32_t seed) {
    reset(seed);
}

void Weather::reset(std::uint32_t seed) {
    seed_ = seed ? seed : defaultSeed;
    rng_ = seed_;
    rain_ = 0.f;
    scheduled_ = 0.;
    evaluated_ = -1.;
    current_ = {};
    hasStrike_ = false;
    cached_ = false;
    started_ = false;
    precipitationMinutes_ = 0.;
    precipitationAnchor_ = 0.;
}

float Weather::roll() {
    // xorshift32: mesma sequência em qualquer plataforma para a mesma semente.
    rng_ ^= rng_ << 13;
    rng_ ^= rng_ >> 17;
    rng_ ^= rng_ << 5;
    return float(rng_ >> 8) * (1.f / 16777216.f);
}

void Weather::rebuild(float rain) {
    rng_ = seed_;
    rain_ = rain;
    // initialDelay = (20, 45), sem escala de chuva, como em ResetStorm.
    scheduled_ = double(std::lerp(20.f, 45.f, roll()));
    evaluated_ = -1.;
    current_ = {};
    hasStrike_ = false;
    cached_ = true;
}

Weather::Strike Weather::generate(double start, double& nextStart) {
    Strike strike;
    strike.start = start;
    // Ordem dos sorteios de VennStorm.TickStorm: intervalo, envelope, trovão, volume.
    const float interval = std::lerp(45.f, 120.f, roll()) * std::lerp(1.8f, .85f, rain_);
    strike.rise = .25f + roll() * .15f;
    strike.hold = .04f + roll() * .08f;
    strike.fall = 1.2f + roll() * .8f;
    strike.peak = .25f + roll() * .2f;
    // 5% dos clarões trovejam cedo; os demais entre 1.8 s e 5.5 s após o pico.
    const float extra = roll() < .05f ? .8f : 1.8f + roll() * 3.7f;
    strike.thunderDelay = strike.rise + strike.hold + extra;
    strike.thunderVolume = (.55f + roll() * .3f) * std::lerp(.48f, .98f, rain_);
    nextStart = start + double(interval);
    return strike;
}

StormFrame Weather::evaluate(double from, double to, float rain) {
    const float wet = std::clamp(rain, 0.f, 1.f);
    // A chuva define a escala dos intervalos; se mudar ou o relógio recuar,
    // reconstrói a linha do tempo para manter a função pura de (to, chuva).
    if (!cached_ || wet != rain_ || to < evaluated_)
        rebuild(wet);

    while (scheduled_ <= to) {
        const double start = scheduled_;
        double next = 0.;
        current_ = generate(start, next);
        scheduled_ = next;
        hasStrike_ = true;
    }
    evaluated_ = to;

    StormFrame frame;
    if (hasStrike_) {
        const double age = to - current_.start;
        if (age >= 0.) {
            // Envelope Unity: sobe em rise, segura em hold, cai em fall.
            const float shape = std::min(float(age) / current_.rise,
                1.f - (float(age) - current_.rise - current_.hold) / current_.fall);
            if (shape > 0.f) {
                // Pico Unity 0.25..0.45 normalizado para o pico nativo 1.0.
                const float amount = std::min(1.f, current_.peak * smooth(shape) * (1.f / .45f));
                frame.lightning = amount * smooth((wet - .64f) / (1.f - .64f));
            }
        }
        if (to > from && current_.start > from && current_.start <= to) {
            frame.thunder.due = true;
            frame.thunder.at = current_.start + current_.thunderDelay;
            frame.thunder.delay = current_.thunderDelay;
            frame.thunder.volume = current_.thunderVolume;
        }
    }
    return frame;
}

namespace {
using json = nlohmann::json;
constexpr double pi = std::numbers::pi_v<double>;

WeatherConditions mixConditions(const WeatherConditions& a, const WeatherConditions& b, float t) {
    return {std::lerp(a.cloud,b.cloud,t), std::lerp(a.precipitation,b.precipitation,t),
            std::lerp(a.windX,b.windX,t), std::lerp(a.windZ,b.windZ,t),
            std::lerp(a.gust,b.gust,t), std::lerp(a.temperature,b.temperature,t),
            std::lerp(a.humidity,b.humidity,t), std::lerp(a.visibility,b.visibility,t),
            std::lerp(a.electrical,b.electrical,t)};
}
json encodeConditions(const WeatherConditions& c) {
    return json::array({c.cloud,c.precipitation,c.windX,c.windZ,c.gust,c.temperature,
                        c.humidity,c.visibility,c.electrical});
}
WeatherConditions decodeConditions(const json& j) {
    if (!j.is_array() || j.size() != 9) throw std::invalid_argument("condições climáticas");
    std::array<float,9> v{};
    for (std::size_t i=0; i<v.size(); ++i) {
        v[i] = j.at(i).get<float>();
        if (!std::isfinite(v[i])) throw std::invalid_argument("condição não finita");
    }
    auto unit = [](float x) { return x >= 0.f && x <= 1.f; };
    if (!unit(v[0]) || !unit(v[1]) || v[4] < 0.f || !unit(v[6]) ||
        v[7] < 35.f || v[7] > 1500.f || !unit(v[8]))
        throw std::invalid_argument("condição fora dos limites");
    return {v[0],v[1],v[2],v[3],v[4],v[5],v[6],v[7],v[8]};
}
bool validPreset(std::optional<WeatherPreset> preset) {
    return !preset || (*preset >= WeatherPreset::Dry && *preset <= WeatherPreset::Storm);
}
bool validDailyRule(const WeatherDailyRule& rule) {
    return rule.startSecond >= 0 && rule.startSecond < 86400 &&
           rule.endSecond >= 0 && rule.endSecond < 86400 &&
           validPreset(rule.inside) && validPreset(rule.outside);
}
WeatherSeason seasonFor(unsigned month) {
    if (month == 12 || month <= 2) return WeatherSeason::Summer;
    if (month <= 5) return WeatherSeason::Autumn;
    if (month <= 8) return WeatherSeason::Winter;
    return WeatherSeason::Spring;
}
}

WeatherClimate WeatherClimate::temperate() {
    WeatherClimate result;
    const std::array<std::array<float,5>,5> weights{{
        {{5,3,1,0,0}}, {{3,4,3,1,0}}, {{2,3,4,3,1}},
        {{1,2,3,4,2}}, {{0,1,3,5,2}}
    }};
    const float temperatures[] = {24.f,17.f,10.f,19.f};
    const float humidities[] = {.65f,.67f,.71f,.66f};
    const int mins[] = {3,4,5,3}, maxs[] = {9,12,14,10};
    const float rain[] = {1.5f,1.f,.8f,1.1f}, storm[] = {1.7f,1.f,.35f,1.1f};
    for (int s=0; s<4; ++s) {
        auto& p = result.seasons[s];
        p = {temperatures[s],humidities[s],mins[s],maxs[s],weights};
        for (auto& row : p.next) { row[3] *= rain[s]; row[4] *= storm[s]; }
    }
    return result;
}

float Weather::weatherRoll() {
    weatherRng_ ^= weatherRng_ << 13;
    weatherRng_ ^= weatherRng_ >> 17;
    weatherRng_ ^= weatherRng_ << 5;
    return float(weatherRng_ >> 8) * (1.f / 16777216.f);
}

void Weather::begin(double seconds, const WeatherClimate& climate) {
    using namespace std::chrono;
    if (!std::isfinite(seconds) || seconds < 0. || seconds > 1.e12 ||
        !year_month_day{year{climate.startYear},month{unsigned(climate.startMonth)},
                        day{unsigned(climate.startDay)}}.ok())
        throw std::invalid_argument("data climática inválida");
    for (const auto& p : climate.seasons) {
        if (!std::isfinite(p.temperature) || !std::isfinite(p.humidity) ||
            p.humidity < 0.f || p.humidity > 1.f || p.minHours < 1 ||
            p.maxHours < p.minHours || p.maxHours > 10000)
            throw std::invalid_argument("perfil climático inválido");
        for (const auto& row : p.next) {
            float sum = 0.f;
            for (float w : row) {
                if (!std::isfinite(w) || w < 0.f) throw std::invalid_argument("peso climático inválido");
                sum += w;
            }
            if (!std::isfinite(sum) || sum <= 0.f) throw std::invalid_argument("matriz climática vazia");
        }
    }
    climate_ = climate;
    started_ = true;
    weatherRng_ = seed_;
    worldSeconds_ = seconds;
    tick_ = static_cast<std::int64_t>(std::floor(seconds / 60.));
    previous_ = target_ = WeatherRegime::Broken;
    const auto& profile = climate_.seasons[static_cast<int>(calendar().season)];
    previousConditions_ = {.42f,0.f,3.f,0.f,1.f,profile.temperature,profile.humidity,1500.f,0.f};
    targetConditions_ = previousConditions_;
    frontStart_ = frontEnd_ = tick_;
    rule_ = {}; explicit_ = {}; daily_.reset();
    soil_ = water_ = 0.f;
    precipitationMinutes_ = 0.;
    precipitationAnchor_ = seconds;
    newFront();
    effective_ = natural(tick_);
    blendFrom_ = effective_;
    blendStart_ = tick_ - 30;
}

void Weather::newFront() {
    previous_ = target_;
    previousConditions_ = targetConditions_;
    frontStart_ = tick_;
    const auto& profile = climate_.seasons[static_cast<int>(calendar().season)];
    const auto& row = profile.next[static_cast<int>(previous_)];
    float sum = 0.f;
    for (float w : row) sum += w;
    float choice = weatherRoll() * sum;
    int next = 0;
    for (; next < 4; ++next) { if (choice < row[next]) break; choice -= row[next]; }
    target_ = static_cast<WeatherRegime>(next);
    int duration = profile.minHours * 60 +
        int(weatherRoll() * float((profile.maxHours-profile.minHours)*60+1));
    frontEnd_ = tick_ + duration;
    constexpr float clouds[] = {.1f,.42f,.88f,.94f,1.f};
    constexpr float winds[] = {1.f,3.f,4.f,7.f,12.f};
    const float angle = weatherRoll() * float(2.*pi);
    const float speed = winds[next] * std::lerp(.75f,1.25f,weatherRoll());
    const float precipitation = next == 3 ? std::lerp(.12f,.65f,weatherRoll()) :
                                next == 4 ? std::lerp(.70f,1.f,weatherRoll()) : 0.f;
    const float gust = speed * std::lerp(.2f,.65f,weatherRoll());
    const float humidity = std::clamp(profile.humidity + .16f*clouds[next] +
                                      std::lerp(-.05f,.05f,weatherRoll()),0.f,1.f);
    targetConditions_ = {clouds[next],precipitation,speed*std::cos(angle),speed*std::sin(angle),
                         gust,profile.temperature,humidity,1500.f,next == 4 ? 1.f : 0.f};
}

WeatherCalendar Weather::calendar() const {
    using namespace std::chrono;
    const auto start = sys_days{year{climate_.startYear}/month{unsigned(climate_.startMonth)}/day{unsigned(climate_.startDay)}};
    const auto daysPassed = static_cast<std::int64_t>(std::floor(worldSeconds_ / 86400.));
    const year_month_day date{start + days{daysPassed}};
    const float hour = float((worldSeconds_ - double(daysPassed)*86400.)/3600.);
    WeatherPeriod period = hour < 6.f ? WeatherPeriod::DawnPre :
        hour < 8.f ? WeatherPeriod::Dawn : hour < 12.f ? WeatherPeriod::Morning :
        hour < 17.f ? WeatherPeriod::Afternoon : hour < 19.f ? WeatherPeriod::Dusk : WeatherPeriod::Night;
    const auto epoch = sys_days{year{2000}/January/6};
    double age = double((start-epoch).count()) + worldSeconds_/86400. - (18.*60.+14.)/1440.;
    double phase = age/29.53059;
    phase -= std::floor(phase);
    return {int(date.year()),int(unsigned(date.month())),int(unsigned(date.day())),hour,
            seasonFor(unsigned(date.month())),period,float(phase),float((1.-std::cos(2.*pi*phase))*.5)};
}

WeatherConditions Weather::natural(std::int64_t minute) const {
    const float duration = float(std::min<std::int64_t>(90,frontEnd_-frontStart_));
    auto c = mixConditions(previousConditions_,targetConditions_,
                           smooth(float(minute-frontStart_)/duration));
    const double hour = std::fmod(double(minute)*60.,86400.)/3600.;
    c.temperature += 5.f * float(std::cos((hour-15.)*2.*pi/24.));
    c.humidity = std::clamp(c.humidity + .06f*float((1.-std::cos((hour-15.)*2.*pi/24.))*.5),0.f,1.f);
    const float fog = std::clamp((c.humidity-.85f)*3.f,0.f,1.f) *
                      std::clamp((15.f-c.temperature)/15.f,0.f,1.f);
    c.visibility = std::clamp(1500.f*(1.f-.65f*c.precipitation)*(1.f-.9f*fog),35.f,1500.f);
    return c;
}

std::optional<WeatherPreset> Weather::presetAt(double at) const {
    if (explicit_.preset && (!explicit_.until || *explicit_.until > at)) return explicit_.preset;
    if (rule_.preset && (!rule_.until || *rule_.until > at)) return rule_.preset;
    if (!daily_) return std::nullopt;
    const double second = std::fmod(at, 86400.);
    const bool inside = daily_->startSecond < daily_->endSecond
        ? second >= daily_->startSecond && second < daily_->endSecond
        : daily_->startSecond > daily_->endSecond &&
          (second >= daily_->startSecond || second < daily_->endSecond);
    return inside ? daily_->inside : daily_->outside;
}

WeatherConditions Weather::target(std::int64_t minute) const {
    auto c = natural(minute);
    if (const auto preset = presetAt(double(minute)*60.)) {
        switch (*preset) {
        case WeatherPreset::Dry: c.cloud=.1f; c.precipitation=0.f; c.electrical=0.f; break;
        case WeatherPreset::Rain: c.cloud=.94f; c.precipitation=.53f; c.electrical=0.f; break;
        case WeatherPreset::Storm: c.cloud=1.f; c.precipitation=.9f; c.electrical=1.f; break;
        }
        const float fog = std::clamp((c.humidity-.85f)*3.f,0.f,1.f) *
                          std::clamp((15.f-c.temperature)/15.f,0.f,1.f);
        c.visibility = std::clamp(1500.f*(1.f-.65f*c.precipitation)*(1.f-.9f*fog),35.f,1500.f);
    }
    return c;
}

void Weather::transition() {
    blendFrom_ = effective_;
    blendStart_ = tick_;
}

void Weather::setOverride(WeatherOverride source, std::optional<WeatherPreset> preset,
                          std::optional<double> until) {
    if (!started_) throw std::invalid_argument("clima não iniciado");
    if ((source != WeatherOverride::Rule && source != WeatherOverride::Explicit) ||
        (preset && (*preset < WeatherPreset::Dry || *preset > WeatherPreset::Storm)) ||
        (until && (!preset || !std::isfinite(*until) || *until <= worldSeconds_)))
        throw std::invalid_argument("controle climático inválido");
    auto& control = source == WeatherOverride::Rule ? rule_ : explicit_;
    if (control.preset == preset && control.until == until) return;
    const auto before = presetAt(worldSeconds_);
    control = {preset,until};
    const auto after = presetAt(worldSeconds_);
    if (before != after) transition();
}

void Weather::setDailyRule(std::optional<WeatherDailyRule> rule) {
    if (!started_) throw std::invalid_argument("clima não iniciado");
    if (rule && !validDailyRule(*rule)) throw std::invalid_argument("regra diária inválida");
    if (daily_ == rule) return;
    const auto before = presetAt(worldSeconds_);
    daily_ = rule;
    if (before != presetAt(worldSeconds_)) transition();
}

void Weather::clearRules() {
    if (!started_) throw std::invalid_argument("clima não iniciado");
    const auto before = presetAt(worldSeconds_);
    rule_ = {};
    daily_.reset();
    if (before != presetAt(worldSeconds_)) transition();
}

void Weather::updateMinute() {
    const double at = double(tick_)*60.;
    const auto before = presetAt(at-60.);
    if (rule_.until && at >= *rule_.until) rule_ = {};
    if (explicit_.until && at >= *explicit_.until) explicit_ = {};
    const auto after = presetAt(at);
    if (before != after) transition();
    if (tick_ >= frontEnd_) newFront();
    effective_ = mixConditions(blendFrom_,target(tick_),
                               smooth(float(tick_-blendStart_)/30.f));
    const float rain = effective_.precipitation;
    const float drying = std::clamp((effective_.temperature+10.f)/40.f,.1f,1.5f) *
                         (1.f-effective_.humidity) *
                         (1.f+std::hypot(effective_.windX,effective_.windZ)/20.f);
    soil_ = std::clamp(soil_ + rain*.004f*(1.f-soil_) - drying*.00018f,0.f,1.f);
    water_ = std::clamp(water_ + rain*.003f*std::clamp((soil_-.45f)/.45f,0.f,1.f)
                        - water_*.0008f - drying*.00015f,0.f,1.f);
}

void Weather::advanceTo(double seconds) {
    if (!std::isfinite(seconds) || seconds < 0. || seconds > 1.e12) return;
    if (!started_) { begin(seconds,climate_); return; }
    if (seconds < worldSeconds_) return;
    const auto end = static_cast<std::int64_t>(std::floor(seconds/60.));
    while (tick_ < end) {
        ++tick_;
        worldSeconds_ = double(tick_)*60.;
        precipitationMinutes_ += double(effective_.precipitation) * ((worldSeconds_ - precipitationAnchor_) / 60.);
        precipitationAnchor_ = worldSeconds_;
        updateMinute();
    }
    worldSeconds_ = seconds;
}
WeatherConditions Weather::conditions() const { return effective_; }
float Weather::groundMoisture() const noexcept { return soil_; }
float Weather::surfaceWater() const noexcept { return water_; }
double Weather::precipitationMinutes() const noexcept {
    return started_ ? precipitationMinutes_ +
        double(effective_.precipitation) * ((worldSeconds_ - precipitationAnchor_) / 60.) : 0.;
}
double Weather::worldTime() const noexcept { return worldSeconds_; }

std::array<WeatherForecast,4> Weather::forecast() const {
    const int horizons[] = {3,6,12,24};
    std::array<WeatherForecast,4> result{};
    const auto& matrix = climate_.seasons[static_cast<int>(calendar().season)].next;
    for (int h=0; h<4; ++h) {
        std::array<float,5> distribution{};
        distribution[static_cast<int>(target_)] = 1.f;
        const auto future = tick_ + horizons[h]*60;
        int steps = future < frontEnd_ ? 0 : std::min(4,1+int((future-frontEnd_)/360));
        for (int n=0; n<steps; ++n) {
            std::array<float,5> next{};
            for (int i=0;i<5;++i) {
                float total=0.f;
                for (float w : matrix[i]) total += w;
                for (int j=0;j<5;++j) next[j] += distribution[i]*matrix[i][j]/total;
            }
            distribution = next;
        }
        const auto best = std::max_element(distribution.begin(),distribution.end());
        auto regime = static_cast<WeatherRegime>(best-distribution.begin());
        float certainty = *best;
        const double at = worldSeconds_ + horizons[h]*3600.;
        if (const auto preset = presetAt(at)) {
            regime = *preset == WeatherPreset::Dry ? WeatherRegime::Clear :
                     *preset == WeatherPreset::Rain ? WeatherRegime::Rain : WeatherRegime::Storm;
            certainty = 1.f;
        }
        result[h] = {horizons[h],regime,std::clamp(certainty*(1.f-.025f*horizons[h]),0.f,1.f)};
    }
    return result;
}

// Versão 1: relógio e RNG, frente natural, transição efetiva, água e controles.
// O perfil climático pertence ao chamador e não é substituído pela carga.
nlohmann::json Weather::save() const {
    auto control = [](const Control& c) {
        return json{{"preset",c.preset ? json(int(*c.preset)) : json(nullptr)},
                    {"until",c.until ? json(*c.until) : json(nullptr)}};
    };
    json result = {{"version",1},{"started",started_},{"seed",seed_},{"rng",weatherRng_},
                   {"tick",tick_},{"time",worldSeconds_},{"previous",int(previous_)},{"target",int(target_)},
                   {"frontStart",frontStart_},{"frontEnd",frontEnd_},{"blendStart",blendStart_},
                   {"previousConditions",encodeConditions(previousConditions_)},
                   {"targetConditions",encodeConditions(targetConditions_)},
                   {"effective",encodeConditions(effective_)},{"blendFrom",encodeConditions(blendFrom_)},
                   {"soil",soil_},{"water",water_},{"rule",control(rule_)},{"explicit",control(explicit_)}};
    if (started_)
        result["precipitationIntegral"] = {{"minutes",precipitationMinutes_},{"anchor",precipitationAnchor_}};
    if (daily_) {
        auto preset = [](std::optional<WeatherPreset> p) {
            return p ? json(int(*p)) : json(nullptr);
        };
        result["daily"] = {{"startSecond",daily_->startSecond},{"endSecond",daily_->endSecond},
                           {"inside",preset(daily_->inside)},{"outside",preset(daily_->outside)}};
    }
    return result;
}

void Weather::load(const nlohmann::json& j) {
    Weather copy = *this;
    if (j.at("version").get<int>() != 1 || !j.at("started").get<bool>())
        throw std::invalid_argument("versão ou estado climático inválido");
    copy.started_ = true;
    copy.seed_ = j.at("seed").get<std::uint32_t>();
    copy.weatherRng_ = j.at("rng").get<std::uint32_t>();
    copy.tick_ = j.at("tick").get<std::int64_t>();
    copy.worldSeconds_ = j.at("time").get<double>();
    const int previous = j.at("previous").get<int>(), target = j.at("target").get<int>();
    copy.frontStart_ = j.at("frontStart").get<std::int64_t>();
    copy.frontEnd_ = j.at("frontEnd").get<std::int64_t>();
    copy.blendStart_ = j.at("blendStart").get<std::int64_t>();
    copy.soil_ = j.at("soil").get<float>();
    copy.water_ = j.at("water").get<float>();
    if (!copy.seed_ || !copy.weatherRng_ || !std::isfinite(copy.worldSeconds_) ||
        copy.worldSeconds_ < 0. || copy.worldSeconds_ > 1.e12 ||
        copy.tick_ != static_cast<std::int64_t>(std::floor(copy.worldSeconds_/60.)) ||
        previous < 0 || previous > 4 || target < 0 || target > 4 ||
        copy.frontStart_ > copy.tick_ || copy.frontEnd_ <= copy.tick_ ||
        copy.frontStart_ >= copy.frontEnd_ || copy.blendStart_ > copy.tick_ ||
        !std::isfinite(copy.soil_) || copy.soil_ < 0.f || copy.soil_ > 1.f ||
        !std::isfinite(copy.water_) || copy.water_ < 0.f || copy.water_ > 1.f)
        throw std::invalid_argument("estado climático inválido");
    copy.precipitationMinutes_ = 0.;
    copy.precipitationAnchor_ = copy.worldSeconds_;
    if (j.contains("precipitationIntegral")) {
        const auto& integral = j.at("precipitationIntegral");
        if (!integral.is_object() || !integral.contains("minutes") || !integral.contains("anchor") ||
            !integral["minutes"].is_number() || !integral["anchor"].is_number())
            throw std::invalid_argument("integral de precipitação inválida");
        const double minutes = integral["minutes"].get<double>();
        const double anchor = integral["anchor"].get<double>();
        if (!std::isfinite(minutes) || !std::isfinite(anchor) ||
            minutes < 0. || minutes > double(copy.tick_)+1. ||
            anchor < double(copy.tick_)*60. || anchor > copy.worldSeconds_)
            throw std::invalid_argument("integral de precipitação inválida");
        copy.precipitationMinutes_ = minutes;
        copy.precipitationAnchor_ = anchor;
    }
    copy.previous_ = static_cast<WeatherRegime>(previous);
    copy.target_ = static_cast<WeatherRegime>(target);
    copy.previousConditions_ = decodeConditions(j.at("previousConditions"));
    copy.targetConditions_ = decodeConditions(j.at("targetConditions"));
    copy.effective_ = decodeConditions(j.at("effective"));
    copy.blendFrom_ = decodeConditions(j.at("blendFrom"));
    auto parseControl = [&](const json& value) {
        Control c;
        if (!value.at("preset").is_null()) {
            int p = value.at("preset").get<int>();
            if (p < 0 || p > 2) throw std::invalid_argument("preset inválido");
            c.preset = static_cast<WeatherPreset>(p);
        }
        if (!value.at("until").is_null()) {
            c.until = value.at("until").get<double>();
            if (!c.preset || !std::isfinite(*c.until) || *c.until <= double(copy.tick_)*60.)
                throw std::invalid_argument("prazo inválido");
        }
        return c;
    };
    copy.rule_ = parseControl(j.at("rule"));
    copy.explicit_ = parseControl(j.at("explicit"));
    copy.daily_.reset();
    if (j.contains("daily")) {
        const auto& daily = j.at("daily");
        auto integer = [](const json& value) {
            if (!value.is_number_integer()) throw std::invalid_argument("inteiro climático inválido");
            const auto n = value.get<std::int64_t>();
            if (n < 0 || n > 86400) throw std::invalid_argument("inteiro climático fora dos limites");
            return int(n);
        };
        auto preset = [&](const json& value) -> std::optional<WeatherPreset> {
            if (value.is_null()) return std::nullopt;
            const int p = integer(value);
            if (p > 2) throw std::invalid_argument("preset inválido");
            return static_cast<WeatherPreset>(p);
        };
        WeatherDailyRule rule{integer(daily.at("startSecond")),integer(daily.at("endSecond")),
                              preset(daily.at("inside")),preset(daily.at("outside"))};
        if (!validDailyRule(rule)) throw std::invalid_argument("regra diária inválida");
        copy.daily_ = rule;
    }
    // A semente restaurada também invalida o cache independente de descargas.
    copy.rng_ = copy.seed_;
    copy.cached_ = false;
    *this = copy;
}

} // namespace venn
