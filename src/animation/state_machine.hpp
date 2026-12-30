// Máquina de estados de animação: definição compilada e compartilhada, estado lógico por entidade.
// Não depende do desenho nem de Actors: o estado continua a avançar com o corpo fora de vista.
#pragma once

#include <nlohmann/json_fwd.hpp>

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace venn::animation {

enum class ParameterType : uint8_t { Bool, Int, Float, Trigger };
enum class Comparison : uint8_t { Set, Equal, NotEqual, Less, LessEqual, Greater, GreaterEqual }; // Set: gatilho.
enum class Curve : uint8_t { Linear, Smooth };

struct Parameter { std::string id; ParameterType type{}; float value{}; };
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
struct Definition {
    std::string id;
    std::vector<Parameter> parameters;
    std::vector<State> states;
    std::vector<Transition> transitions; // Por origem; nela, maior prioridade, grafo de fora e ordem de autoria.
    uint16_t entry{};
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

class Instance {
public:
    explicit Instance(std::shared_ptr<const Definition>);
    // Falso: parâmetro inexistente, gatilho, ou valor que o tipo não aceita.
    bool set(std::string_view parameter, float value);
    bool fire(std::string_view trigger); // Fica pendente até uma transição usá-lo.
    [[nodiscard]] std::optional<float> value(std::string_view parameter) const; // Gatilho: 1 pendente, 0 não.
    void step(float dt); // Avança os relógios e toma no máximo uma transição.
    [[nodiscard]] std::string_view state() const { return definition_->states[layers_.back().state].id; }
    // A pose corrente; vale até o próximo step.
    [[nodiscard]] std::span<const Source> sources() const { return sources_; }
    [[nodiscard]] const std::shared_ptr<const Definition>& definition() const { return definition_; }

private:
    // Uma interrupção empilha sobre a mistura em curso: a pose corrente fica guardada como expressão exata.
    // Só sai o que uma camada completa já cobre por inteiro.
    struct Layer {
        uint16_t state{};
        float time{}, elapsed{}, duration{}; // `time`: s do clipe, ou do repouso da árvore.
        Curve curve{};
        bool interruptible{true};
        bool synced{}; // Anda no mesmo ciclo da camada de baixo.
        float phase{}; // Passada da árvore, em [0, 1).
    };
    [[nodiscard]] std::optional<size_t> find(std::string_view parameter) const;
    [[nodiscard]] float period(const Layer&) const; // s de um ciclo da camada; 0 sem ciclo.
    bool advance(float dt); // Se o clipe do estado corrente chegou ao fim neste passo.
    void choose(bool ended);
    void refresh();

    std::shared_ptr<const Definition> definition_;
    std::vector<float> values_;
    std::vector<Layer> layers_;
    std::vector<Source> sources_;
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
    Instance& bind(std::string entity, std::shared_ptr<const Definition>); // Recomeça na entrada.
    void unbind(std::string_view entity);
    [[nodiscard]] Instance* find(std::string_view entity) {
        const auto at = instances_.find(entity);
        return at == instances_.end() ? nullptr : &at->second;
    }
    void step(float dt);

private:
    std::map<std::string, Instance, std::less<>> instances_;
};

} // namespace venn::animation
