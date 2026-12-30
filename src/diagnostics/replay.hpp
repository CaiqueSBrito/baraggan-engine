#pragma once

#include "../gameplay/exploration.hpp"
#include <memory>
#include <string_view>

namespace venn {
struct ReplayInput {
    Movement movement;
    glm::vec3 forward{};
    bool interact{}, reset{}, toggleFlashlight{}, toggleLamp{}, nextPeriod{}, nextWeather{};
};

class Replay {
public:
    static constexpr double step = 1. / 60.;

    Replay(std::string_view mode, std::string_view value, const Room& room, const View& initial);
    ~Replay();
    bool active() const;
    bool live() const;
    bool done() const;
    const View& startingView() const;
    ReplayInput input(const ReplayInput& live, const View& view, const Exploration& player);
    void frame(const View& view, const Exploration& player);
    const char* capture() const;
    void captureView(View& view) const;
    void presented();
    void finish();

private:
    struct State;
    std::unique_ptr<State> state;
};
}
