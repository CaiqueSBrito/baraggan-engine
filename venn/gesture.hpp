#pragma once

#include <glm/common.hpp>
#include <glm/vec3.hpp>
#include <array>
#include <cstdint>
#include <optional>
#include <string_view>

namespace venn {
// O que a mão faz num objeto.
enum class Handling : uint8_t { Grasp, Press, Take, Drag, Work, Brace };
// Onde um objeto é pego, no mundo. `normal` sai da superfície.
struct Grip { glm::vec3 point{}, normal{0, 1, 0}; };
// Para onde vai uma mão, no mundo.
struct HandTarget {
    glm::vec3 point{};        // O que ela toca.
    glm::vec3 palm{0, 0, 1};  // Para onde a palma se volta.
    glm::vec3 fingers{0, 1, 0}; // Para onde os dedos apontam.
    float weight{};           // De 0, a pose do corpo, a 1, no alvo.
    float tip{};              // De 0, toca com a palma, a 1, com a ponta dos dedos.
    float open{};             // Quanto os dedos se abrem.
    float close{};            // Quanto os dedos se fecham.
};
// Esquerda e direita. Nos alvos de gesturePose, x é positivo para fora do próprio lado, em comprimentos de braço.
using HandTargets = std::array<HandTarget, 2>;

// Quanto o corpo se ajoelha para um ponto `height` metros acima dos pés: 1 no chão, 0 a partir de .40 m.
// Mãos e tronco usam a mesma regra, para que o joelho e o quadril desçam juntos.
inline float kneel(float height) { return 1.f - glm::smoothstep(.25f, .40f, height); }

// Gestos de mão dos NPCs, pelos nomes de gestures.inc.
enum class Gesture : uint8_t { Auto, None, Explain, Point, Refuse, Heart, Crossed, Hips, Head, Wring, Wave };
std::optional<Gesture> gestureNamed(std::string_view name);
// Alvos das mãos no instante `seconds`. `emphasis` (0..1) é a ênfase da voz; `seed` escolhe a fase de cada pessoa.
HandTargets gesturePose(Gesture gesture, float seconds, float emphasis, uint32_t seed);
} // namespace venn
