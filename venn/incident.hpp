#pragma once

#include "behavior.hpp"
#include "case.hpp"
#include "exploration.hpp"
#include "occurrence_spec.hpp"
#include "ruins.hpp"
#include <filesystem>
#include <memory>
#include <optional>

namespace venn {
class Acoustics;
class Renderer;

class Incident {
public:
    Incident(const std::filesystem::path& packagePath, Renderer& renderer, Acoustics& acoustics, Audio& audio, const OccurrenceSpec& spec);
    void advance(Exploration&, View&, Audio&, float dt);
    bool clear(const View&); // true se retirou escombro
    Case game;
private:
    friend class Case;
    // Retira de `impacts` o golpe de criatura que não mudou nada.
    void rebuild(std::vector<Case::Impact>& impacts, bool restore, const Rubble::Snapshot* saved = nullptr);
    // Quem abriu um rombo afasta dele o escombro já parado, para poder passar.
    void clearBreaches();
    void reroute(); // A geometria mudou: refaz os caminhos de quem anda pela casa.
    Renderer& renderer;
    Acoustics& acoustics;
    Ruins ruins;
    const std::unique_ptr<Rubble>& rubble = ruins.rubble; // O que `Case` grava.
    std::shared_ptr<const Species> parasite;
    std::optional<Behavior> behavior;
};
} // namespace venn
