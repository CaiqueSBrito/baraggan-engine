#include "weather.hpp"

#include <algorithm>
#include <cmath>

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

} // namespace venn
