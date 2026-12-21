#pragma once

#include "actors.hpp"
#include "behavior.hpp"
#include "case.hpp"
#include "exploration.hpp"
#include "rubble.hpp"
#include <memory>
#include <optional>

namespace venn {
class Renderer;

struct Breach {
    std::vector<uint32_t> hidden;
    std::vector<Vertex> vertices;
    std::vector<uint32_t> indices;
};

class Incident {
public:
    Incident(int channel, Renderer& renderer, Audio& audio);
    void advance(Exploration&, View&, Audio&, Actors&, float dt);
    void clear(const View&);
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
