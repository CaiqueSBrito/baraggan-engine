#pragma once

#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <vector>

namespace venn {
class Actors;

// Painel Movimento de um NPC ou corpo da casa. Escolhe um movimento nomeado do projeto (ou Básico),
// gerencia estados livres e ajustes finos via `cast` e controla o ensaio "Ver movimento".
class MovementPanel {
public:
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

private:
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
};

} // namespace venn
