#pragma once

#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <vector>

namespace venn {
class Actors;
struct Overlay;

// Painel Movimento de um NPC ou corpo da casa. Escolhe um movimento nomeado do projeto (ou Básico),
// gerencia estados livres e ajustes finos via `cast` e controla o ensaio "Ver movimento".
class MovementPanel {
public:
    static constexpr float StepSeconds = 1.f / 30.f; // Um quadro da base de movimento (30 Hz).

    struct Reply {
        bool sceneChanged = false;       // Mudou draft["motion"][owner]; o Editor grava passo e revalida blueprints.
        nlohmann::json castAction;       // Pedido `cast` (movement_set ou movement_remove); nulo quando não há.
        bool toggleRehearsal = false;    // Clicou em "Ver movimento" ou "Parar".
        bool startState = false;         // Clicou em "Ver" num estado.
        bool stateChanged = false;       // Trocou a opção da lista "Estado".
        std::string rehearsalState;      // Vazio para Normal, ou nome do estado.
        std::string notice;              // Aviso curto de validação no painel.
    };

    Reply draw(nlohmann::json& draft, const std::string& owner, const nlohmann::json& projectMovements,
               const Actors& actors, bool rehearsing, const std::string& activeState, std::string_view currentScene);

    [[nodiscard]] bool debugging() const { return debugSearch; }
    [[nodiscard]] bool paused() const { return rehearsalPaused; }
    [[nodiscard]] float timeScale() const;
    [[nodiscard]] bool stepRequested();
    void drawOverlay(const Actors& actors, const Overlay& overlay, std::string_view actorId) const;

private:
    void drawDebug(const Actors& actors, std::string_view owner, bool rehearsing);

    bool openNewModal = false;
    bool openRenameModal = false;
    std::string newMovementName;
    std::string renameBuffer;
    std::string newStateName;
    std::string lastOwner;
    std::string lastMovId;
    std::vector<std::string> stateNameBuffers;
    std::string dragKey;
    float dragValues[2]{};
    bool dragging = false;

    bool debugSearch = false;
    int speedIndex = 0; // 0: 1.0x, 1: 0.5x, 2: 0.25x, 3: 0.1x
    bool rehearsalPaused = false;
    bool stepPending = false;
    double jumpFlashUntil = -1.0;
};

} // namespace venn
