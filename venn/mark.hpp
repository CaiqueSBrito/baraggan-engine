#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace venn {
enum class MarkKind : uint8_t { Wound, Blood, Dressing, Dirt }; // Na ordem de `field` em flesh.slang.
// Esquerda e direita são as de quem tem o corpo.
enum class BodyPart : uint8_t {
    Head, Torso, LeftArm, RightArm, LeftForearm, RightForearm, LeftLeg, RightLeg, LeftShin, RightShin, Count
};
enum class BodySide : uint8_t { Front, Back, Left, Right }; // Com os braços ao longo do corpo.
constexpr size_t MaxMarks = 8; // Por corpo; as que passam disso não aparecem.

// O que se vê num ponto do corpo, preso à pele em repouso. Num corpo de gente, o ponto é uma parte e um lado dela,
// e o curativo dá a volta na parte; `species`, o id de uma parte da espécie, cobre a parte inteira no lugar deles.
// O texto só precisa durar a chamada de Actors::animate.
struct Mark {
    MarkKind kind{};
    BodyPart part = BodyPart::Torso;
    BodySide side{};
    std::string_view species;
    float along = .5f;   // Do começo ao fim da parte: do quadril ao pescoço, do ombro ao cotovelo, do joelho ao pé.
    float radius = .06f; // Metros; no curativo, metade da largura da faixa.
    float amount = 1.f;  // 0 a 1.
    float age{};         // Ferida e sangue: 0 fresco, 1 seco.
};
}
