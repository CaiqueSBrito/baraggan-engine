#pragma once

#include <nlohmann/json_fwd.hpp>

#include <cstddef>

namespace venn {

// Procedimentos de socorro no inspetor. Trabalha numa cópia de `studio.treatments`, só com o que difere de fábrica; o
// Editor grava no rascunho e refaz o Studio.
class TreatmentsPanel {
public:
    // Devolve se mudou. `ended`: o gesto acabou, e a mudança vale uma entrada do histórico.
    bool draw(nlohmann::json& treatments, bool& ended);

private:
    std::size_t chosen = 0; // Posição em Clinic::usualCare().
};

} // namespace venn
