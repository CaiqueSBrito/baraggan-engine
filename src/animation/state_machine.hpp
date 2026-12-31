// Máquina de estados de animação: definição compilada e compartilhada, estado lógico por entidade.
// Não depende do desenho nem de Actors: o estado continua a avançar com o corpo fora de vista.
#pragma once

#include <nlohmann/json_fwd.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace venn::animation {

enum class ParameterType : uint8_t { Bool, Int, Float, Trigger };
enum class Comparison : uint8_t { Set, Equal, NotEqual, Less, LessEqual, Greater, GreaterEqual }; // Set: gatilho.
enum class Curve : uint8_t { Linear, Smooth };
enum class LayerMode : uint8_t { Override, Additive };
// Regiões do corpo, da mais larga à mais específica: a posterior sobrepõe a anterior. Nenhuma alcança o quadril nem as
// pernas, e o apoio continua o da pose de baixo.
enum class Region : uint8_t { Torso, Head, Arms, LeftArm, RightArm, Hands, LeftHand, RightHand };
inline constexpr size_t RegionCount = 8;
enum class Adjustment : uint8_t { Pain, Joy, Fear, Anger, Brow, Breath, Count };
inline constexpr size_t AdjustmentCount = size_t(Adjustment::Count);
struct AdjustmentChannel { const char* id; float limit; };
inline constexpr std::array<AdjustmentChannel, AdjustmentCount> AdjustmentChannels{{
    {"dor", 1.f}, {"alegria", 1.f}, {"medo", 1.f}, {"raiva", 1.f}, {"sobrancelha", 1.f}, {"respiracao", 1.5f}
}};

struct Parameter { std::string id; ParameterType type{}; float value{}; };
// Instante de um clipe no tempo de reprodução, já com recorte, velocidade e inversão. A identidade é o ID.
struct Marker { std::string id; float time{}; };
// Ponto de uma árvore de mistura: o clipe nesta velocidade e, em 2D, nesta direção local (graus, [0, 360)).
struct Sample {
    std::string clip;
    float speed{}, direction{}, duration{};
    uint16_t index{}; // Posição na lista autorada.
};
// `clip` vazio e sem amostras: locomoção automática.
struct State {
    std::string id, clip;
    float duration{};
    bool loop{};
    // Árvore de mistura: o repouso (speed 0) primeiro, depois os outros por (direção, velocidade).
    std::vector<Sample> samples;
    uint16_t speed{}, direction{}; // Parâmetros que a árvore lê; `direction` só em 2D.
    bool planar{};                 // 2D.
    std::vector<Marker> markers;   // Só em estado de clipe; por tempo e ID.
    [[nodiscard]] bool tree() const { return !samples.empty(); }
};
struct Condition { uint16_t parameter{}; Comparison comparison{}; float value{}; };
struct Transition {
    uint16_t from{}, to{};
    int priority{};
    float duration{}; // s de mistura.
    Curve curve{};
    bool waitEnd{}, interruptible{true};
    bool sync{}; // O destino começa na fase da origem e os dois andam num ciclo só durante a mistura.
    std::vector<Condition> when;
};
// Camada autoral de clipe, composta sobre a pose do estado.
struct BoneLayer {
    std::string id, clip, reference; // `reference`: a pose de comparação da aditiva.
    LayerMode mode{};
    float weight{1.f}, fade{.25f}; // `fade`: s para o peso ir de 0 a 1.
    float duration{}, referenceSeconds{};
    bool loop{};
    std::optional<uint16_t> parameter; // Multiplica o peso, limitado a [0, 1].
    std::array<float, RegionCount> mask{}; // Peso por Region; negativo: a região não foi citada.
    std::vector<Marker> markers;
    std::optional<std::array<float, AdjustmentCount>> adjustments;
};
// Uma camada autoral neste instante: o peso corrente e o relógio do clipe, que recomeça quando ela reacende.
struct BoneLayerState {
    const BoneLayer* spec{};
    float weight{}, seconds{};
};
struct Definition {
    std::string id;
    std::vector<Parameter> parameters;
    std::vector<State> states;
    std::vector<Transition> transitions; // Por origem; nela, maior prioridade, grafo de fora e ordem de autoria.
    uint16_t entry{};
    std::vector<BoneLayer> boneLayers; // Na ordem de composição.
};

