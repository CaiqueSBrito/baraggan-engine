#pragma once
#include "renderer.hpp"
#include <nlohmann/json.hpp>
#include <optional>
#include <string_view>

namespace venn {
class Exploration;

class Live {
public:
    explicit Live(int socket);
    ~Live();
    bool paused{}, step{}, stop{}, reset{}, clockSet{};
    void poll(Renderer&, View&, int& period, int& sky);
    const View& display(const View& player);
    const char* capture() const { return path.empty() ? nullptr : path.c_str(); }
    void presented(const Renderer&, const View&, const Exploration&);
    void failed(const char* error);
private:
    int listener, client = -1;
    bool pending = false;
    uint64_t ticks = 0;
    unsigned examined = 0;
    uint32_t openDoors = 0;
    int held = -1;
    std::string command, path, overlay;
    std::optional<Pose> observer;
    View detached;
    nlohmann::json result, index, events = nlohmann::json::array();
    void event(std::string_view name);
    void send(const nlohmann::json& data);
    void inspect(const View&, const Room&, std::string_view id);
};
}
