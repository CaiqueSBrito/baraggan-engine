#pragma once

#include "creature_view.hpp"
#include "problems.hpp"
#include "../ui/workspace.hpp"
#include <nlohmann/json.hpp>
#include <array>
#include <cfloat>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace venn {
class Audio;
class CoherenceProof;
// Criador de espécies em sete etapas. O rascunho fica aqui até ser salvo; opções, bloqueios e avisos
// vêm da análise feita em Python, e o painel não repete nenhuma dessas regras.
class CreaturePanel {
public:
    using Json = nlohmann::json;
    enum class Kind { Part, Stage, Form, Mutation, Skill, Counter };

    CreaturePanel();
    ~CreaturePanel();

    // Guarda a resposta de uma operação do comando `species`.
    void receive(const Json& operation, const Json& reply);
    void refuse(const Json& operation); // Operação recusada: não insiste até algo mudar.
    // Consulta pendente, nula na maior parte dos quadros. A do modelo só sai com a aba aberta.
    Json update(bool open);
    // Desenha o espaço. O pedido traz `op`: open, new, publish, pick (escolher arquivo para `alvo`), ou é nulo.
    Json draw(const Workspace& workspace);
    void propose() { naming = true; } // Abre a janela que pede o nome da espécie nova.
    bool cancelInteraction();         // Sai do modo de marcar parte ou para o avanço da sala de teste.
    void reset();                     // Fecha a espécie sem gravar.
    void hush();                      // Solta o som da sala de teste; ele volta com a sala na tela.

    const Json& listing() const { return shelf; } // Resposta de `list`; nula antes dela.
    // Título do painel dos campos: a etapa aberta.
    std::string heading() const { return draft.is_null() ? "Ficha da espécie" : "Etapa 0"+std::to_string(step)+" / 07"; }
    std::string opened() const { return draft.is_null() ? std::string{} : draft.at("id").get<std::string>(); }
    const std::string& selection() const { return item; }
    int currentStep() const { return step; }
    void select(std::string_view path); // Vai à etapa e ao item de um campo.
    std::string describe(std::string_view path) const; // Etapa e item de um campo, para a lista de Problemas.

    std::vector<Problem> problems() const;
    bool changed(); // Verdadeiro uma vez depois de `problems` mudar.
    bool dirty() const { return !draft.is_null() && draft != saved; }
    Json save() const;
    Json publication() const; // Publica o que está salvo.
    Json import(const std::string& target, const std::string& file) const;
    // Histórico, guardado pelo editor junto com os passos da cena.
    bool renewed(); // Verdadeiro uma vez depois de o rascunho passar a ser de outra espécie.
    bool settle(Json& before, bool force); // Fecha a mudança em curso; `before` recebe o rascunho anterior a ela.
    void swap(Json& alternate);

private:
    struct Note {
        std::string path, text, fix;
        int step;
        bool blocks;
        std::string whole() const { return fix.empty() ? text : text+' '+fix; }
    };
    struct Step { std::string name, state; };
    struct Group; // Lista de uma etapa.
    // Modelo pronto ou pedido para a vista.
    struct Shape {
        std::string resource, animations, clip;
        bool upright = false;
        double scale = 1;
        bool operator==(const Shape&) const = default;
    };
    enum class Filter { None, Part, Free, Sense, Lethal, Loose, Dependent, Harm };

    static const Group groups[];
    static const Json blank;

    Json shelf;
    Json draft, saved, token; // saved e token nulos numa espécie ainda não gravada.
    Json checkpoint;          // Rascunho no último passo do histórico.
    Json options;             // Caminho do campo → opções.
    std::vector<Note> notes;
    std::vector<std::string> review;
    std::map<std::string,std::string,std::less<>> locks;
    std::array<Step,7> steps;
    std::string digest; // Do conteúdo analisado por último.
    bool stale = true, unchecked = false, other = false, news = false;

    int step = 1;
    std::string item;                    // Caminho do item aberto no inspetor.
    std::array<std::string,7> remembered; // Último item de cada etapa.
    bool naming = false, reveal = false;
    std::string name;     // Nome digitado da espécie nova.
    std::string typing, typed, refusal; // Identificador em edição: caminho, texto e motivo da recusa.

    CreatureView view;
    Shape shape, failed;  // Mostrado na vista e o que não pôde ser lido.
    bool shaped = false, blocked = false;
    std::string clip;     // Clipe que a vista deve tocar; vazio é a pose de repouso.
    bool marking = false, modelView = false;
    int touched = -1;     // Parte clicada na vista.
    std::string said;     // Resposta do último clique ao marcar.
    Filter filter = Filter::None;
    std::string filterValue;
    std::vector<CreatureView::Tone> tones;
    std::vector<int> owner; // Parte dona de cada intervalo do modelo; -1 se está livre.

