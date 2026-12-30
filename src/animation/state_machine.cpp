#include "state_machine.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <initializer_list>
#include <limits>
#include <stdexcept>
#include <tuple>
#include <utility>

namespace venn::animation {
namespace {
using nlohmann::json;

constexpr float Epsilon = 1e-4f;   // s; absorve a soma de passos em float.
constexpr size_t MaxStates = 1024; // Depois de expandir os subgrafos.
constexpr float Distinct = 1e-3f;  // Velocidades mais próximas que isto (m/s), na mesma direção, são o mesmo ponto.
constexpr float Weightless = 1e-5f;

[[noreturn]] void refuse(const std::string& where, const std::string& why) {
    throw std::runtime_error(where + ": " + why);
}

void only(const json& object, std::initializer_list<std::string_view> keys, const std::string& where) {
    if (!object.is_object()) refuse(where, "precisa ser um objeto");
    for (const auto& [key, value] : object.items())
        if (std::ranges::find(keys, std::string_view{key}) == keys.end())
            refuse(where, "campo desconhecido '" + key + "'");
}

bool accepts(ParameterType type, float value) {
    if (!std::isfinite(value)) return false;
    switch (type) {
    case ParameterType::Bool: return value == 0.f || value == 1.f;
    case ParameterType::Int: return value == std::trunc(value);
    case ParameterType::Float: return true;
    case ParameterType::Trigger: return false;
    }
    return false;
}

float scalar(const json& value, ParameterType type, const std::string& where) {
    const bool fits = type == ParameterType::Bool ? value.is_boolean() : value.is_number();
    if (!fits) refuse(where, "valor de tipo diferente do parâmetro");
    const float number = type == ParameterType::Bool ? float(value.get<bool>()) : value.get<float>();
    if (!accepts(type, number)) refuse(where, "valor que o parâmetro não aceita");
    return number;
}

ParameterType typeNamed(const std::string& name, const std::string& where) {
    if (name == "bool") return ParameterType::Bool;
    if (name == "int") return ParameterType::Int;
    if (name == "float") return ParameterType::Float;
    if (name == "trigger") return ParameterType::Trigger;
    refuse(where, "tipo de parâmetro desconhecido '" + name + "'");
}

std::optional<size_t> parameterIndex(const Definition& definition, std::string_view name) {
    const auto at = std::ranges::find(definition.parameters, name, &Parameter::id);
    if (at == definition.parameters.end()) return std::nullopt;
    return size_t(at - definition.parameters.begin());
}

float wrapped(float degrees) {
    const float angle = std::fmod(degrees, 360.f);
    const float positive = angle < 0.f ? angle + 360.f : angle;
    return positive < 360.f ? positive : 0.f; // Um negativo ínfimo arredonda para 360.
}

float real(const json& value, const std::string& where, const char* what) {
    if (!value.is_number() || !std::isfinite(value.get<float>()))
        refuse(where, std::string{what} + " precisa ser um número finito");
    return value.get<float>();
}

// Tem passada em laço, com fase conhecida: clipe que repete, ou árvore com amostra em movimento.
bool cyclic(const State& state) {
    return state.tree() ? state.samples.back().speed > 0.f : !state.clip.empty() && state.loop;
}

// As amostras que pesam agora, o repouso primeiro: no máximo ele e dois pontos em cada uma de duas direções.
struct Mixture {
    std::array<std::pair<const Sample*, float>, 5> parts{};
    size_t count{};
    void add(const Sample& sample, float weight) {
        if (weight > Weightless) parts[count++] = {&sample, weight};
    }
};

Mixture mixture(const State& state, std::span<const float> values) {
    Mixture out;
    const Sample& rest = state.samples.front();
    const std::span moving = std::span{state.samples}.subspan(1);
    if (moving.empty()) {
        out.add(rest, 1.f);
        return out;
    }
    const float speed = std::max(values[state.speed], 0.f);
    const float angle = state.planar ? wrapped(values[state.direction]) : 0.f;
    // As direções vizinhas: a última que não passa do ângulo, dando a volta, e a seguinte.
    const auto next = std::ranges::upper_bound(moving, angle, {}, &Sample::direction);
    const Sample& before = next == moving.begin() ? moving.back() : *std::prev(next);
    const Sample& after = next == moving.end() ? moving.front() : *next;
    const float arc = wrapped(after.direction - before.direction);
    const float share = arc > 0.f ? std::clamp(wrapped(angle - before.direction) / arc, 0.f, 1.f) : 0.f;

    out.parts[0] = {&rest, 0.f};
    out.count = 1;
    // Numa direção, a velocidade fica entre o repouso e os pontos dela; além do último, vale o último.
    const auto ring = [&](float direction, float weight) {
        if (weight <= Weightless) return;
        const auto points = std::ranges::equal_range(moving, direction, {}, &Sample::direction);
        const auto high = std::ranges::find_if(points, [&](const Sample& s) { return s.speed >= speed; });
        if (high == points.end()) return out.add(points.back(), weight);
        const Sample& low = high == points.begin() ? rest : *std::prev(high);
        const float amount = std::clamp((speed - low.speed) / (high->speed - low.speed), 0.f, 1.f);
        if (&low == &rest) out.parts[0].second += weight * (1.f - amount);
        else out.add(low, weight * (1.f - amount));
        out.add(*high, weight * amount);
    };
    ring(before.direction, 1.f - share);
    ring(after.direction, share);
    if (out.parts[0].second <= Weightless) {
        std::shift_left(out.parts.begin(), out.parts.begin() + std::ptrdiff_t(out.count), 1);
        --out.count;
    }
    return out;
}

// Duração da passada: a média das amostras em movimento, pelos pesos; 0 só com o repouso.
float stride(const Mixture& mixed) {
    float total = 0.f, weight = 0.f;
    for (size_t i = 0; i < mixed.count; ++i) {
        const auto& [sample, share] = mixed.parts[i];
        if (sample->speed <= 0.f) continue;
        total += share * sample->duration;
        weight += share;
    }
    return weight > 0.f ? total / weight : 0.f;
}

float fade(float elapsed, float duration, Curve curve) {
    const float alpha = std::clamp(elapsed / duration, 0.f, 1.f);
    return curve == Curve::Smooth ? alpha * alpha * (3.f - 2.f * alpha) : alpha;
}

struct Compiler {
    const json& graphs;
    const json& clips;
    Definition out{};
    std::vector<std::pair<uint32_t, Transition>> found{}; // Com a profundidade do grafo que a declarou.
    std::vector<std::string> open{};                      // Subgrafos em expansão.

