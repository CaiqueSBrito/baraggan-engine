#pragma once

#include "actors.hpp"
#include "behavior.hpp"
#include "case.hpp"
#include "exploration.hpp"
#include "occurrence_spec.hpp"
#include "rubble.hpp"
#include <memory>
#include <optional>

namespace venn {
class Renderer;

class Incident {
public:
    Incident(int channel, Renderer& renderer, Audio& audio, const OccurrenceSpec& spec);
    void advance(Exploration&, View&, Audio&, Actors* actors, float dt);
    bool clear(const View&); // true se retirou escombro
    Case game;
private:
    friend class Case;
    void rebuild(const std::vector<glm::vec3>& impacts, bool restore, const Rubble::Snapshot* saved = nullptr);
    Renderer& renderer;
    int channel;
    std::optional<Behavior> behavior;
    std::optional<Room> original;
    std::unique_ptr<Rubble> rubble;
    size_t applied{};
};
} // namespace venn
