#pragma once

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace venn {
namespace blueprint_detail {
using Action = void (*)(std::uint8_t&);

inline void turnOn(std::uint8_t& state) { state = 1; }
inline void turnOff(std::uint8_t& state) { state = 0; }
inline void toggle(std::uint8_t& state) { state ^= 1; }
// Marca a ação que aciona o blueprint de outro objeto; a compilação a troca pelas ações dele.
inline void connect(std::uint8_t&) {}

// Evento disparado por `connect`, e não pelo jogador.
inline constexpr std::string_view received = "objeto.ligado";

struct NodeType {
    std::string_view name, target, kind;
    Action action;
};

inline constexpr NodeType types[] = {
#define VENN_BLUEPRINT_NODE(name, title, group, kind, target, action, pins) {name, target, #kind, action},
#include "blueprint.inc"
#undef VENN_BLUEPRINT_NODE
};

struct RouteStep {
    const std::string* parameter;
    Action action;
};

// Ações de um grafo, separadas pela origem do disparo.
struct Route {
    std::vector<RouteStep> player, connection;
    bool playable = false, connectable = false;
};

inline Route route(const nlohmann::json& graph) {
    const auto& nodes = graph.at("nodes");
    const auto& parameters = graph.at("parameters");
    struct Node { RouteStep step; bool connection; };
    std::unordered_map<std::string_view, Node> indexed;
    indexed.reserve(nodes.size());
    std::string_view eventTarget;
    Route result;
    for (const auto& node : nodes) {
        const auto& name = node.at("type").get_ref<const std::string&>();
        const auto* type = std::ranges::find(types, std::string_view{name}, &NodeType::name);
        if (type == std::end(types))
            throw std::invalid_argument("Tipo de nó desconhecido: " + name);
        const std::string* parameter = nullptr;
        const bool connection = type->name == received;
        if (type->kind == "action") {
            parameter = &node.at("parameter").get_ref<const std::string&>();
            if (parameters.at(*parameter).get_ref<const std::string&>() != type->target)
                throw std::invalid_argument("Tipo incompatível no parâmetro: " + *parameter);
        } else if (type->kind == "event" && !type->target.empty()) {
            if (!eventTarget.empty() && eventTarget != type->target)
                throw std::invalid_argument("Grafo vinculado tem eventos de entidades diferentes");
            eventTarget = type->target;
            (connection ? result.connectable : result.playable) = true;
        } else {
            throw std::invalid_argument("Nó sem execução nesta versão: " + name);
        }
        const auto& id = node.at("id").get_ref<const std::string&>();
        if (!indexed.try_emplace(id, Node{{parameter, type->action}, connection}).second)
            throw std::invalid_argument("ID de nó duplicado: " + id);
    }
    if (eventTarget.empty())
        throw std::invalid_argument("Grafo vinculado sem evento");
    // A ordem persistida das arestas determina a ordem das ações do mesmo disparo.
    for (const auto& edge : graph.at("edges")) {
        const auto& source = indexed.at(edge.at(0).get_ref<const std::string&>());
        const auto& destination = indexed.at(edge.at(1).get_ref<const std::string&>());
        if (source.step.action || !destination.step.action)
            throw std::invalid_argument("A aresta deve ligar um evento a uma ação");
        (source.connection ? result.connection : result.player).push_back(destination.step);
    }
    return result;
}
} // namespace blueprint_detail

struct Circuit {
    // O jogador só aciona objetos cujo grafo tem um evento dele; os demais só recebem ligação.
    static bool playable(const nlohmann::json& d, const std::string& id) {
        const auto& bindings = d.at("bindings");
        const auto binding = bindings.find(id);
        return binding != bindings.end() &&
               blueprint_detail::route(d.at("graphs").at(binding->at("graph").get_ref<const std::string&>())).playable;
    }

    void compile(const nlohmann::json& d, const std::vector<std::string>& triggers,
                 const std::vector<std::string>& lights) {
        using namespace blueprint_detail;
        const auto& bindings = d.at("bindings");
        const auto& graphs = d.at("graphs");
        std::unordered_map<std::string_view, std::size_t> lightIndex;
        lightIndex.reserve(lights.size());
        for (std::size_t i = 0; i < lights.size(); ++i)
            lightIndex.try_emplace(lights[i], i);
        std::unordered_map<const nlohmann::json*, Route> routes;
        std::vector<Step> nextSteps;
        std::vector<std::size_t> nextEnds;
        nextEnds.reserve(triggers.size());
        std::vector<std::string_view> path;
        // Uma ligação é resolvida aqui: o jogo só percorre a lista final de luzes.
        const auto expand = [&](const auto& self, const std::string& id, bool connection) -> void {
            if (std::ranges::find(path, std::string_view{id}) != path.end())
                throw std::invalid_argument("Ligação circular entre blueprints: " + id);
            const auto binding = bindings.find(id);
            if (binding == bindings.end())
                throw std::invalid_argument("Objeto ligado sem blueprint: " + id);
            const auto& graph = graphs.at(binding->at("graph").get_ref<const std::string&>());
            auto [found, added] = routes.try_emplace(&graph);
            if (added) found->second = route(graph);
            if (connection && !found->second.connectable)
                throw std::invalid_argument("O blueprint do objeto não recebe ligação: " + id);
            path.push_back(id);
            // Cópia: a recursão pode realocar a tabela de rotas.
            const auto actions = connection ? found->second.connection : found->second.player;
            const auto& refs = binding->at("refs");
            for (const auto& step : actions) {
                const auto& target = refs.at(*step.parameter).get_ref<const std::string&>();
                if (step.action == connect) {
                    self(self, target, true);
                    continue;
                }
                const auto light = lightIndex.find(target);
                if (light == lightIndex.end())
                    throw std::invalid_argument("Luz de blueprint ausente: " + target);
                nextSteps.push_back({light->second, step.action});
            }
            path.pop_back();
        };
        for (const auto& trigger : triggers) {
            expand(expand, trigger, false);
            nextEnds.push_back(nextSteps.size());
        }
        steps = std::move(nextSteps);
        ends = std::move(nextEnds);
    }

    // Luzes que algum gatilho alcança, direto ou por ligação.
    std::uint32_t lights() const {
        std::uint32_t mask = 0;
        for (const auto& step : steps) mask |= 1u << step.light;
        return mask;
    }

    void fire(std::size_t trigger, std::span<std::uint8_t> states) const {
        if (trigger >= ends.size())
            return;
        const auto end = ends[trigger];
        for (auto i = trigger ? ends[trigger - 1] : 0; i < end; ++i) {
            const auto& step = steps[i];
            if (step.light < states.size())
                step.action(states[step.light]);
        }
    }

private:
    struct Step {
        std::size_t light;
        blueprint_detail::Action action;
    };
    std::vector<Step> steps;
    std::vector<std::size_t> ends;
};

// Tipos de valor e de pino do catálogo; o runtime de formato 2 resolve `variavel` pelo tipo declarado.
enum class PinType : std::uint8_t { Exec, Number, Bool, Text, Variable, Light, Asset };

enum class LightAction : std::uint8_t { Off, On, Toggle };

// Ações do jogo chamadas pela máquina; o chamador decide como aplicar luz e ligação.
struct Host {
    virtual void light(std::uint32_t light, LightAction action) = 0;
    virtual void connect(std::uint32_t target) = 0;
    virtual ~Host() = default;
};

// Máquina de blueprints no formato 2: uma instância por vínculo, estado salvo por objeto.
class Machine {
public:
    static constexpr std::uint32_t kMaxSteps = 4096;
    static constexpr std::uint32_t kNoInstance = ~std::uint32_t{0};

    Machine();
    Machine(const nlohmann::json& data, std::span<const std::string> lights);
    ~Machine();
    Machine(Machine&&) noexcept;
    Machine& operator=(Machine&&) noexcept;
    Machine(const Machine&) = delete;
    Machine& operator=(const Machine&) = delete;

    bool empty() const;
    std::size_t size() const;
    std::uint32_t find(std::string_view object) const;
    std::string_view object(std::uint32_t instance) const;
    bool playable(std::uint32_t instance) const;
    bool playable(std::string_view object) const;
    std::uint32_t controlled() const;

    // Avança um quadro (tempo do jogo) e devolve o primeiro erro; a instância que falhou para.
    std::optional<std::string> advance(double gameSeconds, Host& host);
    std::optional<std::string> trigger(std::uint32_t instance, Host& host);
    std::optional<std::string> trigger(std::string_view object, Host& host);

    void save(nlohmann::json& out) const;
    void restore(const nlohmann::json& in);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace venn