    // Os estados compilados de um estado do grafo: um só, ou todos os de um subgrafo.
    struct Range { uint16_t first, last, entry; bool graph; };

    // Duração e repetição de um clipe da biblioteca.
    std::pair<float, bool> timing(const std::string& clip, const std::string& where) const {
        const auto found_ = clips.find(clip);
        if (found_ == clips.end()) refuse(where, "o clipe '" + clip + "' não existe");
        const float duration = found_->at("duration").get<float>();
        if (!std::isfinite(duration) || duration <= 0.f) refuse(where, "clipe sem duração");
        return {duration, found_->at("loop").get<bool>()};
    }

    uint16_t axis(const json& spec, const char* key, const json& declared, const std::string& where) const {
        const std::string name = spec.at(key).get<std::string>();
        if (!declared.contains(name)) refuse(where, "o parâmetro '" + name + "' não existe neste grafo");
        const auto index = uint16_t(*parameterIndex(out, name));
        if (out.parameters[index].type != ParameterType::Float)
            refuse(where, std::string{"'"} + key + "' precisa de um parâmetro float");
        return index;
    }

    void tree(State& state, const json& spec, bool planar, const json& declared, const std::string& at) const {
        state.planar = planar;
        state.speed = axis(spec, "speed", declared, at);
        if (planar) {
            state.direction = axis(spec, "direction", declared, at);
            if (state.direction == state.speed)
                refuse(at, "'speed' e 'direction' precisam de parâmetros diferentes");
        }
        const json& samples = spec.at("samples");
        if (!samples.is_array() || samples.empty()) refuse(at, "a árvore precisa de uma lista de amostras");
        if (samples.size() > std::numeric_limits<uint16_t>::max()) refuse(at, "amostras demais na árvore");
        for (const json& item : samples) {
            const std::string where = at + "/amostra " + std::to_string(state.samples.size() + 1);
            if (planar) only(item, {"speed", "direction", "clip"}, where);
            else only(item, {"speed", "clip"}, where);
            Sample sample;
            sample.index = uint16_t(state.samples.size());
            sample.speed = real(item.at("speed"), where, "a velocidade");
            if (sample.speed < 0.f) refuse(where, "velocidade negativa");
            if (sample.speed <= Distinct) sample.speed = 0.f;
            if (planar) {
                const bool moves = sample.speed > 0.f;
                if (item.contains("direction") != moves)
                    refuse(where, moves ? "falta a direção" : "o repouso não tem direção");
                if (moves) sample.direction = wrapped(real(item.at("direction"), where, "a direção"));
            }
            sample.clip = item.at("clip").get<std::string>();
            const auto [duration, loop] = timing(sample.clip, where);
            if (!loop) refuse(where, "o clipe '" + sample.clip + "' da árvore precisa repetir");
            sample.duration = duration;
            state.samples.push_back(std::move(sample));
        }
        std::ranges::sort(state.samples, {},
                          [](const Sample& s) { return std::tuple{s.speed > 0.f, s.direction, s.speed}; });
        // Na ordem dos pontos os repetidos são vizinhos: a recusa não depende da ordem de autoria.
        const auto twin = std::ranges::adjacent_find(state.samples, [](const Sample& a, const Sample& b) {
            return a.direction == b.direction && std::abs(a.speed - b.speed) <= Distinct;
        });
        if (twin != state.samples.end())
            refuse(at + "/amostra " + std::to_string(std::max(twin->index, std::next(twin)->index) + 1),
                   "ponto repetido na árvore");
        if (state.samples.front().speed > 0.f) refuse(at, "a árvore precisa de um repouso (speed 0)");
    }

