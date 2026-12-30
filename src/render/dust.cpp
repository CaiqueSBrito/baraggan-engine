#include "dust.hpp"
#include "renderer.hpp"
#include <algorithm>
#include <bit>
#include <cmath>

namespace venn {
namespace {
constexpr float maxEventAge = 1.35f; // Última vida de colapso (1.26 s) com folga.
constexpr float wallOffset = .08f;   // Metade da espessura (.05) + folga (.03).
constexpr uint32_t maxSeed = 0x7ffffu; // 19 bits: (seed << 4) | flags cabe exato em float.

uint32_t mixBits(uint32_t x) {
    x ^= x >> 16u;
    x *= 0x7feb352du;
    x ^= x >> 15u;
    x *= 0x846ca68bu;
    x ^= x >> 16u;
    return x;
}

uint32_t eventSeed(glm::vec3 point, float start, uint32_t salt) {
    const auto bits = [](float value) { return std::bit_cast<uint32_t>(value); };
    uint32_t h = bits(point.x) ^ (bits(point.y) * 0x9e3779b9u) ^ (bits(point.z) * 0x85ebca6bu) ^
                 (bits(start) * 0xc2b2ae35u) ^ mixBits(salt + 0x27d4eb2du);
    h = mixBits(h);
    return (h & maxSeed) | 1u; // Nunca zero: packed == 0 identifica ranhura vazia.
}
} // namespace

void DustEffects::reset() {
    events_.fill(Event{});
    eventCount_ = 0;
    previousFeet_ = glm::vec3(0.f);
    drift_ = glm::vec3(0.f);
    feetField_ = glm::vec4(0.f);
    motionField_ = glm::vec4(0.f);
    tracked_ = false;
}

void DustEffects::advance(glm::vec3 feet, float dt, const View& view) {
    if (revision_ != view.origin.revision() || cut_ != view.cameraCut) {
        reset();
        revision_ = view.origin.revision();
        cut_ = view.cameraCut;
    }
    if (!tracked_) {
        tracked_ = true;
        previousFeet_ = feet;
        drift_ = glm::vec3(0.f);
        feetField_ = glm::vec4(feet, 0.f);
        motionField_ = glm::vec4(0.f);
        return;
    }
    const glm::vec3 travel = feet - previousFeet_;
    const float distance = glm::length(travel);
    const float step = dt > 0.f && std::isfinite(dt) ? dt : 0.f;
    previousFeet_ = feet;
    if (!(distance <= 1.f)) {
        drift_ = glm::vec3(0.f); // Teleporte ou recarga: não arrastar poeira.
    } else if (step > 0.f) {
        const glm::vec3 velocity = travel / step;
        const float decay = std::exp(-1.6f * step);
        drift_ = drift_ * decay + velocity * (1.f - decay);
    }
    const float speed = glm::length(drift_);
    const float intensity = std::clamp(speed / 1.5f, 0.f, 1.f);
    feetField_ = glm::vec4(feet, intensity);
    motionField_ = speed > 1e-4f ? glm::vec4(drift_ / speed, speed * .06f) : glm::vec4(0.f);
}

void DustEffects::prune(float now) {
    std::size_t kept = 0;
    for (std::size_t i = 0; i < eventCount_; ++i) {
        const float age = now - events_[i].start;
        if (events_[i].used && age >= 0.f && age <= maxEventAge) events_[kept++] = events_[i];
    }
    for (std::size_t i = kept; i < eventCount_; ++i) events_[i] = Event{};
    eventCount_ = kept;
}

void DustEffects::append(const Event& event) {
    if (eventCount_ == events_.size()) {
        std::size_t oldest = 0;
        for (std::size_t i = 1; i < eventCount_; ++i)
            if (events_[i].start < events_[oldest].start) oldest = i;
        for (std::size_t i = oldest; i + 1 < eventCount_; ++i) events_[i] = events_[i + 1];
        --eventCount_;
    }
    events_[eventCount_++] = event;
}

void DustEffects::breach(glm::vec3 point, glm::vec3 eject, bool mineral, bool collapse, double time,
                         bool blind) {
    if (!std::isfinite(time)) return;
    const float now = static_cast<float>(time);
    prune(now);
    Event event;
    event.start = now;
    event.mineral = mineral;
    event.collapse = collapse;
    event.used = true;
    if (collapse) {
        event.center = point;
        event.eject = glm::vec3(0.f);
        event.blind = false;
        event.back = false;
        event.seed = eventSeed(point, now, 0x51u);
        append(event);
        return;
    }
    const float lengthSquared = glm::dot(eject, eject);
    if (!(lengthSquared > 1e-8f)) return;
    const glm::vec3 outward = eject / std::sqrt(lengthSquared);
    event.center = point + outward * wallOffset;
    event.eject = outward;
    event.blind = blind;
    event.back = false;
    event.seed = eventSeed(point, now, blind ? 0x53u : 0x51u);
    append(event);
    if (!blind) {
        Event reverse = event;
        reverse.center = point - outward * wallOffset;
        reverse.eject = -outward;
        reverse.blind = false;
        reverse.back = true;
        reverse.seed = eventSeed(point, now, 0x52u);
        append(reverse);
    }
}

void DustEffects::fill(View& view, double time) const {
    view.dustFeet = feetField_;
    view.dustMotion = motionField_;
    const glm::vec4 empty(0.f, 0.f, 0.f, -1e9f);
    for (auto& slot : view.dustBreach) slot = empty;
    if (!std::isfinite(time)) return;
    const float now = static_cast<float>(time);
    std::array<Event, dust::maxBreaches> active{};
    std::size_t count = 0;
    for (std::size_t i = 0; i < eventCount_ && count < active.size(); ++i) {
        const Event& event = events_[i];
        const float age = now - event.start;
        if (event.used && age >= 0.f && age <= maxEventAge) active[count++] = event;
    }
    for (std::size_t i = 0; i < count; ++i) {
        const Event& event = active[i];
        const uint32_t flags = (event.mineral ? 1u : 0u) | (event.collapse ? 2u : 0u) |
                               (event.blind ? 4u : 0u) | (event.back ? 8u : 0u);
        const uint32_t packed = (event.seed << 4u) | flags;
        view.dustBreach[i * 2] = glm::vec4(event.center, event.start);
        view.dustBreach[i * 2 + 1] = glm::vec4(event.eject, static_cast<float>(packed));
    }
}
} // namespace venn
