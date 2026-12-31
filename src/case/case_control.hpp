#pragma once

#include "../gameplay/driving.hpp"
#include <SDL3/SDL_scancode.h>
#include <glm/vec3.hpp>
#include <nlohmann/json.hpp>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

struct SDL_Joystick;

namespace venn {
class Case;
class Exploration;
class Navigator;
struct CaseAction;
class Creature;
class Habitat;
struct ReplayInput;
struct Room;
struct Route;
struct View;

// O que o canal pede a quem roda a partida, com ou sem ocorrência.
struct PlayPort {
    std::function<const CaseAction*(std::string_view)> action; // Pela tabela desta partida; nulo: não existe.
    std::function<void(const CaseAction&, ReplayInput&)> press; // O mesmo caminho do teclado: regras e depois o nativo.
    std::function<void(SDL_Scancode)> release;
    std::function<bool()> power;
    std::function<double()> daySecond; // Segundos desde a meia-noite.
    std::function<std::string()> message, hint; // O aviso e a dica na tela; vazio: nenhum.
    std::function<bool()> covered; // Um painel ou uma pergunta segura o jogador.
    std::function<const Habitat*()> creatures; // As que vivem na partida; nulo: nenhuma.
    std::function<const class Driving*()> vehicle; // O dirigível; nulo: a partida não tem.
    std::function<bool()> canDrive;
};

// Opera a partida pelo canal local: lê o estado, age com as entradas do jogador e explica o que falta.
// Nada aqui força posição, porta, prova ou desfecho. Só existe na compilação de desenvolvimento.
class CaseControl {
public:
    CaseControl(Case* game, Exploration& player, const Room& room, View& view,
                std::function<glm::vec3(std::string_view)> locate, std::function<void()> startGamepad, PlayPort port);
    ~CaseControl();
    void rebind(Case*, Exploration&, const Room&, View&) noexcept;
    // Atende state, act, wait e why; false quando o comando é de outro módulo.
    bool command(const std::string& name, const nlohmann::json& args);
    // Uma ação ou espera em curso pede quadros de passo fixo.
    bool busy() const { return job != Job::None; }
    // Desloca a rota, o último ponto e o navegador em `d`, acompanhando a casa.
    void translate(glm::vec3 d);
    // As entradas vêm daqui, e não da janela. Com o controle virtual, elas passam pela janela.
    bool drives() const { return busy() && job != Job::Pad; }
    bool driving() const { return job == Job::Drive; }
    DriveControls driveInput() const { return driveTicks_ < limit ? drive_ : DriveControls{}; }
    void driveFrame(const Driving&);
    void cancelDrive();
    bool validateDrive();
    // A tecla que `act hold` segura; SDL_SCANCODE_UNKNOWN: nenhuma. Só o canal a solta.
    SDL_Scancode holding() const;
    // Entradas deste quadro, antes da simulação.
    void input(ReplayInput& controls);
    // Depois da simulação: true quando `result` recebeu a resposta.
    bool settle(nlohmann::json& result);

private:
    enum class Job : uint8_t { None, Press, Hold, Click, Walk, Look, Say, Wait, Pad, Drive };
    void startDrive(const nlohmann::json&);
    nlohmann::json state() const;
    void occurrence(nlohmann::json& state) const; // Junta o que só existe na ocorrência.
    nlohmann::json creature(const Creature& c) const;
    nlohmann::json why(const std::string& target) const;
    void act(const nlohmann::json& args);
    void expect(const nlohmann::json& args);
    void walk(const nlohmann::json& args);
    // Procura o caminho de `feet` até o destino da rota. Falso: não há.
    bool search(glm::vec3 feet);
    void step(ReplayInput& controls);
    void look(const nlohmann::json& args);
    void key(const nlohmann::json& args);
    // Os botões do inventário e do painel de aparelhos, com as mesmas condições.
    void item(const nlohmann::json& args);
    void say(const nlohmann::json& args);
    void pad(const nlohmann::json& args);
    void unplug();
    void speak(ReplayInput& controls);
    bool met();
    glm::vec3 target(const std::string& id) const;
    void begin(Job job, float seconds);
    void finish(nlohmann::json reply);
    void fail(std::string_view entity, std::string_view field, std::string cause, std::string_view fix);

    Case* game; // Nulo: a partida não tem ocorrência.
    Exploration* player;
    const Room* room;
    View* view;
    std::function<glm::vec3(std::string_view)> locate;
    std::function<void()> startGamepad;
    PlayPort port;
    std::unique_ptr<Navigator> navigator;
    std::unique_ptr<Route> route;

    Job job{};
    std::string action;             // nome devolvido na resposta
    nlohmann::json before, reply;   // estado no pedido e resposta pronta
    nlohmann::json condition;       // argumentos de wait
    const CaseAction* pressed{};
    std::unique_ptr<const CaseAction> typed; // Tecla avulsa de `act key`.
    struct SayTopic { std::string npcId, id, category, text; };
    std::optional<SayTopic> sayTopic_;
    bool spoken{};
    unsigned ticks{}, limit{}, moved{};
    bool cabPassage_ = false;
    DriveControls drive_{};
    unsigned driveTicks_{};
    nlohmann::json drivenVehicle_;
    glm::vec3 last{};               // última posição com avanço, para detectar bloqueio

    // Controle virtual do SDL: percorre o mesmo caminho de um aparelho ligado.
    uint32_t device{};
    SDL_Joystick* joystick{};
    struct Rumble { unsigned count{}; uint16_t low{}, high{}, strongest{}; } rumble;
};
} // namespace venn
