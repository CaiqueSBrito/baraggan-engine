#pragma once

#include "graph_editor.hpp"
#include "../actors/actors.hpp"
#include "../animation/state_machine.hpp"
#include <nlohmann/json.hpp>
#include <array>
#include <bitset>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace venn {
// Quadro dos controladores de animação do projeto: estados, transições, vínculos e ensaio. Edita um rascunho;
// quem confere, ensaia e grava é a sessão de autoria, pelos pedidos que `draw` devolve.
class AnimationGraph : GraphSheet {
public:
    using Json = nlohmann::json;
    struct Npc { std::string_view id, name, model; };
    // Elenco do projeto e os NPCs do lugar aberto; `chosen` é o escolhido na cena, ou nulo.
    struct Cast {
        std::span<const CharacterInfo> characters;
        std::span<const Npc> npcs;
        const Npc* chosen;
        bool busy; // A prévia do relevo segura os pedidos ao projeto.
    };
    struct Reply {
        Json job;              // Pedido de animação, ou nulo.
        bool gameplay = false; // O autor escolheu o outro modo.
    };

    Reply draw(const Workspace& workspace, const Cast& cast);
    // Resposta e recusa dos pedidos com a chave `graph`.
    void reply(const Json& job, Json result);
    void refuse(const Json& job, std::string message);
    void stale() { reads = ~0u; } // O catálogo mudou fora daqui: relê sem perder o rascunho.
    Json read() const;            // Próxima leitura pendente, ou nulo.

    bool dirty() const { return changed; }
    Json save() const; // Grava o rascunho.
    void requestSave() { saving = true; } // O mesmo, passando pela confirmação de quem é afetado.
    const std::string& name() const;
    const std::string& refusal() const { return message; } // Depois de um pedido que falhou; vazia se ele nem foi respondido.
    void clearNotice() { say({},false); }
    bool shared() const; // Algum modelo, NPC ou controlador usa o que está aberto.
    void users(std::span<const CharacterInfo> characters) const; // Lista quem usa, na janela atual.

    // Desfazer do rascunho, um passo por gesto.
    bool canUndo() const { return !moving && !undos.empty(); }
    bool canRedo() const { return !moving && !redos.empty(); }
    void history(bool redo);
    bool escaped() { return std::exchange(escapeUsed,false); } // O Esc deste quadro cancelou um gesto.

private:
    static constexpr std::size_t none = static_cast<std::size_t>(-1);
    // Leitura do rascunho para o desenho; refeita só quando ele muda.
    struct Card {
        std::string id, name, kind, detail, timing;
        float x, y;
        bool placed, entry, lost; // `lost`: o clipe ou o subgrafo não existe.
        bool hovered = false, focused = false, port = false;
    };
    struct Wire {
        std::size_t from, to;
        int lane; // Ordem entre as transições do mesmo par.
        std::string label;
        bool hovered = false;
    };
    struct Curve { ImVec2 a, c, d, b; };
    struct Live { // O que o ensaio mostra agora.
        std::string_view state, inner, from, to;
        float weight = 1;
    };
    struct Shot {
        struct Sample { std::string clip; float weight; };
        struct Overlay {
            float weight, seconds;
            std::array<float, animation::AdjustmentCount> adjustments{};
            std::bitset<animation::AdjustmentCount> adjusted;
        };
        std::string state;
        std::vector<Sample> samples; // Amostras ativas da árvore no estado de destino.
        std::vector<Overlay> overlays; // Na ordem das camadas autoradas.
        std::size_t sourceCount = 0;
        float alpha = 1, phase = 0;
        int since = 0; // Passo em que a última transição começou.
    };
    std::vector<Card> cards;
    std::vector<Wire> wires; // Na ordem de `transitions`.
    bool outdated = true;

    // Última leitura do projeto.
    Json clips, profiles, catalog, usedBy;
    unsigned reads = ~0u;
    int frame = -2;
    bool canRevert = false;

    std::string controller, revision;
    Json base, draft, settled; // Gravada, em edição e no último passo do desfazer. `base` nula: ainda não gravado.
    std::vector<Json> undos, redos;
    bool changed = false, touched = false, conflict = false;
    unsigned holding = 0; // Campo ativo no quadro anterior.

    std::string state, pendingFrom; // Estado escolhido e o que espera o destino de uma transição.
    std::size_t transition = none;
    std::string message;
    bool failed = false;
    enum class Dialog { None, Create, Share, Leave } dialog = Dialog::None;
    std::string wanted, draftName; // `wanted` vazio com Leave: criar outro.
    std::string parameterName, parameterType; // Do parâmetro novo.
    std::string layerName; // Da camada de pose nova.
    std::string idOwner, idText; // ID em digitação e o estado a que ele pertence.
    Json job; // Ação à espera de sair; a definição e a revisão entram na saída.
    search::Box box;

    std::string modelId; // Do vínculo em edição, com os perfis na ordem de escolha.
    std::vector<std::string> order;
    bool orderRead = false;

    float grabX = 0, grabY = 0, spawnX = 0, spawnY = 0;
    bool framing = false, adding = false, picking = false, moving = false, pulling = false;
    bool escapeUsed = false, saving = false;

    // Ensaio: os eventos por passo; o quadro i é o estado depois de i passos.
    std::vector<Shot> shots;
    std::vector<std::pair<int,Json>> events;
    int cursor = 0;
    double clock = 0;
    bool playing = false, asking = false, advancing = false;

    void open(std::string id);
    void close();
    void discard();
    void create(const std::string& id, const std::string& title);
    void adopt(Json definition);
    void keepSelection();
    void requestNew();
    void requestApply();
    void say(std::string text, bool bad);
    void touch(); // Depois de qualquer mudança que valha para o jogo.
    void commit();
    void describe();
    void place();
    bool known(std::string_view id) const;
    const Json* clip(std::string_view id) const;
    const std::string& controllerName(const std::string& id) const;
    std::string transitionText(const Json& item) const;
    std::vector<search::Entry> sources(std::string_view kind = {}, bool loopsOnly = false) const;

    void addState(std::string_view source, float x, float y);
    void renameState(const std::string& from, const std::string& to);
    void removeState(const std::string& id);
    void connect(const std::string& from, const std::string& to);
    void eraseChosen();
    void chooseState(std::string id);
    void chooseTransition(std::size_t index);
    // Lista de estados; o ID escolhido agora, ou vazio.
    std::string stateCombo(const char* id, const std::string& shown, const std::string& current) const;

    void outline();
    void parameters();
    void rehearsal();
    void advance(float dt);
    void stopRehearsal();
    void act(Json action);
    Json rehearsed(const std::string& parameter, const Json& spec) const;
    Json script() const;
    Live live() const;
    bool tools(const Area& area);
    void dialogs(const Cast& cast);
    void canvas(const Area& area);
    void paint(const Area& area, std::size_t target) const;
    void overlay(const Area& area) const;
    void inspector(const Cast& cast);
    void stateForm();
    void blendForm(Json& state, bool directional);
    void transitionForm();
    void conditions(Json& item);
    void controllerForm(const Cast& cast);
    void layersForm();
    void layerForm(Json& layer);
    void bindings(const Cast& cast);
    Curve curve(const Area& area, const Wire& wire) const;
    Area pill(const Area& area, const Wire& wire) const;
    std::size_t cardAt(const Area& area, ImVec2 at) const;
    void spawnAt(const Area& area, bool cursorToo);
    Json dispatch();
};
} // namespace venn
