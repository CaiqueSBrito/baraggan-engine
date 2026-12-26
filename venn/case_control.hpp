#pragma once

#include <glm/vec3.hpp>
#include <nlohmann/json.hpp>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

struct SDL_Joystick;

namespace venn {
class Case;
class Exploration;
class Navigator;
struct CaseAction;
struct ReplayInput;
struct Room;
struct Route;
struct View;
namespace dialogue { struct Topic; }

// Opera o caso pelo canal local: lê o estado, age com as entradas do jogador e explica o que falta.
// Nada aqui força posição, porta, prova ou desfecho. Só existe na compilação de desenvolvimento.
class CaseControl {
public:
    CaseControl(Case& game, Exploration& player, const Room& room, View& view,
                std::function<glm::vec3(std::string_view)> locate, std::function<void()> startGamepad);
    ~CaseControl();
    // Atende state, act, wait e why; false quando o comando é de outro módulo.
    bool command(const std::string& name, const nlohmann::json& args);
    // Uma ação ou espera em curso pede quadros de passo fixo.
    bool busy() const { return job != Job::None; }
    // As entradas vêm daqui, e não da janela. Com o controle virtual, elas passam pela janela.
    bool drives() const { return busy() && job != Job::Pad; }
    // Entradas deste quadro, antes da simulação.
    void input(ReplayInput& controls, bool& flashlight);
    // Depois da simulação: true quando `result` recebeu a resposta.
    bool settle(nlohmann::json& result);

private:
    enum class Job : uint8_t { None, Press, Hold, Walk, Look, Say, Wait, Pad };
    nlohmann::json state() const;
    nlohmann::json creature(size_t index) const;
    nlohmann::json why(const std::string& target) const;
    void act(const nlohmann::json& args);
    void expect(const nlohmann::json& args);
    void walk(const nlohmann::json& args);
    // Procura o caminho de `feet` até o destino da rota. Falso: não há.
    bool search(glm::vec3 feet);
    void step(ReplayInput& controls);
    void look(const nlohmann::json& args);
    void say(const nlohmann::json& args);
    void pad(const nlohmann::json& args);
    void unplug();
    void speak();
    bool met();
    glm::vec3 target(const std::string& id) const;
    void begin(Job job, float seconds);
    void finish(nlohmann::json reply);
    void fail(std::string_view entity, std::string_view field, std::string cause, std::string_view fix);

    Case& game;
    Exploration& player;
    const Room& room;
    View& view;
    std::function<glm::vec3(std::string_view)> locate;
    std::function<void()> startGamepad;
    std::unique_ptr<Navigator> navigator;
    std::unique_ptr<Route> route;

    Job job{};
    std::string action;             // nome devolvido na resposta
    nlohmann::json before, reply;   // estado no pedido e resposta pronta
    nlohmann::json condition;       // argumentos de wait
    const CaseAction* pressed{};
    const dialogue::Topic* topic{};
    bool spoken{};
    unsigned ticks{}, limit{}, moved{};
    glm::vec3 last{};               // última posição com avanço, para detectar bloqueio

    // Controle virtual do SDL: percorre o mesmo caminho de um aparelho ligado.
    uint32_t device{};
    SDL_Joystick* joystick{};
    struct Rumble { unsigned count{}; uint16_t low{}, high{}, strongest{}; } rumble;
};
} // namespace venn
