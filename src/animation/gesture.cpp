#include "gesture.hpp"

#include <cmath>
#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <numbers>

namespace venn {
std::optional<Gesture> gestureNamed(std::string_view name) {
#define VENN_GESTURE(label, gesture) if (name == label) return Gesture::gesture;
#include "../catalog/gestures.inc"
#undef VENN_GESTURE
    return std::nullopt;
}
namespace {
constexpr float Tau = 2.f * std::numbers::pi_v<float>;

// Fase inicial de cada pessoa, para que os NPCs não gesticulem em sincronia.
float phaseOf(uint32_t seed) { return float((seed * 2654435761u) >> 8) / 16777216.f; }

// Vai de 0 a 1 em cada ciclo, sem salto nas bordas.
float wave(float cycles) { return .5f - .5f * std::cos(Tau * cycles); }

void aim(HandTarget& hand, glm::vec3 point, glm::vec3 palm, glm::vec3 fingers, float tip, float open) {
    hand.point = point;
    hand.palm = glm::normalize(palm);
    hand.fingers = glm::normalize(fingers);
    hand.weight = 1.f;
    hand.tip = tip;
    hand.open = open;
}
} // namespace

HandTargets gesturePose(Gesture gesture, float seconds, float emphasis, uint32_t seed) {
    HandTargets out{}; // Sem peso: o corpo segue a pose normal.
    HandTarget& left = out[0];
    HandTarget& right = out[1];
    const float ph = phaseOf(seed);
    const float t = seconds;
    switch (gesture) {
    case Gesture::Explain: {
        // Mãos alternam em ciclos de 1,1 s; a esquerda vai a 60% e um pouco atrasada.
        const glm::vec3 from{.10f, -.62f, .52f}, to{.30f, -.50f, .55f}, centre{.20f, -.56f, .535f};
        const glm::vec3 r = glm::mix(from, to, wave(t / 1.1f + ph));
        const glm::vec3 l = glm::mix(centre, glm::mix(from, to, wave(t / 1.1f + ph - .35f)), .6f);
        const glm::vec3 lower{0.f, -.06f * emphasis, 0.f};
        aim(right, r + lower, {-.35f, .85f, .40f}, {0.f, .1f, 1.f}, .3f, .5f);
        aim(left, l + lower, {-.35f, .85f, .40f}, {0.f, .1f, 1.f}, .3f, .5f);
        break;
    }
    case Gesture::Point:
        aim(right, {-.05f, -.12f, .93f - .08f * emphasis}, {0.f, -1.f, 0.f}, {0.f, 0.f, 1.f}, 1.f, 0.f);
        break;
    case Gesture::Refuse: {
        const float sway = .10f * std::sin(Tau * (1.4f * t + ph));
        aim(right, {.05f + sway, -.28f, .66f}, {0.f, 0.f, 1.f}, {0.f, 1.f, 0.f}, 0.f, .8f);
        aim(left, {.05f + sway, -.28f, .66f}, {0.f, 0.f, 1.f}, {0.f, 1.f, 0.f}, 0.f, .8f);
        break;
    }
    case Gesture::Heart:
        aim(right, {-.16f, -.42f, .30f}, {0.f, 0.f, -1.f}, {-.62f, .78f, 0.f}, 0.f, .2f);
        break;
    case Gesture::Crossed:
        aim(right, {-.40f, -.50f, .30f}, {0.f, 0.f, -1.f}, {-.93f, .36f, 0.f}, 0.f, .3f);
        aim(left, {-.36f, -.60f, 1.0f}, {0.f, 0.f, -1.f}, {-.93f, .30f, -.15f}, 0.f, .3f);
        break;
    case Gesture::Hips:
        aim(right, {.05f, -.80f, .08f}, {-1.f, 0.f, 0.f}, {0.f, -.5f, 1.f}, 0.f, .4f);
        aim(left, {.05f, -.80f, .08f}, {-1.f, 0.f, 0.f}, {0.f, -.5f, 1.f}, 0.f, .4f);
        break;
    case Gesture::Head:
        aim(right, {-.15f, .22f, .42f}, {0.f, 0.f, -1.f}, {-.4f, .9f, 0.f}, .4f, .5f);
        break;
    case Gesture::Wring: {
        const float sway = .05f * std::sin(Tau * (1.2f * t + ph));
        aim(right, {-.34f, -.62f, .50f + sway}, {-1.f, 0.f, 0.f}, {-.5f, 0.f, .87f}, .2f, .6f);
        aim(left, {-.34f, -.62f, .50f - sway}, {-1.f, 0.f, 0.f}, {-.5f, 0.f, .87f}, .2f, .6f);
        break;
    }
    case Gesture::Wave: {
        const float sway = .15f * std::sin(Tau * (1.6f * t + ph));
        aim(right, {.25f + sway, .25f, .35f}, {0.f, 0.f, 1.f}, {0.f, 1.f, 0.f}, .1f, .9f);
        break;
    }
    case Gesture::Auto:
    case Gesture::None:
        break;
    }
    return out;
}
} // namespace venn
