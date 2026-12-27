#pragma once

#include "problems.hpp"
#include "search.hpp"
#include "workspace.hpp"
#include <nlohmann/json.hpp>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace venn {
// Quadro de blueprints e os vínculos deles com os objetos e as regras da casa aberta.
class GraphEditor {
public:
    using Json = nlohmann::json;
    // O que o quadro pede ao editor, dono da seleção, do histórico e da cena.
    struct Reply {
        enum Kind { None, Select, Bind, Ready, Open, Show, Test, Arrange } kind = None;
        std::string object, graph; // Vazio, `object` pede uma casa em Open e uma regra nova em Ready.
        bool record = false; // Fecha um passo do desfazer agora, sem esperar o mouse.
        Json action;         // De Arrange: a operação de studio.arrange.
    };

    // `chosen` é o objeto ou a regra em edição, ou vazio.
    Reply draw(Json& d, const Json& types, const Workspace& workspace, const Json& entities, const Json& ready,
               std::string_view house, const std::string& chosen, const Json& movements);
    // Regras da casa, com o estado e o blueprint de cada uma, e o botão que cria outra.
    static Reply rules(const Json& d, std::string_view house, const std::string& chosen);
    // Nome, estado e remoção de uma regra; o vínculo dela é o de `section`.
    static Reply rule(const Json& d, const std::string& id);
    // Vínculo de um objeto, dentro da janela de quem chama.
    Reply section(Json& d, const Json& types, const Json& entities, const Json& ready, const std::string& id);
    void open(const std::string& graph, std::string_view node = {});
    // Canto do quadro reservado à imagem da cena; tamanho zero quando não há o que mostrar.
    Area preview(const Workspace& workspace) const;
    // Desfaz o gesto em andamento: mover um cartão ou ligar dois pinos.
    bool cancelConnection();
    // Erros de todos os grafos e dos vínculos de `house`, com o que fazer em cada um.
    std::vector<Problem> problems(const Json& d, const Json& types, const Json& entities, std::string_view house,
                                  const Json& movements) const;
    struct Refusal {
        std::string why, fix;
        bool empty() const { return why.empty(); }
    };
    // Por que o objeto não aceita o blueprint; vazio se aceita. Mesma regra do validador.
    static Refusal refusal(const Json& d, const Json& types, const Json& entities, const std::string& id,
                           const std::string& graph);
    // O mesmo, para um blueprint pronto, que só serve ao tipo de dono dele.
    static Refusal refusal(const Json& ready, const Json& types, const Json& entities, const std::string& id);
    static void bind(Json& d, const std::string& id, const std::string& graph);

private:
    // Leitura de um grafo: as views apontam para o JSON e só valem enquanto ele não muda.
    struct Board {
        const Json* actions{}; // `studio.actions`: valem nos pinos de ação junto das de fábrica.
        struct Node {
            std::string_view id, title, subtitle, kind;
            float x, y, height;
            std::size_t firstPin, inputs, outputs;
            const char *error, *fix;
            std::string_view detail; // Entrada de que o erro fala.
            bool hovered;
        };
        struct Pin {
            std::string_view name, type;
            std::size_t node;
            float y;
            bool output, required;
            int links;
            bool hot;
        };
        struct Link {
            std::size_t from, to;
            const char *error, *fix;
        };
        std::vector<Node> nodes;
        std::vector<Pin> pins;
        std::vector<Link> links;
        std::vector<std::size_t> order;

        void clear();
        std::size_t findNode(std::string_view id) const;
        std::size_t findPin(std::string_view endpoint, bool output) const;
        void describe(const Json& graph, const Json& types);
        void arrange(const Json& items);
        void place(Json& items) const;

    private:
        void connect(const Json& edges);
        void check(const Json& graph, const Json& types);
        void cycles();
    } board;
    // `pendingOutput` é "nó.pino", como nas ligações do grafo.
    std::string graphId, nodeId, object, pendingOutput, draftName, filter;
    std::string owner; // Nome de `object` neste quadro.
    const char* connectionMessage = nullptr;
    enum class Dialog { None, Create, Rename, Remove } dialog = Dialog::None;
    search::Box box; // Só uma lista de escolha fica aberta por vez.
    Json before;     // Nós como estavam antes de arrastar um cartão; nulo fora do arraste.
    Json checked;    // Grafo comparado por último com a origem dele, e o resultado.
    bool pristine = false;
    float grabX = 0, grabY = 0;
    float panX = 0, panY = 0, zoom = 1; // Ponto do quadro no canto da área, e a escala.
    float spawnX = 0, spawnY = 0;       // Onde nasce o próximo nó, em coordenadas do quadro.
    bool framing = false, centering = false, picking = false, panning = false;
    bool holdingPin = false, cancelMove = false;
    bool placed = false; // `object` tem lugar na cena; uma regra não tem.

    void dialogs(Json& d, const Area& center);
    void list(Json& d, const Json& types, const Json& entities, const Json& ready, std::string_view house,
              const std::string& chosen, Reply& reply);
    // Botão com a escolha atual, que abre a lista com busca feita por `fill`; nulo se nada foi escolhido agora.
    template<class Fill>
    const search::Entry* pick(const std::string& label, const char* hint, Fill&& fill);
    void parameters(Json& d, const Json& types);
    void variables(Json& d);
    void binding(Json& d, const Json& types, const Json& entities, const std::string& id, bool openable, Reply& reply);
    void chooseGraph(const Json& d, const Json& types, const Json& entities, const std::string& id, const char* label,
                     Reply& reply);
    void tools(const Workspace& workspace, Json* graph, const Json& types, bool used, Reply& reply);
    void canvas(const Area& area, const Area& hole, Json& graph, const Json& types, Reply& reply);
    void paint(const Area& area, const Json& items) const;
    void header(const Area& area, const Area& hole, const Json& entities, Reply& reply);
    void inspector(Json& d, Json& graph, const Json& types, const Json& movements, Reply& reply);
    bool brokenLinks(Json& graph, std::string_view node);
    void addNode(Json& graph, const Json& types, const std::string& type);
    void removeNode(Json& graph);
    float scale() const;
    ImVec2 screen(const Area& area, float x, float y) const;
    void zoomTo(const Area& area, float value, ImVec2 anchor);
    void spawnAt(const Area& area, const Area& hole, bool cursor);
};
} // namespace venn
