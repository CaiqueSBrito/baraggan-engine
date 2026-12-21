#pragma once

#include <glm/vec3.hpp>
#include <cstddef>

namespace venn {

class Audio {
public:
    Audio();
    ~Audio();

    Audio(const Audio&) = delete;
    Audio& operator=(const Audio&) = delete;

    void update(glm::vec3 eye, glm::vec3 forward, float rain, bool strike, bool muted);
    void step(glm::vec3 foot, bool rug, float strength);
    void reset();
    std::size_t ownedBytes() const;

private:
    struct State;
    State* state_ = nullptr;
};

} // namespace venn
