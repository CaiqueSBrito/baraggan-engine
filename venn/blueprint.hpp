#pragma once

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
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

struct NodeType {
    std::string_view name, target;
    Action action;
};

inline constexpr NodeType types[] = {
#define VENN_BLUEPRINT_EVENT(name, target) {name, target, nullptr},
#define VENN_BLUEPRINT_ACTION(name, target, action) {name, target, action},
#include "blueprint.inc"
#undef VENN_BLUEPRINT_ACTION
#undef VENN_BLUEPRINT_EVENT
};

struct RouteStep {
    const std::string* parameter;
    Action action;
};

inline std::vector<RouteStep> route(const nlohmann::json& graph) {
    const auto& nodes = graph.at("nodes");
    const auto& parameters = graph.at("parameters");
    std::unordered_map<std::string_view, RouteStep> indexed;
    indexed.reserve(nodes.size());
    std::string_view eventTarget;
    for (const auto& node : nodes) {
        const auto& name = node.at("type").get_ref<const std::string&>();
        const auto* type = std::ranges::find(types, std::string_view{name}, &NodeType::name);
        if (type == std::end(types))
            throw std::invalid_argument("Tipo de nó desconhecido: " + name);
        const std::string* parameter = nullptr;
        if (type->action) {
            parameter = &node.at("parameter").get_ref<const std::string&>();
            if (parameters.at(*parameter).get_ref<const std::string&>() != type->target)
                throw std::invalid_argument("Tipo incompatível no parâmetro: " + *parameter);
        } else {
            if (!eventTarget.empty() && eventTarget != type->target)
                throw std::invalid_argument("Grafo vinculado tem eventos de entidades diferentes");
            eventTarget = type->target;
        }
        const auto& id = node.at("id").get_ref<const std::string&>();
        if (!indexed.try_emplace(id, RouteStep{parameter, type->action}).second)
            throw std::invalid_argument("ID de nó duplicado: " + id);
    }
    if (eventTarget.empty())
        throw std::invalid_argument("Grafo vinculado sem evento");
    const auto& edges = graph.at("edges");
    std::vector<RouteStep> result;
    result.reserve(edges.size());
    // A ordem persistida das arestas determina a ordem das ações do mesmo disparo.
    for (const auto& edge : edges) {
        const auto& source = indexed.at(edge.at(0).get_ref<const std::string&>());
        const auto& destination = indexed.at(edge.at(1).get_ref<const std::string&>());
        if (source.action || !destination.action)
            throw std::invalid_argument("A aresta deve ligar um evento a uma ação");
        result.push_back(destination);
    }
    return result;
}
} // namespace blueprint_detail

struct Circuit {
    void compile(const nlohmann::json& d, const std::vector<std::string>& triggers,
                 const std::vector<std::string>& lights) {
        const auto& bindings = d.at("bindings");
        if (bindings.empty() || triggers.empty() || lights.empty()) {
            steps.clear();
            ends.clear();
            return;
        }
        const auto& graphs = d.at("graphs");
        std::unordered_map<std::string_view, std::size_t> lightIndex;
        lightIndex.reserve(lights.size());
        for (std::size_t i = 0; i < lights.size(); ++i)
            lightIndex.try_emplace(lights[i], i);
        std::unordered_map<const nlohmann::json*, std::vector<blueprint_detail::RouteStep>> routes;
        std::vector<Step> nextSteps;
        std::vector<std::size_t> nextEnds;
        nextEnds.reserve(triggers.size());
        for (const auto& trigger : triggers) {
            if (const auto binding = bindings.find(trigger); binding != bindings.end()) {
                const auto& graph = graphs.at(binding->at("graph").get_ref<const std::string&>());
                auto [route, added] = routes.try_emplace(&graph);
                if (added)
                    route->second = blueprint_detail::route(graph);
                const auto& refs = binding->at("refs");
                for (const auto& step : route->second) {
                    const auto& id = refs.at(*step.parameter).get_ref<const std::string&>();
                    if (const auto light = lightIndex.find(id); light != lightIndex.end())
                        nextSteps.push_back({light->second, step.action});
                }
            }
            nextEnds.push_back(nextSteps.size());
        }
        steps = std::move(nextSteps);
        ends = std::move(nextEnds);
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
} // namespace venn