// Valida e compila o controlador `id` de `controllers` ({id: grafo}), expandindo os subgrafos em estados
// `fora/dentro`. `clips` é {id: {duration, loop}}. Lança std::runtime_error, com o motivo em português.
std::shared_ptr<const Definition> compile(const nlohmann::json& controllers, const nlohmann::json& clips,
                                          std::string_view id);

// Uma fonte da pose. `clip` vazio: locomoção automática; o texto dura enquanto a definição durar.
// `blend` falso abre uma camada, e `alpha` é o peso dela sobre as anteriores (o da primeira é 1); verdadeiro, a fonte
// entra com `alpha` na pose da camada aberta. `phase` >= 0 só na fonte que abre a camada de uma árvore de mistura.
struct Source {
    std::string_view clip;
    float seconds{};
    float alpha{};
    bool blend{};
    float phase{-1.f};
    uint16_t sample{}; // Posição autorada da amostra da árvore.
    float advance{}; // Avanço ainda não enrolado, em segundos de reprodução.
    float poseSeconds{-1.f}; // Negativo: usa seconds.
    std::optional<uint16_t> speedParameter; // Índice da velocidade da árvore na definição, para autoridade da raiz.
};

// Dobra as camadas da mais antiga à mais nova: pose = mix(pose, camada, alpha). A camada de uma árvore vira uma pose
// só antes de entrar. `sources` não pode ser vazio.
template <class Read, class Mix>
auto fold(std::span<const Source> sources, Read&& read, Mix&& mix) {
    size_t next = 0;
    const auto layer = [&] {
        auto pose = read(sources[next]);
        for (++next; next < sources.size() && sources[next].blend; ++next)
            pose = mix(pose, read(sources[next]), sources[next].alpha);
        return pose;
    };
    auto pose = layer();
    while (next < sources.size()) {
        const float alpha = sources[next].alpha;
        pose = mix(pose, layer(), alpha);
    }
    return pose;
}

// Um fato do relógio lógico de um estado de clipe ou de uma camada autoral: não depende da pose, do peso visível nem
// de quem está em cena. Sai uma vez por execução e, no marcador, uma vez por ciclo. Árvores, o automático e a pose que
// sai em fade não entregam nada.
enum class EventKind : uint8_t { Marker, End, Interrupted };
struct Event {
    EventKind kind{};
    bool layer{};                     // De camada autoral; senão, de estado.
    std::string source, clip, marker; // IDs do estado ou camada, do clipe e do marcador (vazio fora de Marker).
    uint32_t execution{}, cycle{};
};
[[nodiscard]] nlohmann::json describe(const Event&);
// Forgotten: nem em curso nem a última execução terminada daquele estado ou camada.
enum class Outcome : uint8_t { Running, Ended, Interrupted, Forgotten };

