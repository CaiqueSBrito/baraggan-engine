#pragma once
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

namespace venn {
struct Room;

// O apoio de quem anda: num piso que escorrega, a velocidade demora a chegar à intenção. Dura instantes e não é salvo.
struct Footing {
    glm::vec2 velocity{};        // m/s, como o corpo andou de fato no último passo.
    glm::vec2 lean{};            // Para onde o tronco cai, no mundo; 0 a 1.
    float stumble = 0, rest = 0; // Segundos de corrida cortada e até poder tropeçar outra vez.
    float jolt = 0;              // Força da reação que começou neste passo, de 0 a 1; quem anda zera antes de `trip`.
    bool sliding = false;        // Deslizou no último passo ou ainda não alcançou a intenção.
    // `stroll` é a velocidade de passeio de quem anda: até ela nada acontece. Devolve se o chão agiu neste passo;
    // aí o corpo vai com `velocity`.
    bool step(glm::vec2 wish, float slip, float stroll, float dt);
    bool trip(glm::vec2 way, float stroll); // Falso andando ou logo depois de outro tropeço.
    // Quanto dos `speed` m/s ele faz rumo a `next`. `last` é a velocidade do quadro anterior.
    float along(const Room& room, float wetness, glm::vec3 feet, glm::vec3 next, float speed, float stroll, float last,
                float width, float dt);
};
} // namespace venn
