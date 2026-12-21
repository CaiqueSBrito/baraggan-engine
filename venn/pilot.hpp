#pragma once

#include "exploration.hpp"

namespace venn {
class Case;
struct View;

struct Pilot {
    Movement input(Case&, Exploration&, const Room&, View&);
    bool done() const;
    const char* capture() const;

private:
    enum class Stage {
        Cabin, Exit, Tailgate, Front, Knock, Enter, Interview, Reopen, Climb, Collect,
        Save, Breach, Change, Restore, Return, Place, Sound, Shoot, Pay, Balance, Close, End
    };

    void next(Stage, const char* capture = nullptr);
    [[noreturn]] void fail(const char*, const Case&, const Exploration&, const View&) const;
    bool clearShot(const Case&, const Exploration&, glm::vec3 eye, glm::vec3 point) const;
    bool aimPlacement(const Case&, const Exploration&, View&) const;

    Stage stage_ = Stage::Cabin;
    const char* capture_ = nullptr;
    unsigned frame_{}, ticks_{}, waypoint_{}, attempts_{};
    uint64_t revision_{};
    glm::vec2 savedPosition_{};
    glm::vec3 savedForward_{}, savedAmplifier_{};
    int wall_{};
    std::size_t originalBodies_{}, brokenBodies_{};
    int savedLoaded_{}, shotLoaded_{};
};
} // namespace venn
