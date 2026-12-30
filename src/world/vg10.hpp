#pragma once

#include "../gameplay/interactions.hpp"
#include <array>

namespace venn::vg10 {
// Contrato dos pacotes antigos: quatro colisores após as portas e três pontos, sem metadados.
// Os textos e a dependência da terceira observação não são regras de Exploration.
using Points = std::array<glm::vec3,3>;
inline constexpr Drag drags[] = {
    {"table", .73f, "[G] Segure para mover a mesa"},
    {"chair", .54f, "[G] Segure para mover a poltrona"},
};
// Vocabulário e papéis das gravações v1 feitas com VG10.
inline constexpr int replayClue = 2;
inline constexpr auto dragScript = "mover_poltrona";
inline constexpr auto dragged = "poltrona deslocada";
inline constexpr auto released = "poltrona solta";
inline constexpr auto dragGoal = "poltrona agarrada, deslocada e solta";
inline constexpr auto dragRole = drags[1].role;
inline constexpr const char* replayKeys[] = {"mesa", "poltrona"};
inline void layout(Interactions& room) {
    room.drags = drags;
    room.layer = 2;
    room.reserved = 4;
}
inline void readClues(Interactions& room, const Points& points) {
    room.clues = {
        {points[0], room.doors, .15f, "[E] Examinar revista   [G] Mover mesa", "Revista de música. Um LP de selo vermelho na capa."},
        {points[1], room.doors, .095f, "[E] Examinar café   [G] Mover mesa", "Café esquecido. Os óculos ainda estão sobre a mesa."},
        {points[2], room.doors+3, .17f, "[E] Examinar disco", "O mesmo selo vermelho da capa. A agulha está em repouso.",
         1u, "Um LP de selo vermelho. A agulha está em repouso."},
    };
}
} // namespace venn::vg10