    // Sala de teste.
    std::unique_ptr<CreatureLab> lab;
    std::unique_ptr<Audio> audio; // De `lab`: nasce com o teste correndo e não dura mais que a sala na tela.
    LabView arena;
    std::vector<std::optional<LabView::Wear>> worn;
    Json released;          // Ficha com que o exemplar na sala nasceu.
    std::string unable;     // Campo e motivo que impedem simular a ficha.
    bool outdated = false;  // A ficha mudou depois de `released`.
    std::unique_ptr<CoherenceProof> proof; // Em andamento.
    Json proven;            // Ficha da última prova.
    std::string provenDigest, proofNews;
    std::map<std::string,std::string,std::less<>> findings; // Sentido → explicação da última prova.

    void open(const Json& species, const Json& disk, const Json& revision, const Json& analysis);
    void analyse(const Json& analysis);
    void discard();
    void drop(); // Esquece o item que o rascunho não tem mais.
    void go(int number);
    void choose(std::string path);
    Shape wanted() const;

    // Leitura da análise.
    const Json& choices(const std::string& path) const;
    std::string label(const std::string& path, const Json& value) const; // Rótulo da opção escolhida.
    using Lock = std::pair<const std::string,std::string>; // Caminho travado e motivo.
    const Lock* lock(std::string_view path) const;         // O que trava o campo; nulo se está livre.
    bool marked(std::string_view path) const; // Precisa de revisão ou bloqueia a publicação.
    bool noted(std::string_view path) const;  // Tem qualquer aviso nele ou dentro dele.
    void remarks(const std::string& path) const; // Texto do que há a corrigir no campo.

    // Campos. `path` é o caminho do objeto que contém `key`.
    void begin(const std::string& path, const char* title); // Rótulo, marca e bloqueio.
    void end(const std::string& path, const char* help = nullptr);
    void text(Json& row, const std::string& path, const char* key, const char* title, const char* hint = "");
    void paragraph(Json& row, const std::string& path, const char* key, const char* title);
    void number(Json& row, const std::string& path, const char* key, const char* title, const char* format, float speed,
                const char* help = nullptr, float high = FLT_MAX);
    void whole(Json& row, const std::string& path, const char* key, const char* title);
    void toggle(Json& row, const std::string& path, const char* key, const char* title, const char* help = nullptr);
    // `none` é o valor de campo vazio; nulo quando o campo sempre tem valor.
    void combo(Json& row, const std::string& path, const char* key, const char* title, const char* empty = "Escolher",
               const Json* none = &blank);
    void picker(Json& value, const std::string& path, const char* empty, const Json* none, float width = -FLT_MIN);
    void many(Json& row, const std::string& path, const char* key, const char* title, const char* empty = "Nenhuma");
    void identifier(Json& row, const std::string& path, Kind kind);
    void gate(const std::string& path) const; // Diz por que uma seção inteira está travada.

    // Itens das listas.
    std::string title(const Group& group, const Json& row, std::size_t index) const;
    const Group* groupOf(std::string_view path) const; // Lista a que o item pertence.
    void add(const Group& group);
    std::string freshId(const std::string& stem, Kind kind) const;
    bool taken(const std::string& id, Kind kind, const Json* except) const;
    void rename(Kind kind, const std::string& from, const std::string& to); // Leva junto quem cita o item.

    Json outline(const Area& area);
    void stepList();
    void groupList(const Group& group);
    void dialogs(Json& action);
    Json inspector(const Area& area);
    void footer();
    void base();
    void body(Json& action);
    void timing(Json& row, const std::string& path, const char* key, const char* title);
    void part(Json& row, const std::string& path);
    void stage(Json& row, const std::string& path);
    void form(Json& row, const std::string& path);
    void mutation(Json& row, const std::string& path);
    void movement(Json& action);
    void mind();
    void sense(Json& row, const std::string& path);
    void behaviour(Json& row, const std::string& path);
    void skill(Json& row, const std::string& path);
    void world();
    void counter(Json& row, const std::string& path);
    void test(Json& action);
    void release();       // Solta um exemplar da ficha atual ou guarda em `unable` por que não dá.
    void compare();       // Depois de a ficha mudar: o que está na sala ou em prova pode ter vencido.
    void prove();
    void concludeProof(); // Leva o resultado para a ficha.
    void obstacle();      // Mostra `unable` e o caminho até o campo.
    void labNow();
    void labBody();
    void labProvoke();
    void labSenses();
    void labTimeline();
    void labProof();
    void labTools(const Area& area);
    void labCenter(const Area& area);
    void labTransport(float width);
    float labTransportHeight(float width) const;
    void resource(Json& row, const std::string& path, const char* key, const char* title, const char* target, Json& action);
    std::string loss(const Json& row, std::size_t index) const; // O que muda quando a parte se perde.

    // Centro.
    void toolbar(const Area& area);
    void partFilter();
    void senseFilter();
    void harmFilter();
    void filterItem(const char* title, Filter kind, const std::string& value = {});
    void center(const Area& area, Json& action);
    void model(const Area& area);
    void sequence(const Area& area);
    void highlight(std::vector<CreatureView::Label>& labels);
    int ownerOf(const CreatureView::Range& range, const Json& parts) const;
    void touch(int range, bool twice);
    void mark(int range);
    bool staged() const; // O centro mostra a sequência de estágios.
};
} // namespace venn
