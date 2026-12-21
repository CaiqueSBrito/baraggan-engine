#pragma once
#include <glm/vec3.hpp>
#include <cstddef>
#include <string_view>

namespace venn {
struct Room;
struct View;
class Audio {
public:
    Audio();
    ~Audio();
    Audio(const Audio&) = delete;
    Audio& operator=(const Audio&) = delete;
    void update(glm::vec3 eye, glm::vec3 forward, float rain, bool muted, const View* view = nullptr);
    void thunder(float delay, float volume);
    void setRoom(const Room& room);
    void effect(int kind, glm::vec3 position);
    void feedback(glm::vec3 position, float strength);
    // Segue a legenda da simulação; devolve a amplitude para a mandíbula.
    float voice(int actor, glm::vec3 position, const char* text, float remaining);
    void step(glm::vec3 foot, bool rug, float strength);
    bool play(std::string_view clip, glm::vec3 position, float level = .6f, float pitch = 1.f);
    bool ui(std::string_view clip, float level = .3f);
    int loop(std::string_view clip, glm::vec3 position, bool spatial = true);
    bool setLoop(int id, float level, float pitch = 1.f, glm::vec3 position = {});
    void stopLoop(int id);
    void setPaused(bool paused);
    void reset();
    std::size_t ownedBytes() const;
private:
    struct State;
    State* state_ = nullptr;
};
} // namespace venn
