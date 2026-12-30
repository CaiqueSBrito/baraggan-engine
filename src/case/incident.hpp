#pragma once

#include "case.hpp"
#include "../gameplay/exploration.hpp"
#include "../blueprint/nodes/casa.hpp"
#include "occurrence_spec.hpp"
#include "../physics/ruins.hpp"
#include <filesystem>
#include <memory>
#include <optional>

namespace venn {
class Acoustics;
class Renderer;

class Incident final : public Structure {
public:
    Incident(const std::filesystem::path& packagePath, Renderer& renderer, Acoustics& acoustics, Audio& audio, const OccurrenceSpec& spec);
    void advance(Exploration&, View&, Audio&, float dt, const std::function<void()>& scene); // `scene`: ver Case::advance.
    void restored(Exploration&, View&, Audio&);
    Ruins& ruins() override { return ruins_; }
    std::optional<bool> strike(glm::vec3& point, glm::vec3 normal, int force, float radius, const Target& by) override;
private:
    const std::unique_ptr<Case> opened;
public:
    Case& game;
    const std::unique_ptr<Rubble>& rubble() const { return ruins_.rubble; } // O que `Case` grava.
    void reroute(); // A geometria mudou: refaz os caminhos de quem anda pela casa.
    // Retira de `impacts` o golpe que não mudou nada, se não foi do jogador.
    void rebuild(std::vector<Case::Impact>& impacts, bool restore, const Rubble::Snapshot* saved = nullptr);
private:
    void finish(Exploration&, View&, Audio&, float dt, int previousSpeaker);
    // Quem abriu um rombo afasta dele o escombro já parado, para poder passar.
    void clearBreaches();
    Renderer& renderer;
    Acoustics& acoustics;
    Ruins ruins_;
    bool broken_ = false; // Uma regra rompeu a casa neste quadro.
};
} // namespace venn
