#pragma once

#include "problems.hpp"
#include "search.hpp"
#include "../ui/workspace.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cstddef>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace venn {
// Disposição por colunas dos quadros de nós, nas medidas do quadro a 100%.
namespace graphlayout {
struct Card {
    float x, y, height;
    bool fixed;  // Já tem lugar: não se move, e os soltos ficam abaixo dele.
    bool source; // Só fornece valor: fica na coluna anterior à de quem o usa.
};
struct Wire { std::size_t from, to; };
struct Spacing { float inset, width, columnGap, rowGap; };

// Dá lugar aos cartões soltos: cada um fica à direita de tudo que o alimenta, na ordem recebida.
inline void columns(std::span<Card> cards, std::span<const Wire> wires, const Spacing& spacing) {
    constexpr auto none = std::numeric_limits<std::size_t>::max();
    float top = spacing.inset;
    for (const auto& card : cards) if (card.fixed) top = std::max(top,card.y+card.height+spacing.rowGap);
    std::vector<std::size_t> depth(cards.size());
    bool moved = true;
    for (std::size_t pass = 1; moved && pass < cards.size(); ++pass) {
        moved = false;
        for (const auto& wire : wires) {
            const auto from = depth[wire.from]+1;
            auto& to = depth[wire.to];
            // Um laço de execução não tem coluna final; o limite impede que ele cresça.
            if (to >= from || from >= cards.size()) continue;
            to = from;
            moved = true;
        }
    }
    // Um valor fica na coluna anterior à de quem o usa, não no começo do quadro.
    moved = true;
    for (std::size_t pass = 1; moved && pass < cards.size(); ++pass) {
        moved = false;
        for (std::size_t i = 0; i < cards.size(); ++i) {
            if (!cards[i].source) continue;
            auto next = none;
            for (const auto& wire : wires) if (wire.from == i) next = std::min(next,depth[wire.to]);
            if (next == none || next <= depth[i]+1) continue;
            depth[i] = next-1;
            moved = true;
        }
    }
    std::vector<float> column(cards.size(),top);
    for (std::size_t i = 0; i < cards.size(); ++i) {
        if (cards[i].fixed) continue;
        auto& y = column[depth[i]];
        cards[i].x = spacing.inset+static_cast<float>(depth[i])*(spacing.width+spacing.columnGap);
        cards[i].y = y;
        y += cards[i].height+spacing.rowGap;
    }
}
} // namespace graphlayout

// Deslocamento, escala e desenho comuns aos quadros de cartões. As medidas são as do quadro a 100%.
struct GraphSheet {
    static constexpr float textSize = 15, cardWidth = 222, headerHeight = 44, rowHeight = 24;
    float panX = 0, panY = 0, zoom = 1; // Ponto do quadro no canto da área, e a escala.
    bool panning = false;

    float scale() const;
    ImVec2 screen(const Area& area, float x, float y) const;
    ImVec2 point(const Area& area, ImVec2 at) const; // O inverso de `screen`.
    void zoomTo(const Area& area, float value, ImVec2 anchor);
    // `size` é a parte livre da área, em pixels.
    void centerOn(ImVec2 size, float x, float y);
    void fit(ImVec2 size, ImVec2 low, ImVec2 high);
    void navigate(const Area& area); // Botão do meio e roda, na janela atual.
    // Fundo e pontos da parte `area` do quadro `whole`.
    void ground(ImDrawList& list, const Area& whole, const Area& area) const;
    void wire(ImDrawList& list, ImVec2 a, ImVec2 b, ImU32 tint) const;
    struct Shell { ImVec4 tone; ImU32 edge; bool hovered, selected, focused; };
    void shell(ImDrawList& list, ImVec2 a, ImVec2 b, const Shell& look) const;
};

// Peças de interface dos editores de grafo.
namespace graphui {
using Json = nlohmann::json;

template<class Key>
const Json& field(const Json& object, const Key& key) {
    static const Json absent;
    if (object.is_object()) {
        const auto it = object.find(key);
        if (it != object.end()) return *it;
    }
    return absent;
}
const std::string& text(const Json& value);
const std::string& text(const Json& object, const char* key);
void pushKey(std::string_view key); // Escopo de um ID de autoria.
void issue(const char* message);
std::string plural(std::size_t count, const char* none, const char* one, const char* many);
std::string freeName(const Json& used, const std::string& base);
void eraseAt(Json& array, std::size_t index);
bool region(const char* id, const Area& area, ImGuiWindowFlags flags); // Verdadeiro, termina com ImGui::End.
bool strip(const char* id, const Area& area);                          // O mesmo, para a faixa de ferramentas.
bool heading(const char* title, const char* action); // Faixa de um grupo com o botão que acrescenta um item a ele.
bool invite(const Area& area, const char* message, const char* action); // Área vazia: uma frase e a ação seguinte.
void explain(const char* reason);
bool listPopup(const char* id, float width);
bool steering();                    // A navegação por teclado está na janela atual, sem campo nem popup.
bool arrived(std::string_view key); // Ela acabou de chegar ao cartão `key`, cujo botão é "##no".
// Botão com a escolha atual, que abre a lista com busca feita por `fill`; nulo se nada foi escolhido agora.
bool pickButton(const std::string& label);
const search::Entry* pickList(search::Box& box, const char* hint);
template<class Fill>
const search::Entry* pick(search::Box& box, const std::string& label, const char* hint, Fill&& fill) {
    if (pickButton(label)) box.open(fill());
    return pickList(box,hint);
}
bool modes(bool animation); // Gameplay | Animação; verdadeiro quando o outro modo é pedido.
struct Tool { const char *label, *why, *hint; }; // Com `why`, apagada com o motivo.
// Ferramentas numa linha até `right`; as que não cabem vão para um menu. Índice da usada, ou -1.
int toolRow(std::span<const Tool> items, float right);
} // namespace graphui

// Quadro de blueprints e os vínculos deles com os objetos e as regras da casa aberta.
class GraphEditor : GraphSheet {
public:
    using Json = nlohmann::json;
    // O que o quadro pede ao editor, dono da seleção, do histórico e da cena.
    struct Reply {
        enum Kind { None, Select, Bind, Ready, Open, Show, Test, Arrange, Animation } kind = None;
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
    // Outro quadro ocupa a aba neste instante; `escaped`: ele já usou o Esc.
    void rest(bool escaped);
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
            bool hovered, focused;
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
    float spawnX = 0, spawnY = 0; // Onde nasce o próximo nó, em coordenadas do quadro.
    bool framing = false, centering = false, picking = false;
    bool holdingPin = false, cancelMove = false, escapeUsed = false;
    bool placed = false; // `object` tem lugar na cena; uma regra não tem.

    void dialogs(Json& d, const Area& center);
    void list(Json& d, const Json& types, const Json& entities, const Json& ready, std::string_view house,
              const std::string& chosen, Reply& reply);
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
    void spawnAt(const Area& area, const Area& hole, bool cursor);
};
} // namespace venn