    Condition condition(const json& spec, const json& declared, const std::string& where) const {
        only(spec, {"param", "op", "value"}, where);
        const std::string name = spec.at("param").get<std::string>();
        if (!declared.contains(name)) refuse(where, "o parâmetro '" + name + "' não existe neste grafo");
        const auto index = uint16_t(*parameterIndex(out, name));
        const ParameterType type = out.parameters[index].type;
        if (type == ParameterType::Trigger) {
            if (spec.contains("op") || spec.contains("value")) refuse(where, "gatilho não compara valor");
            return {index, Comparison::Set, 0.f};
        }
        using Operator = std::pair<std::string_view, Comparison>;
        static constexpr std::array<Operator, 6> operators{{{"==", Comparison::Equal}, {"!=", Comparison::NotEqual},
            {"<", Comparison::Less}, {"<=", Comparison::LessEqual}, {">", Comparison::Greater},
            {">=", Comparison::GreaterEqual}}};
        const std::string op = spec.at("op").get<std::string>();
        const auto at = std::ranges::find(operators, std::string_view{op}, &Operator::first);
        if (at == operators.end()) refuse(where, "comparação desconhecida '" + op + "'");
        const bool equality = at->second == Comparison::Equal || at->second == Comparison::NotEqual;
        if ((type == ParameterType::Bool && !equality) || (type == ParameterType::Float && equality))
            refuse(where, "comparação '" + op + "' não vale para o tipo de '" + name + "'");
        return {index, at->second, scalar(spec.at("value"), type, where)};
    }