class Instance {
public:
    // `executions` e `pending`: o que segue quando a entidade troca de controlador.
    explicit Instance(std::shared_ptr<const Definition>, uint32_t executions = 0, std::vector<Event> pending = {});
    // Falso: parâmetro inexistente, gatilho, ou valor que o tipo não aceita.
    bool set(std::string_view parameter, float value);
    bool fire(std::string_view trigger); // Fica pendente até uma transição usá-lo.
    // Pede um estado pelo ID compilado, sem condições, com a mistura informada (0: corte). Vale no próximo step que
    // permita interrupção, no lugar da transição do grafo; o último pedido vence. Pedir o estado corrente de clipe o
    // executa de novo; o corrente automático ou árvore segue como está. Falso, sem mudar nada: estado ou mistura
    // inválidos.
    bool request(std::string_view state, float duration = 0.f, Curve curve = Curve::Smooth);
    // Comandos explícitos da partida entre passos: tocam um estado-clipe ou interrompem exatamente a sua execução
    // para retornar a um estado sem clipe. A mistura parte da pose corrente; recusa sem tocar pedido, pose ou relógio.
    [[nodiscard]] uint32_t play(std::string_view state, float duration);
    bool stop(uint32_t execution, std::string_view destination, float duration);
    // Troca o peso que a camada procura (autorado vezes parâmetro) por este, em [0, 1], até receber nulo. A rampa é a
    // autoral. Falso, sem mudar nada: camada inexistente ou peso fora da faixa.
    bool setWeight(std::string_view layer, std::optional<float> weight);
    [[nodiscard]] std::optional<float> value(std::string_view parameter) const; // Gatilho: 1 pendente, 0 não.
    // Avança os relógios e toma no máximo uma transição. O que o relógio alcança sai antes de o pedido novo valer.
    void step(float dt);
    [[nodiscard]] std::string_view state() const { return definition_->states[layers_.back().state].id; }
    // A pose corrente; vale até o próximo step.
    [[nodiscard]] std::span<const Source> sources() const { return sources_; }
    // Intervalos do próximo passo; vale até a próxima consulta de motionSources.
    [[nodiscard]] std::span<const Source> motionSources(float dt);
    void realizeRoot(float fraction) { if (rootOffer_ == execution()) rootFraction_ = fraction; }
    // Todas as camadas autorais, na ordem autorada, mesmo apagadas.
    [[nodiscard]] std::span<const BoneLayerState> boneLayers() const { return bones_; }
    [[nodiscard]] const std::shared_ptr<const Definition>& definition() const { return definition_; }
    // A execução do estado corrente: cada entrada num estado abre outra. As camadas usam a mesma numeração.
    [[nodiscard]] uint32_t execution() const { return run_.execution; }
    [[nodiscard]] Outcome outcome(uint32_t execution) const;
    // Retira os fatos pendentes, na ordem em que aconteceram. Retirar é consumir: aplique antes do próximo save.
    [[nodiscard]] std::vector<Event> take();
#ifdef VIGILIA_DEVELOPMENT
    // Consulta de diagnóstico, não é save.
    [[nodiscard]] nlohmann::json inspect() const;
#endif
    // Progresso, misturas, marcadores consumidos, pedidos, pesos trocados e fatos pendentes.
    [[nodiscard]] nlohmann::json save() const;
    // Lança std::invalid_argument se o salvo não cabe na definição.
    static Instance restore(std::shared_ptr<const Definition>, const nlohmann::json& saved);

private:
    friend class Controllers;
    // Uma interrupção empilha sobre a mistura em curso: a pose corrente fica guardada como expressão exata.
    // Só sai o que uma camada completa já cobre por inteiro.
    struct Layer {
        uint16_t state{};
        float time{}, elapsed{}, duration{}; // `time`: s do clipe, ou do repouso da árvore.
        Curve curve{};
        bool interruptible{true};
        bool synced{}; // Anda no mesmo ciclo da camada de baixo.
        float phase{}; // Passada da árvore, em [0, 1).
        float rootTime{-1.f}, rootPhase{-1.f};
    };
    // A execução em curso do estado corrente ou de uma camada pedida. `execution` 0: camada sem pedido.
    struct Run {
        uint32_t execution{}, cycle{};
        bool closed{};             // Terminou ou foi interrompida: nada mais sai.
        std::vector<uint8_t> done; // Por marcador: já consumido neste ciclo.
    };
    struct Finished { uint32_t execution{}; bool completed{}; };
    // De quem é uma execução. `slot` em finished_: os estados e depois as camadas.
    struct Action {
        const std::string& source;
        const std::string& clip;
        const std::vector<Marker>& markers;
        size_t slot;
    };
    [[nodiscard]] std::optional<size_t> find(std::string_view parameter) const;
    [[nodiscard]] float period(const Layer&) const; // s de um ciclo da camada; 0 sem ciclo.
    template<class Visit> void timing(float dt, Visit&& visit) const;
    void compose(std::vector<Source>& out, const Layer&, float alpha, float seconds, float phase) const;
    bool advance(float dt, float fraction); // Se o clipe do estado corrente chegou ao fim neste passo.
    void choose(bool ended);
    void enter(const Transition&); // A única entrada num estado: encerra a execução corrente e empilha a mistura.
    void stepBone(size_t layer, float dt);
    void refresh();
    [[nodiscard]] float target(size_t layer) const; // O peso que a camada procura.
    [[nodiscard]] Action action(uint16_t state) const;
    [[nodiscard]] Action boneAction(size_t layer) const;
    void begin(Run&, const Action&, float from); // O que está antes de `from` conta como consumido.
    void reach(Run&, const Action&, float seconds);
    void deliver(Run&, const Action&, uint32_t turns, float seconds); // Fecha os ciclos que o relógio deu.
    void close(Run&, const Action&, bool completed);
    void emit(EventKind, const Action&, const Run&, std::string_view marker);
    void interrupt(); // Encerra tudo o que está em curso.

