#pragma once

#include "problems.hpp"
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <nlohmann/json.hpp>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace venn {
struct Overlay;

// Autoria das ocorrências da pasta, em qualquer lugar. O rascunho fica aqui até ser salvo; o
// manifesto é validado e gravado pelo editor em Python. Os pontos dele são de mundo.
class OccurrencePanel {
public:
    using Json = nlohmann::json;
    struct Camera {
        glm::vec3 &eye, &forward;
        std::function<glm::vec3()> stand; // Olhos de quem está em pé sob a câmera.
        std::function<glm::vec3()> aim;   // Superfície no centro da vista.
    };
    struct Choice { std::string id, label, detail; };
    struct Place { std::string source; bool neighborhood; std::vector<std::string> houses; };
    // Chão da vista: onde o raio o encontra e a altura em um ponto XZ.
    struct Ground {
        std::function<std::optional<glm::vec3>(glm::vec3 ray)> hit;
        std::function<float(glm::vec2)> height;
    };
    struct Pin { std::string id, label; glm::vec3 point; }; // Ocorrência salva, na vista.

    // Projeto de um mundo só: toda ocorrência do arquivo aberto é daqui, em qualquer casa.
    void setWorld(bool on) { whole = on; }
    void contents(const Json& npcs, const Json& objects); // Moradores e objetos da cena aberta, por ID "casa/nome".
    std::vector<Pin> pins() const;    // As outras ocorrências, para marcá-las no mapa.
    bool linking() const { return link; }
    void toggleHouse(const std::string& house); // Vincula ou solta a casa; a primeira é a principal.
    std::vector<std::string> linkedHouses() const; // A principal primeiro.

    // Lugar aberto no editor: `spot` tem a forma de `local` no manifesto; `corner` é a origem da vista no mundo.
    void locate(Json spot, glm::dvec3 corner);
    // Guarda a resposta de uma operação. Devolve {"op":"open",…} se a ocorrência foi salva em outro lugar.
    Json receive(const Json& operation, const Json& reply);
    void expire() { stale = true; } // A cena mudou: consultar de novo antes de mostrar.
    void reset(); // Fecha a ocorrência sem gravar.
    // Uma vez por quadro: põe o que a lista pediu e devolve a consulta pendente, nula na maior parte deles.
    Json update(const Camera& camera, bool sceneDirty);

    std::vector<Choice> choices() const;
    std::vector<Place> places() const; // Arquivos da pasta da cena.
    Json choose(const std::string& id); // Abre; de outro lugar ou com rascunho pendente, devolve {"op":"open",…}.
    void create(const Camera& camera);  // Ocorrência nova no lugar aberto, com o início na câmera.
    bool begin(glm::vec3& eye, glm::vec3& forward) const; // Leva a câmera ao início; falso se não há ocorrência.

    Json selector(float width);         // Combo: todas, Nova, Preparar, Descartar.
    Json outline();                     // Itens na lista.
    Json inspector(Camera camera);      // Campos do item escolhido.
    const Json* playTask() const;
    bool playChanged() { return std::exchange(playNews,false); }
    std::string playTaskTitle() const;
    const Json& authorToken() const { return token; }
    std::string blocked(std::string_view operation, bool sceneDirty) const; // "play" ou "prepare": por que não se pode; vazio se pode.
    Json operate(const char* operation) const { return {{"op",operation},{"id",saved.at("id")}}; }
    std::string title() const;          // Identificador e título do rascunho; vazio se não há ocorrência.
    const std::string& name() const;
    bool canAim() const;                // O item escolhido tem um ponto na cena.
    void aim(const Camera& camera);     // Leva esse ponto para a superfície do centro da vista.
    Json createMenu(const Camera& camera); // Vestígio, vigília, depósito e quadro.
    // Criaturas: o indivíduo fica no manifesto; a espécie é lida para saber partes, sentidos e contramedidas.
    bool active() const { return !draft.is_null(); }
    void bring(const std::string& species, glm::vec3 point); // Indivíduo novo no ponto da vista.
    std::string unread() const; // Espécie citada que ainda não foi lida; vazio se não falta nenhuma.
    // Resposta de `open`, ou nula se ela não abriu.
    void learn(const std::string& species, const Json& reply) { kinds[species] = reply, news = true; }
    void outdate() { kinds.clear(); } // Uma espécie mudou no disco.
    // Verdadeiro se o mouse pegou um marcador, um canto da área ou está desenhando-a.
    bool viewport(const Overlay& overlay, glm::vec3& eye, const Ground& ground);
    bool cancelInteraction();
    bool interacting() const { return dragging || corner >= 0 || drawStart; }

    // Personagens da cena aberta, para o combo `jogador`; refaz a lista só se a tabela mudou.
    void players(const Json& table);
    // Regras da cena aberta, para as caixas de `regras`; `bindings` diz quais têm blueprint.
    void rules(const Json& table, const Json& bindings);
    Json check() const; // Verificação de conclusão do rascunho; nula se não há ocorrência aberta.
    std::string opened() const { return token.is_null() ? std::string{} : saved.at("id").get<std::string>(); } // Vazio se não há ou se é nova.
    const std::string& selection() const { return selected; }
    void select(std::string_view path); // Aceita o caminho de qualquer campo do item.
    void look(glm::vec3& eye, glm::vec3 forward) const; // Enquadra o item escolhido, se ele tem posição.
    std::vector<Problem> problems() const;
    std::vector<Task> tasks() const;

    bool dirty() const { return !draft.is_null() && draft != saved; }
    Json save() const;
    bool changed(); // Verdadeiro uma vez depois de `problems` ou `tasks` mudarem.
    bool exporting() const { return running("export"); }
    bool campaigning() const { return running("campaign"); }
    // Um jogo aberto em outra janela. Enquanto ainda se prepara, o editor precisa responder para ele abrir.
    bool playing() const { return campaigning() || (running("play") && playTask()->at("state") == "playing"); }
    // Histórico, guardado pelo editor junto com os passos da cena.
    bool renewed(); // Verdadeiro uma vez depois de o rascunho passar a ser de outra ocorrência.
    bool settle(Json& before, bool force); // Fecha a mudança em curso; `before` recebe o rascunho anterior a ela.
    void swap(Json& alternate);

private:
    struct Marker {
        std::string path; // Ponteiro JSON da posição no rascunho.
        std::string name;
        glm::vec3 position;
        float reach;
    };
    struct Rule { std::string id, name; bool automatic, bound; };
    Json listing, jobs;
    Json draft, saved, token; // saved e token nulos numa ocorrência ainda não gravada.
    Json checkpoint;          // Rascunho no último passo do histórico.
    Json spot;                // Lugar aberto no editor.
    glm::dvec3 origin{};
    std::vector<Problem> notes; // Do último salvamento ou da última verificação deste rascunho.
    std::string selected, wanted; // `wanted`: item pedido na lista, à espera da câmera.
    bool stale = true, dragging = false, reveal = false, other = false, checking = false, unsavedScene = false,
         news = false, playNews = false;
    bool whole = false, link = false, drawing = false;
    int corner = -1;                    // Canto da área em arraste: 0..3.
    std::optional<glm::vec2> drawStart; // Primeiro canto da área em desenho, no mundo.
    Json start;
    std::vector<std::string> people, things; // IDs dos moradores e dos objetos, "casa/nome".
    std::map<std::string,Json,std::less<>> kinds; // Espécies lidas; nula é a que não abriu.
    std::vector<std::pair<std::string,std::string>> cast; // Id e nome dos personagens da cena.
    Json castSeen;                                        // Tabela `players` de quando `cast` foi feita.
    std::vector<Rule> ruled; // Regras da cena.
    Json rulesSeen;          // Tabela `rules` de quando `ruled` foi feita.
    glm::vec3 anchor{};
    double nextCheck = 0;

    void open(const Json& manifest, const Json& disk, const Json& revision);
    void align(); // Identificador e revisão são do arquivo, não do rascunho.
    void drop();  // Esquece a seleção que o rascunho não tem mais.
    void discard();
    static std::vector<Problem> parse(const Json& rows);
    const Json* find(const Json& id) const;
    const Json* entry() const;
    bool here(const Json& local) const;
    bool housed() const; // O local tem uma casa, e com ela o quadro de luz e a picape.
    bool running(const char* kind) const;
    std::vector<Marker> markers() const;
    glm::vec3 position(const std::string& path) const; // Na vista.
    void place(const std::string& path, glm::vec3 point);
    void add(const std::string& kind, const Camera& camera);
    void row(const std::string& path, const char* icon, const std::string& label, const char* note = "", float indent = 0);
    void missing(const char* kind, const char* label, float indent = 0);
    void point(const std::string& path, Camera& camera);
    Json local();
    void area(Camera& camera);
    void areaViewport(const Overlay& overlay, const Ground& ground, bool& taken);
    void contract();
    void player();
    void citations();
    void opening(Camera& camera);
    void deposit(Camera& camera);
    void trace(size_t index, Camera& camera);
    void creature(size_t index, Camera& camera);
};
} // namespace venn