    // Acrescenta os estados e transições do grafo `id` e devolve o estado de entrada.
    uint16_t add(const std::string& id, const std::string& prefix) {
        const std::string where = "controlador/" + id;
        if (std::ranges::find(open, id) != open.end()) {
            std::string path;
            for (const auto& step : open) path += step + " -> ";
            refuse("controlador/" + open.front(), "subgrafo circular: " + path + id);
        }
        const auto graph = graphs.find(id);
        if (graph == graphs.end()) refuse(where, "o controlador não existe");
        only(*graph, {"name", "entry", "parameters", "states", "transitions"}, where);
        const auto depth = uint32_t(open.size());
        open.push_back(id);

        const json parameters = graph->value("parameters", json::object());
        if (!parameters.is_object()) refuse(where, "os parâmetros precisam ser um objeto");
        for (const auto& [name, spec] : parameters.items()) {
            const std::string at = where + "/parâmetro " + name;
            only(spec, {"type", "default"}, at);
            const ParameterType type = typeNamed(spec.at("type").get<std::string>(), at);
            if (type == ParameterType::Trigger && spec.contains("default")) refuse(at, "gatilho não tem valor inicial");
            const float initial = spec.contains("default") ? scalar(spec.at("default"), type, at) : 0.f;
            const auto known = parameterIndex(out, name);
            if (!known) out.parameters.push_back({name, type, initial});
            else if (out.parameters[*known].type != type) refuse(at, "o mesmo nome tem outro tipo em outro grafo");
        }

        const json& states = graph->at("states");
        if (!states.is_object() || states.empty()) refuse(where, "sem estados");
        std::map<std::string, Range> local;
        for (const auto& [name, spec] : states.items()) {
            const std::string at = where + "/estado " + name;
            if (name.empty() || name.find('/') != std::string::npos) refuse(at, "ID vazio ou com '/'");
            if (!spec.is_object()) refuse(at, "precisa ser um objeto");
            const std::string type = spec.at("type").get<std::string>();
            const bool planar = type == "blend2d", blend = planar || type == "blend1d";
            if (planar) only(spec, {"name", "position", "type", "speed", "direction", "samples"}, at);
            else if (blend) only(spec, {"name", "position", "type", "speed", "samples"}, at);
            else only(spec, {"name", "position", "type", "clip", "graph"}, at);
            const auto first = uint16_t(out.states.size());
            uint16_t entry = first;
            if (type == "graph") {
                entry = add(spec.at("graph").get<std::string>(), prefix + name + "/");
            } else {
                State state;
                state.id = prefix + name;
                if (type == "clip") {
                    state.clip = spec.at("clip").get<std::string>();
                    std::tie(state.duration, state.loop) = timing(state.clip, at);
                } else if (blend) {
                    tree(state, spec, planar, parameters, at);
                } else if (type != "auto") {
                    refuse(at, "tipo de estado desconhecido '" + type + "'");
                }
                if (out.states.size() >= MaxStates) refuse(at, "estados demais depois de expandir os subgrafos");
                out.states.push_back(std::move(state));
            }
            local.emplace(name, Range{first, uint16_t(out.states.size()), entry, type == "graph"});
        }

        const auto range = [&](const json& value, const std::string& at) -> const Range& {
            const std::string name = value.get<std::string>();
            const auto found_ = local.find(name);
            if (found_ == local.end()) refuse(at, "o estado '" + name + "' não existe");
            return found_->second;
        };
        const uint16_t entry = range(graph->at("entry"), where + "/entrada").entry;

        const json transitions = graph->value("transitions", json::array());
        if (!transitions.is_array()) refuse(where, "as transições precisam ser uma lista");
        size_t number = 0;
        for (const json& spec : transitions) {
            const std::string at = where + "/transição " + std::to_string(++number);
            only(spec, {"from", "to", "when", "priority", "duration", "curve", "wait_end", "interruptible", "sync"}, at);
            const Range& from = range(spec.at("from"), at);
            Transition transition;
            transition.to = range(spec.at("to"), at).entry;
            transition.priority = spec.value("priority", 0);
            transition.duration = spec.value("duration", 0.f);
            if (!std::isfinite(transition.duration) || transition.duration < 0.f) refuse(at, "duração inválida");
            const std::string curve = spec.value("curve", std::string{"smooth"});
            if (curve != "linear" && curve != "smooth") refuse(at, "curva desconhecida '" + curve + "'");
            transition.curve = curve == "linear" ? Curve::Linear : Curve::Smooth;
            transition.waitEnd = spec.value("wait_end", false);
            transition.interruptible = spec.value("interruptible", true);
            const json when = spec.value("when", json::array());
            if (!when.is_array()) refuse(at, "as condições precisam ser uma lista");
            for (const json& item : when) transition.when.push_back(condition(item, parameters, at));
            if (transition.waitEnd && (from.graph || out.states[from.first].clip.empty()))
                refuse(at, "só um estado de clipe tem fim para esperar");
            transition.sync = spec.value("sync", false);
            if (transition.sync) {
                if (!cyclic(out.states[transition.to]))
                    refuse(at, "sync exige passada cíclica no destino '" + out.states[transition.to].id + "'");
                for (uint16_t state = from.first; state < from.last; ++state)
                    if (!cyclic(out.states[state]))
                        refuse(at, "sync exige passada cíclica na origem '" + out.states[state].id + "'");
            }
            for (uint16_t state = from.first; state < from.last; ++state) {
                transition.from = state;
                found.emplace_back(depth, transition);
            }
        }
        open.pop_back();
        return entry;
    }
};

// Sem condição, sem esperar o fim do clipe e sem mistura que segure o destino, a transição sai no passo seguinte à
// ativação da origem: um ciclo só delas não repousa. Basta uma que espere para o ciclo ter tempo real.
bool immediate(const Transition& transition) {
    return transition.when.empty() && !transition.waitEnd &&
           (transition.interruptible || transition.duration <= Epsilon);
}

void walk(const Definition& definition, uint16_t state, std::vector<uint8_t>& mark) {
    mark[state] = 1; // No caminho.
    for (const Transition& transition : definition.transitions) {
        if (transition.from != state || !immediate(transition)) continue;
        if (mark[transition.to] == 1)
            refuse("controlador/" + definition.id, "ciclo instantâneo sem condição entre '" +
                   definition.states[state].id + "' e '" + definition.states[transition.to].id + "'");
        if (!mark[transition.to]) walk(definition, transition.to, mark);
    }
    mark[state] = 2;
}

bool holds(float value, const Condition& condition) {
    switch (condition.comparison) {
    case Comparison::Set: return value != 0.f;
    case Comparison::Equal: return value == condition.value;
    case Comparison::NotEqual: return value != condition.value;
    case Comparison::Less: return value < condition.value;
    case Comparison::LessEqual: return value <= condition.value;
    case Comparison::Greater: return value > condition.value;
    case Comparison::GreaterEqual: return value >= condition.value;
    }
    return false;
}
} // namespace

std::shared_ptr<const Definition> compile(const json& controllers, const json& clips, std::string_view id) try {
    Compiler compiler{controllers, clips};
    compiler.out.id = id;
    compiler.out.entry = compiler.add(std::string{id}, {});
    std::ranges::stable_sort(compiler.found, [](const auto& a, const auto& b) {
        // Prioridades trocadas de lado: a maior vem antes.
        return std::tuple{a.second.from, b.second.priority, a.first} <
               std::tuple{b.second.from, a.second.priority, b.first};
    });
    for (auto& [depth, transition] : compiler.found) compiler.out.transitions.push_back(std::move(transition));
    std::vector<uint8_t> mark(compiler.out.states.size());
    for (size_t state = 0; state < mark.size(); ++state)
        if (!mark[state]) walk(compiler.out, uint16_t(state), mark);
    return std::make_shared<const Definition>(std::move(compiler.out));
} catch (const json::exception& error) {
    refuse("controlador/" + std::string{id}, std::string{"formato inválido ("} + error.what() + ")");
}

std::shared_ptr<const Definition> Catalog::of(std::string_view object, std::string_view model) const {
    if (const auto at = instances.find(object); at != instances.end()) return at->second;
    const auto at = models.find(model);
    return at == models.end() ? nullptr : at->second;
}

Catalog load(const json& document) try {
    if (!document.is_object() || document.value("format", 0) != 1) refuse("animação", "formato não suportado");
    const json& graphs = document.at("controllers");
    const json& clips = document.at("clips");
    if (!graphs.is_object()) refuse("animação", "os controladores precisam ser um objeto");
    Catalog catalog;
    for (const auto& [id, graph] : graphs.items()) catalog.controllers.emplace(id, compile(graphs, clips, id));
    const auto bind = [&](const std::string& key, Catalog::Table& into, bool mayDisable) {
        const json bindings = document.value(key, json::object());
        if (!bindings.is_object()) refuse("animação/" + key, "precisa ser um objeto");
        for (const auto& [who, value] : bindings.items()) {
            const std::string id = value.template get<std::string>();
            if (id.empty() && mayDisable) {
                into.emplace(who, nullptr);
                continue;
            }
            const auto found = catalog.controllers.find(id);
            if (found == catalog.controllers.end()) refuse(key + "/" + who, "o controlador '" + id + "' não existe");
            into.emplace(who, found->second);
        }
    };
    bind("models", catalog.models, false);
    bind("instances", catalog.instances, true);
    return catalog;
} catch (const json::exception& error) {
    refuse("animação", std::string{"formato inválido ("} + error.what() + ")");
}

Instance::Instance(std::shared_ptr<const Definition> definition) : definition_(std::move(definition)) {
    values_.reserve(definition_->parameters.size());
    for (const Parameter& parameter : definition_->parameters) values_.push_back(parameter.value);
    layers_.push_back({definition_->entry});
    refresh();
}

std::optional<size_t> Instance::find(std::string_view parameter) const {
    return parameterIndex(*definition_, parameter);
}

bool Instance::set(std::string_view parameter, float value) {
    const auto index = find(parameter);
    if (!index || !accepts(definition_->parameters[*index].type, value)) return false;
    values_[*index] = value;
    return true;
}

bool Instance::fire(std::string_view trigger) {
    const auto index = find(trigger);
    if (!index || definition_->parameters[*index].type != ParameterType::Trigger) return false;
    values_[*index] = 1.f;
    return true;
}

std::optional<float> Instance::value(std::string_view parameter) const {
    const auto index = find(parameter);
    if (!index) return std::nullopt;
    return values_[*index];
}

void Instance::step(float dt) {
    if (!std::isfinite(dt) || dt < 0.f) return;
    const bool ended = advance(dt);
    if (layers_.size() == 1 || layers_.back().interruptible) choose(ended);
    refresh();
}

float Instance::period(const Layer& layer) const {
    const State& state = definition_->states[layer.state];
    if (state.tree()) return stride(mixture(state, values_));
    return state.loop ? state.duration : 0.f;
}

bool Instance::advance(float dt) {
    bool ended = false;
    for (Layer& layer : layers_) layer.elapsed += dt;
    for (size_t first = 0, last = 0; first < layers_.size(); first = last) {
        // A camada e as sincronizadas sobre ela andam num ciclo só, de duração misturada pelos pesos.
        float shared = period(layers_[first]);
        for (last = first + 1; last < layers_.size() && layers_[last].synced; ++last)
            if (const float own = period(layers_[last]); own > 0.f) {
                const Layer& top = layers_[last];
                shared = shared > 0.f ? std::lerp(shared, own, fade(top.elapsed, top.duration, top.curve)) : own;
            }
        for (size_t i = first; i < last; ++i) {
            Layer& layer = layers_[i];
            const State& state = definition_->states[layer.state];
            if (state.tree()) {
                layer.time = std::fmod(layer.time + dt, state.samples.front().duration);
                if (shared > 0.f) layer.phase = std::fmod(layer.phase + dt / shared, 1.f);
                continue;
            }
            if (state.clip.empty()) continue;
            layer.time += last - first > 1 && shared > 0.f ? dt * state.duration / shared : dt;
            if (layer.time < state.duration - Epsilon) continue;
            if (i + 1 == layers_.size()) ended = true;
            layer.time = state.loop ? std::max(std::fmod(layer.time + Epsilon, state.duration) - Epsilon, 0.f)
                                    : state.duration;
        }
    }
    for (size_t i = layers_.size() - 1; i > 0; --i)
        if (layers_[i].elapsed >= layers_[i].duration - Epsilon) {
            layers_.erase(layers_.begin(), layers_.begin() + std::ptrdiff_t(i));
            break;
        }
    return ended;
}

void Instance::choose(bool ended) {
    const uint16_t current = layers_.back().state;
    for (const Transition& transition : definition_->transitions) {
        if (transition.from != current || (transition.waitEnd && !ended)) continue;
        if (!std::ranges::all_of(transition.when,
                                 [&](const Condition& c) { return holds(values_[c.parameter], c); })) continue;
        // Só os gatilhos da transição tomada são consumidos.
        for (const Condition& c : transition.when)
            if (c.comparison == Comparison::Set) values_[c.parameter] = 0.f;
        Layer next{transition.to, 0.f, 0.f, transition.duration, transition.curve, transition.interruptible,
                   transition.sync};
        if (transition.sync) {
            const Layer& from = layers_.back();
            const State& origin = definition_->states[from.state];
            const State& target = definition_->states[transition.to];
            const float phase = origin.tree() ? from.phase : std::fmod(from.time / origin.duration, 1.f);
            if (target.tree()) next.phase = phase;
            else next.time = phase * target.duration;
        }
        if (transition.duration <= 0.f) layers_.clear();
        layers_.push_back(next);
        return;
    }
}

void Instance::refresh() {
    sources_.clear();
    for (const Layer& layer : layers_) {
        const float alpha = sources_.empty() ? 1.f : fade(layer.elapsed, layer.duration, layer.curve);
        const State& state = definition_->states[layer.state];
        if (!state.tree()) {
            sources_.push_back({state.clip, layer.time, alpha});
            continue;
        }
        const Mixture mixed = mixture(state, values_);
        float sum = 0.f;
        for (size_t i = 0; i < mixed.count; ++i) {
            const auto& [sample, weight] = mixed.parts[i];
            sum += weight;
            sources_.push_back({sample->clip, sample->speed > 0.f ? layer.phase * sample->duration : layer.time,
                                i ? weight / sum : alpha, i > 0, i ? -1.f : layer.phase, sample->index});
        }
    }
}

Instance& Controllers::bind(std::string entity, std::shared_ptr<const Definition> definition) {
    return instances_.insert_or_assign(std::move(entity), Instance{std::move(definition)}).first->second;
}

void Controllers::unbind(std::string_view entity) {
    if (const auto at = instances_.find(entity); at != instances_.end()) instances_.erase(at);
}

void Controllers::step(float dt) {
    for (auto& [entity, instance] : instances_) instance.step(dt);
}

} // namespace venn::animation
