#pragma once

#include "behavior.hpp"
#include "case.hpp"
#include "exploration.hpp"
#include "nodes/casa.hpp"
#include "occurrence_spec.hpp"
#include "ruins.hpp"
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
    Ruins& ruins() override { return ruins_; }
    std::optional<bool> strike(glm::vec3& point, glm::vec3 normal, int force, float radius, const Target& by) override;
    Case game;
private:
    friend class Case;
    // Retira de `impacts` o golpe que não mudou nada, se não foi do jogador.
    void rebuild(std::vector<Case::Impact>& impacts, bool restore, const Rubble::Snapshot* saved = nullptr);
    // Quem abriu um rombo afasta dele o escombro já parado, para poder passar.
    void clearBreaches();
    void reroute(); // A geometria mudou: refaz os caminhos de quem anda pela casa.
    Renderer& renderer;
    Acoustics& acoustics;
    Ruins ruins_;
    bool broken_ = false; // Uma regra rompeu a casa neste quadro.
    const std::unique_ptr<Rubble>& rubble = ruins_.rubble; // O que `Case` grava.
    std::shared_ptr<const Species> parasite;
    std::optional<Behavior> behavior;
};
} // namespace venn