    std::shared_ptr<const Definition> definition_;
    std::vector<float> values_;
    std::vector<Layer> layers_;
    std::vector<Source> sources_;
    std::vector<Source> motionSources_;
    std::vector<BoneLayerState> bones_;
    Run run_;                   // Do estado corrente.
    std::vector<Run> boneRuns_; // Paralelas a bones_.
    std::vector<std::optional<float>> weights_; // Paralelas a bones_: o peso trocado.
    std::optional<Transition> request_;         // Estado pedido e ainda não tomado.
    std::vector<Finished> finished_;
    uint32_t executions_{};
    float rootFraction_{1.f};
    std::uint32_t rootOffer_{};
    std::vector<Event> events_;
    std::vector<Event> recentEvents_;
    size_t nextRecentEvent_{};
    size_t stale_{}; // Fatos que já estavam pendentes ao fim do último Controllers::step.
};

// O documento de animação de um jogo: os controladores compilados e quem usa cada um.
struct Catalog {
    using Table = std::map<std::string, std::shared_ptr<const Definition>, std::less<>>;
    Table controllers, models, instances; // Instância com controlador nulo: desligada.
    // O do objeto vence o do modelo. Nulo: sem controlador.
    [[nodiscard]] std::shared_ptr<const Definition> of(std::string_view object, std::string_view model) const;
};
// `document`: {format: 1, clips, controllers, models?, instances?}; os demais campos são de quem os lê.
// Lança std::runtime_error, com o motivo em português.
Catalog load(const nlohmann::json& document);

// Dono do estado das entidades de uma partida, por ID. O avanço não depende de quem está em cena.
class Controllers {
public:
    // Recomeça na entrada. Sobre quem já tinha controlador, interrompe o que estava em curso.
    Instance& bind(std::string entity, std::shared_ptr<const Definition>);
    void unbind(std::string_view entity); // Descarta também os fatos não retirados.
    template <class Removed> void prune(Removed&& removed) {
        std::erase_if(instances_, [&](const auto& entry) { return removed(entry.first); });
    }
    [[nodiscard]] Instance* find(std::string_view entity) {
        const auto at = instances_.find(entity);
        return at == instances_.end() ? nullptr : &at->second;
    }
    [[nodiscard]] const Instance* find(std::string_view entity) const {
        const auto at = instances_.find(entity);
        return at == instances_.end() ? nullptr : &at->second;
    }
    // Descarta o que ficou sem retirar desde o step anterior: sem quem retire, nada acumula.
    void step(float dt);
    // Retira os fatos de todas, por entidade e ordem de geração. Chamar depois de cada step, fora do avanço.
    [[nodiscard]] std::vector<std::pair<std::string, Event>> take();
    [[nodiscard]] nlohmann::json save() const; // Nulo: nenhuma entidade.
    // Tudo ou nada: cada entidade salva volta como estava e as demais recomeçam; nulo (save sem animação): todas
    // recomeçam. Lança std::invalid_argument sem mudar nada.
    void restore(const nlohmann::json& saved, const Catalog&);

private:
    std::map<std::string, Instance, std::less<>> instances_;
};

} // namespace venn::animation
