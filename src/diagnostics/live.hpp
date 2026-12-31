#pragma once
#include "ipc_live.hpp"
#include "../render/renderer.hpp"
#include <nlohmann/json.hpp>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace venn {
class Exploration;
class Audio;

class Live {
public:
    Live(int channel, std::filesystem::path index);
    bool paused{}, step{}, stop{}, reset{}, clockSet{};
    std::string incident; // ID da ocorrência aberta: recusa o que recria a casa ou muda o relógio por fora dela.
    // Comandos de quem abriu o canal. `extension` diz se o comando é seu; `settle`, chamado a cada quadro
    // apresentado, preenche a resposta e devolve true quando ela está pronta.
    std::function<bool(const std::string& command, const nlohmann::json& args)> extension;
    std::function<bool(nlohmann::json& result)> settle;
    // Centro de um objeto pelo caminho no editor ou pelo número do colisor.
    bool packaged(std::string_view id) const; // Peça da planta, com colisor no pacote.
    glm::vec3 locate(const View&, const Room&, std::string_view id) const;
    void poll(Renderer&, View&, int& period, int& sky);
    bool driveAbandoned() const {
        const auto it = abandonedResult.find("command");
        return abandoned && it != abandonedResult.end() && it->is_string() && *it == "drive";
    }
    const View& display(const View& player);
    const char* capture() const { return path.empty() ? nullptr : path.c_str(); }
    void presented(const Renderer&, const View&, const Exploration* player, const Audio* audio);
    void setIndex(std::filesystem::path index);
    void failed(const char* error);
private:
    ipc::LiveTransport transport;
    bool pending = false, extended = false, stopping = false, abandoned = false;
    uint64_t ticks = 0;
    uint64_t frameStart = 0; // Início desta volta do laço, em ns.
    unsigned examined = 0;
    uint32_t openDoors = 0;
    int held = -1;
    std::string command, path, overlay;
    std::optional<Pose> observer;
    View detached;
    std::filesystem::path indexPath;
    nlohmann::json result, abandonedResult, index, events = nlohmann::json::array();
    struct Span { uint32_t first, count; const nlohmann::json* object; };
    Span bodies(const Room&, std::string_view id) const;
    void event(std::string_view name);
    void send(const nlohmann::json& data);
    void inspect(const View&, const Room&, std::string_view id);
};
}
