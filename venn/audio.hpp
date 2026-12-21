#pragma once

#include <glm/vec3.hpp>
#include <cstddef>

namespace venn {
struct Room;
struct View;


class Audio {
public:
    Audio();
    ~Audio();

    Audio(const Audio&) = delete;
    Audio& operator=(const Audio&) = delete;

    void update(glm::vec3 eye, glm::vec3 forward, float rain, bool strike, bool muted, const View* view = nullptr);
    void setRoom(const Room& room);
    void effect(int kind, glm::vec3 position);
    void feedback(glm::vec3 position, float strength);
    // Segue a legenda da simulação; devolve a amplitude para a mandíbula.
    float voice(int actor, glm::vec3 position, const char* text, float remaining);
    void step(glm::vec3 foot, bool rug, float strength);
    void reset();
    std::size_t ownedBytes() const;

private:
    struct State;
    State* state_ = nullptr;
};

} // namespace venn
