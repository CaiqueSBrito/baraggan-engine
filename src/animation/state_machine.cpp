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
// Na ordem de EventKind.
constexpr std::array<std::string_view, 3> EventKinds{"marker", "end", "interrupted"};

// Dá as voltas de um relógio em laço e diz quantas foram.
uint32_t turns(float& time, float duration) {
    if (time < duration - Epsilon) return 0;
    const float past = time + Epsilon, rest = std::fmod(past, duration);
    time = std::max(rest - Epsilon, 0.f);
    return uint32_t(std::lround((past - rest) / duration));
}
// Na ordem de Region.
constexpr std::array<std::string_view, RegionCount> Regions{
    "tronco", "cabeca", "bracos", "braco_esquerdo", "braco_direito", "maos", "mao_esquerda", "mao_direita"};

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

float portion(const json& value, const std::string& where, const char* what) {
    const float number = real(value, where, what);
    if (number < 0.f || number > 1.f) refuse(where, std::string{what} + " fica entre 0 e 1");
    return number;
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

    // Marcadores do clipe no tempo de reprodução que a biblioteca calculou.
    std::vector<Marker> markers(const std::string& clip, float duration, const std::string& where) const {
        const json& spec = clips.at(clip);
        const auto list = spec.find("markers");
        if (list == spec.end()) return {};
        if (!list->is_array()) refuse(where, "os marcadores precisam ser uma lista");
        std::vector<Marker> result;
        for (const json& item : *list) {
            only(item, {"id", "time"}, where + "/marcador");
            Marker marker{item.at("id").get<std::string>(), real(item.at("time"), where, "o instante do marcador")};
            if (marker.id.empty() || std::ranges::find(result, marker.id, &Marker::id) != result.end())
                refuse(where, "marcador sem ID ou repetido no clipe '" + clip + "'");
            if (marker.time < -Epsilon || marker.time > duration + Epsilon)
                refuse(where, "o marcador '" + marker.id + "' está fora do clipe '" + clip + "'");
            marker.time = std::clamp(marker.time, 0.f, duration);
            result.push_back(std::move(marker));
        }
        std::ranges::sort(result, {}, [](const Marker& m) { return std::tie(m.time, m.id); });
        return result;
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

    // As camadas autorais do controlador vinculado, na ordem em que se compõem.
    void boneLayers(const json& specs, const json& declared, const std::string& where) {
        if (!specs.is_array()) refuse(where, "as camadas precisam ser uma lista");
        for (const json& spec : specs) {
            std::string at = where + "/camada " + std::to_string(out.boneLayers.size() + 1);
            only(spec, {"id", "name", "clip", "mode", "weight", "param", "fade", "mask", "reference",
                        "adjustments"}, at);
            BoneLayer layer;
            layer.id = spec.at("id").get<std::string>();
            if (layer.id.empty()) refuse(at, "ID vazio");
            at = where + "/camada " + layer.id;
            if (std::ranges::find(out.boneLayers, layer.id, &BoneLayer::id) != out.boneLayers.end())
                refuse(at, "ID repetido");
            layer.clip = spec.at("clip").get<std::string>();
            std::tie(layer.duration, layer.loop) = timing(layer.clip, at);
            layer.markers = markers(layer.clip, layer.duration, at);
            const std::string mode = spec.at("mode").get<std::string>();
            if (mode != "override" && mode != "additive") refuse(at, "composição desconhecida '" + mode + "'");
            layer.mode = mode == "additive" ? LayerMode::Additive : LayerMode::Override;
            if (spec.contains("weight")) layer.weight = portion(spec.at("weight"), at, "o peso");
            if (spec.contains("fade")) {
                layer.fade = real(spec.at("fade"), at, "a mistura");
                if (layer.fade < 0.f) refuse(at, "mistura negativa");
            }
            if (spec.contains("param")) {
                const std::string name = spec.at("param").get<std::string>();
                if (!declared.contains(name)) refuse(at, "o parâmetro '" + name + "' não existe neste grafo");
                const auto index = uint16_t(*parameterIndex(out, name));
                const ParameterType type = out.parameters[index].type;
                if (type != ParameterType::Float && type != ParameterType::Bool)
                    refuse(at, "o peso só segue um parâmetro float ou bool");
                layer.parameter = index;
            }
            const json& mask = spec.at("mask");
            if (!mask.is_object()) refuse(at, "a máscara precisa ser um objeto {região: peso}");
            layer.mask.fill(-1.f);
            bool reaches = false;
            for (const auto& [name, value] : mask.items()) {
                const auto region = std::ranges::find(Regions, std::string_view{name});
                if (region == Regions.end()) refuse(at, "região desconhecida '" + name + "'");
                const float amount = portion(value, at, "o peso da região");
                layer.mask[size_t(region - Regions.begin())] = amount;
                reaches = reaches || amount > 0.f;
            }
            if (!reaches) refuse(at, "a máscara não alcança nenhum osso");
            if (layer.mode != LayerMode::Additive) {
                if (spec.contains("reference")) refuse(at, "só a camada aditiva tem pose de referência");
                if (spec.contains("adjustments")) refuse(at, "só a camada aditiva tem ajustes de rosto e respiração");
            } else {
                if (!spec.contains("reference")) refuse(at, "a camada aditiva precisa de uma pose de referência");
                const json& reference = spec.at("reference");
                only(reference, {"clip", "seconds"}, at + "/referência");
                layer.reference = reference.at("clip").get<std::string>();
                const float duration = timing(layer.reference, at + "/referência").first;
                if (reference.contains("seconds"))
                    layer.referenceSeconds = real(reference.at("seconds"), at, "o instante");
                if (layer.referenceSeconds < 0.f || layer.referenceSeconds > duration)
                    refuse(at, "o instante da referência está fora do clipe");
                if (spec.contains("adjustments")) {
                    const std::string adjustmentAt = at + "/ajustes";
                    const json& adjustments = spec.at("adjustments");
                    if (!adjustments.is_object()) refuse(adjustmentAt, "precisa ser um objeto");
                    for (const auto& [name, value] : adjustments.items()) {
                        const auto channel = std::ranges::find_if(AdjustmentChannels, [&](const auto& entry) {
                            return std::string_view{entry.id} == std::string_view{name};
                        });
                        if (channel == AdjustmentChannels.end())
                            refuse(adjustmentAt, "canal desconhecido '" + name + "'");
                        if (!value.is_number()) refuse(adjustmentAt, "o canal '" + name + "' precisa ser um número finito");
                        const double amount = value.get<double>();
                        if (!std::isfinite(amount))
                            refuse(adjustmentAt, "o canal '" + name + "' precisa ser um número finito");
                        if (amount < -double(channel->limit) || amount > double(channel->limit))
                            refuse(adjustmentAt, "o canal '" + name + "' está fora da faixa permitida");
                        const float delta = float(amount);
                        if (delta != 0.f) {
                            if (!layer.adjustments) layer.adjustments.emplace();
                            (*layer.adjustments)[size_t(channel - AdjustmentChannels.begin())] = delta;
                        }
                    }
                }
            }
            out.boneLayers.push_back(std::move(layer));
        }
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
        only(*graph, {"name", "entry", "parameters", "states", "transitions", "layers"}, where);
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

        if (const auto specs = graph->find("layers"); specs != graph->end()) {
            if (depth && !specs->empty()) refuse(where, "um grafo com camadas não pode ser usado como subgrafo");
            boneLayers(*specs, parameters, where);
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
                    state.markers = markers(state.clip, state.duration, at);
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

Instance::Instance(std::shared_ptr<const Definition> definition, uint32_t executions, std::vector<Event> pending)
    : definition_(std::move(definition)), executions_(executions), events_(std::move(pending)) {
    values_.reserve(definition_->parameters.size());
    for (const Parameter& parameter : definition_->parameters) values_.push_back(parameter.value);
    layers_.push_back({definition_->entry});
    finished_.resize(definition_->states.size() + definition_->boneLayers.size());
    begin(run_, action(definition_->entry), 0.f);
    bones_.reserve(definition_->boneLayers.size());
    boneRuns_.resize(definition_->boneLayers.size());
    weights_.resize(definition_->boneLayers.size());
    for (const BoneLayer& layer : definition_->boneLayers) {
        bones_.push_back({&layer, target(bones_.size())});
        if (const size_t i = bones_.size() - 1; bones_[i].weight > 0.f) begin(boneRuns_[i], boneAction(i), 0.f);
    }
    refresh();
}

float Instance::target(size_t index) const {
    if (weights_[index]) return *weights_[index];
    const BoneLayer& layer = definition_->boneLayers[index];
    return layer.weight * (layer.parameter ? std::clamp(values_[*layer.parameter], 0.f, 1.f) : 1.f);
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

bool Instance::request(std::string_view state, float duration, Curve curve) {
    const auto at = std::ranges::find(definition_->states, state, &State::id);
    if (at == definition_->states.end() || !std::isfinite(duration) || duration < 0.f) return false;
    request_ = Transition{.to = uint16_t(at - definition_->states.begin()), .duration = duration, .curve = curve};
    return true;
}

uint32_t Instance::play(std::string_view state, float duration) {
    const auto at = std::ranges::find(definition_->states, state, &State::id);
    if (at == definition_->states.end() || at->clip.empty() || !std::isfinite(duration) || duration < 0.f) return 0;
    request_.reset();
    enter(Transition{.to = uint16_t(at - definition_->states.begin()), .duration = duration, .curve = Curve::Smooth});
    refresh();
    return run_.execution;
}

bool Instance::stop(uint32_t execution, std::string_view destination, float duration) {
    if (!execution || execution != run_.execution || run_.closed || action(layers_.back().state).clip.empty()) return false;
    const auto at = std::ranges::find(definition_->states, destination, &State::id);
    if (at == definition_->states.end() || !at->clip.empty() || !std::isfinite(duration) || duration < 0.f) return false;
    request_.reset();
    enter(Transition{.to = uint16_t(at - definition_->states.begin()), .duration = duration, .curve = Curve::Smooth});
    refresh();
    return true;
}

bool Instance::setWeight(std::string_view layer, std::optional<float> weight) {
    const auto at = std::ranges::find(definition_->boneLayers, layer, &BoneLayer::id);
    if (at == definition_->boneLayers.end() || (weight && !(*weight >= 0.f && *weight <= 1.f))) return false;
    weights_[size_t(at - definition_->boneLayers.begin())] = weight;
    return true;
}

std::optional<float> Instance::value(std::string_view parameter) const {
    const auto index = find(parameter);
    if (!index) return std::nullopt;
    return values_[*index];
}

void Instance::step(float dt) {
    if (!std::isfinite(dt) || dt < 0.f) return;
    const bool ended = advance(dt, std::exchange(rootFraction_, 1.f));
    rootOffer_ = 0;
    if (layers_.size() == 1 || layers_.back().interruptible) {
        const auto asked = std::exchange(request_, std::nullopt);
        if (asked && (asked->to != layers_.back().state || !definition_->states[asked->to].clip.empty()))
            enter(*asked);
        else
            choose(ended);
    }
    for (size_t i = 0; i < bones_.size(); ++i) stepBone(i, dt);
    refresh();
}

void Instance::stepBone(size_t index, float dt) {
    BoneLayerState& state = bones_[index];
    const BoneLayer& layer = *state.spec;
    Run& run = boneRuns_[index];
    const Action own = boneAction(index);
    if (state.weight <= 0.f && !run.execution) state.seconds = 0.f; // Apagada, recomeça o clipe ao voltar.
    else {
        state.seconds += dt;
        if (layer.loop) {
            const uint32_t count = turns(state.seconds, layer.duration);
            if (run.execution) deliver(run, own, count, state.seconds);
        } else {
            const bool over = state.seconds >= layer.duration - Epsilon;
            if (over) state.seconds = layer.duration;
            if (run.execution) {
                reach(run, own, state.seconds);
                if (over) close(run, own, true);
            }
        }
    }
    const float wanted = target(index), most = layer.fade > 0.f ? dt / layer.fade : 1.f;
    if (wanted > 0.f) {
        if (!run.execution) {
            // Um pedido novo recomeça a ação, mesmo com a anterior ainda saindo; o laço sem marcador segue.
            if (!layer.loop || !layer.markers.empty()) state.seconds = 0.f;
            begin(run, own, state.seconds);
        }
    } else if (run.execution) {
        close(run, own, false);
        run = {};
    }
    state.weight = state.weight < wanted ? std::min(state.weight + most, wanted)
                                         : std::max(state.weight - most, wanted);
}

float Instance::period(const Layer& layer) const {
    const State& state = definition_->states[layer.state];
    if (state.tree()) return stride(mixture(state, values_));
    return state.loop ? state.duration : 0.f;
}

template<class Visit>
void Instance::timing(float dt, Visit&& visit) const {
    for (size_t first = 0, last = 0; first < layers_.size(); first = last) {
        // A camada e as sincronizadas sobre ela andam num ciclo só, de duração misturada pelos pesos.
        float shared = period(layers_[first]);
        for (last = first + 1; last < layers_.size() && layers_[last].synced; ++last)
            if (const float own = period(layers_[last]); own > 0.f) {
                const Layer& top = layers_[last];
                shared = shared > 0.f ? std::lerp(shared, own, fade(top.elapsed + dt, top.duration, top.curve)) : own;
            }
        for (size_t i = first; i < last; ++i) {
            const State& state = definition_->states[layers_[i].state];
            const float seconds = !state.tree() && last - first > 1 && shared > 0.f
                                      ? dt * state.duration / shared : dt;
            const float phase = shared > 0.f ? dt / shared : 0.f;
            visit(i, seconds, phase);
        }
    }
}

bool Instance::advance(float dt, float fraction) {
    bool ended = false;
    timing(dt, [&](size_t i, float seconds, float phase) {
        Layer& layer = layers_[i];
        layer.elapsed += dt;
        const State& state = definition_->states[layer.state];
        if (state.tree()) {
            if (fraction < 1.f || layer.rootTime >= 0.f)
                layer.rootTime = std::fmod((layer.rootTime >= 0.f ? layer.rootTime : layer.time) +
                                           seconds * fraction, state.samples.front().duration);
            if (fraction < 1.f || layer.rootPhase >= 0.f)
                layer.rootPhase = std::fmod((layer.rootPhase >= 0.f ? layer.rootPhase : layer.phase) +
                                            phase * fraction, 1.f);
            layer.time = std::fmod(layer.time + seconds, state.samples.front().duration);
            if (phase > 0.f) layer.phase = std::fmod(layer.phase + phase, 1.f);
            return;
        }
        if (state.clip.empty()) return;
        if (fraction < 1.f || layer.rootTime >= 0.f) {
            const float increment = state.loop ? seconds : std::min(seconds, std::max(0.f, state.duration - layer.time));
            const float visual = (layer.rootTime >= 0.f ? layer.rootTime : layer.time) + increment * fraction;
            layer.rootTime = state.loop ? std::fmod(visual, state.duration) : std::min(visual, state.duration);
        }
        layer.time += seconds;
        const bool current = i + 1 == layers_.size(); // Só o estado corrente entrega: a pose que sai é muda.
        const bool over = layer.time >= state.duration - Epsilon;
        uint32_t count = 0;
        if (over) {
            if (current) ended = true;
            if (state.loop) count = turns(layer.time, state.duration);
            else layer.time = state.duration;
        }
        if (!current) return;
        const Action own = action(layer.state);
        deliver(run_, own, count, layer.time);
        if (over && !state.loop) close(run_, own, true);
    });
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
        enter(transition);
        return;
    }
}

void Instance::enter(const Transition& transition) {
        close(run_, action(layers_.back().state), false);
        Layer next{transition.to, 0.f, 0.f, transition.duration, transition.curve, transition.interruptible,
                   transition.sync};
        if (transition.sync) {
            const Layer& from = layers_.back();
            const State& origin = definition_->states[from.state];
            const State& target = definition_->states[transition.to];
            const float phase = origin.tree() ? from.phase : std::fmod(from.time / origin.duration, 1.f);
            if (target.tree()) next.phase = phase;
            else next.time = phase * target.duration;
            if (origin.tree() ? from.rootPhase >= 0.f : from.rootTime >= 0.f) {
                const float visual = origin.tree() ? from.rootPhase : std::fmod(from.rootTime / origin.duration, 1.f);
                if (target.tree()) next.rootPhase = visual;
                else next.rootTime = visual * target.duration;
            }
        }
        if (transition.duration <= 0.f) layers_.clear();
        layers_.push_back(next);
        begin(run_, action(transition.to), next.time);
}

void Instance::compose(std::vector<Source>& out, const Layer& layer, float alpha, float seconds, float phase) const {
    const State& state = definition_->states[layer.state];
    if (!state.tree()) {
        out.push_back({state.clip, layer.time, alpha, false, -1.f, 0, seconds});
        out.back().poseSeconds = layer.rootTime;
        return;
    }
    const Mixture mixed = mixture(state, values_);
    float sum = 0.f;
    for (size_t i = 0; i < mixed.count; ++i) {
        const auto& [sample, weight] = mixed.parts[i];
        sum += weight;
        out.push_back({sample->clip, sample->speed > 0.f ? layer.phase * sample->duration : layer.time,
                       i ? weight / sum : alpha, i > 0, i ? -1.f : layer.phase, sample->index,
                       sample->speed > 0.f ? phase * sample->duration : seconds});
        out.back().poseSeconds = sample->speed > 0.f
                                    ? (layer.rootPhase >= 0.f ? layer.rootPhase * sample->duration : -1.f)
                                    : layer.rootTime;
        out.back().speedParameter = state.speed;
    }
}

void Instance::refresh() {
    sources_.clear();
    for (const Layer& layer : layers_) {
        const float alpha = sources_.empty() ? 1.f : fade(layer.elapsed, layer.duration, layer.curve);
        compose(sources_, layer, alpha, 0.f, 0.f);
    }
}

std::span<const Source> Instance::motionSources(float dt) {
    rootOffer_ = execution();
    motionSources_.clear();
    timing(dt, [&](size_t i, float seconds, float phase) {
        const Layer& layer = layers_[i];
        const float alpha = i == 0 ? 1.f : fade(layer.elapsed + .5f * dt, layer.duration, layer.curve);
        compose(motionSources_, layer, alpha, seconds, phase);
    });
    return motionSources_;
}

Instance::Action Instance::action(uint16_t state) const {
    const State& spec = definition_->states[state];
    return {spec.id, spec.clip, spec.markers, state};
}

Instance::Action Instance::boneAction(size_t layer) const {
    const BoneLayer& spec = definition_->boneLayers[layer];
    return {spec.id, spec.clip, spec.markers, definition_->states.size() + layer};
}

void Instance::emit(EventKind kind, const Action& own, const Run& run, std::string_view marker) {
    events_.push_back({kind, own.slot >= definition_->states.size(), own.source, own.clip, std::string{marker},
                       run.execution, run.cycle});
}

void Instance::begin(Run& run, const Action& own, float from) {
    run = {++executions_, 0, false, std::vector<uint8_t>(own.markers.size())};
    for (size_t i = 0; i < own.markers.size(); ++i) run.done[i] = own.markers[i].time < from - Epsilon;
    reach(run, own, from);
}

void Instance::reach(Run& run, const Action& own, float seconds) {
    if (run.closed) return;
    for (size_t i = 0; i < own.markers.size(); ++i)
        if (!run.done[i] && own.markers[i].time <= seconds + Epsilon) {
            run.done[i] = 1;
            emit(EventKind::Marker, own, run, own.markers[i].id);
        }
}

void Instance::deliver(Run& run, const Action& own, uint32_t count, float seconds) {
    if (own.markers.empty()) {
        run.cycle += count;
        return;
    }
    for (uint32_t turn = 0; turn < count; ++turn) {
        reach(run, own, std::numeric_limits<float>::max());
        std::ranges::fill(run.done, uint8_t{0});
        ++run.cycle;
    }
    reach(run, own, seconds);
}

void Instance::close(Run& run, const Action& own, bool completed) {
    if (!run.execution || run.closed) return;
    run.closed = true;
    finished_[own.slot] = {run.execution, completed};
    if (!own.clip.empty()) emit(completed ? EventKind::End : EventKind::Interrupted, own, run, {});
}

void Instance::interrupt() {
    close(run_, action(layers_.back().state), false);
    for (size_t i = 0; i < boneRuns_.size(); ++i) close(boneRuns_[i], boneAction(i), false);
}

Outcome Instance::outcome(uint32_t execution) const {
    if (!execution) return Outcome::Forgotten;
    for (const Finished& last : finished_)
        if (last.execution == execution) return last.completed ? Outcome::Ended : Outcome::Interrupted;
    const auto running = [&](const Run& run) { return run.execution == execution; };
    if (running(run_) || std::ranges::any_of(boneRuns_, running)) return Outcome::Running;
    // A troca leva os fatos de quem saiu, antes de a partida retirar o lote.
    for (const auto& event : events_)
        if (event.execution == execution && event.kind != EventKind::Marker)
            return event.kind == EventKind::End ? Outcome::Ended : Outcome::Interrupted;
    return Outcome::Forgotten;
}

json describe(const Event& event) {
    return {{"kind", EventKinds[size_t(event.kind)]}, {"source", event.source}, {"clip", event.clip},
            {"marker", event.marker}, {"layer", event.layer}, {"execution", event.execution}, {"cycle", event.cycle}};
}

#ifdef VIGILIA_DEVELOPMENT
json Instance::inspect() const {
    json out{{"controller", definition_->id}, {"parameters", json::object()}, {"states", json::array()},
             {"transition", nullptr}, {"layers", json::array()}, {"events", json::array()}};
    for (size_t i = 0; i < values_.size(); ++i) {
        const Parameter& parameter = definition_->parameters[i];
        const char* type = "";
        json value;
        switch (parameter.type) {
        case ParameterType::Bool: type = "bool"; value = values_[i] != 0.f; break;
        case ParameterType::Int: type = "int"; value = values_[i]; break;
        case ParameterType::Float: type = "float"; value = values_[i]; break;
        case ParameterType::Trigger: type = "trigger"; value = values_[i] != 0.f; break;
        }
        out["parameters"][parameter.id] = {{"type", type}, {"value", std::move(value)}};
    }

    size_t sourceBegin = 0;
    for (size_t i = 0; i < layers_.size(); ++i) {
        const Layer& layer = layers_[i];
        const State& state = definition_->states[layer.state];
        size_t sourceEnd = sourceBegin + 1;
        while (sourceEnd < sources_.size() && sources_[sourceEnd].blend) ++sourceEnd;
        json sources = json::array();
        for (size_t j = sourceBegin; j < sourceEnd; ++j) {
            const Source& source = sources_[j];
            json item{{"clip", source.clip.empty() ? json(nullptr) : json(source.clip)},
                      {"seconds", source.seconds}, {"weight", 1.f}};
            if (state.tree()) item["index"] = source.sample;
            sources.push_back(std::move(item));
        }
        float remaining = 1.f;
        for (size_t j = sourceEnd; j-- > sourceBegin;) {
            const float alpha = j == sourceBegin ? 1.f : sources_[j].alpha;
            sources[j - sourceBegin]["weight"] = remaining * alpha;
            remaining *= 1.f - alpha;
        }
        const bool active = i + 1 == layers_.size();
        out["states"].push_back({{"id", state.id}, {"kind", state.tree() ? "tree" : state.clip.empty() ? "auto" : "clip"},
                                 {"active", active}, {"execution", active ? json(run_.execution) : json(nullptr)},
                                 {"clip", state.clip.empty() ? json(nullptr) : json(state.clip)},
                                 {"seconds", layer.time}, {"phase", state.tree() ? json(layer.phase) : json(nullptr)},
                                 {"weight", 0.f}, {"sources", std::move(sources)}});
        sourceBegin = sourceEnd;
    }
    float remaining = 1.f;
    for (size_t i = layers_.size(); i-- > 0;) {
        const Layer& layer = layers_[i];
        const float alpha = i ? fade(layer.elapsed, layer.duration, layer.curve) : 1.f;
        out["states"][i]["weight"] = remaining * alpha;
        remaining *= 1.f - alpha;
    }
    if (layers_.size() > 1) {
        const Layer& from = layers_[layers_.size() - 2];
        const Layer& to = layers_.back();
        out["transition"] = {{"from", definition_->states[from.state].id}, {"to", definition_->states[to.state].id},
                             {"elapsed", to.elapsed}, {"duration", to.duration},
                             {"progress", std::clamp(to.elapsed / to.duration, 0.f, 1.f)},
                             {"weight", fade(to.elapsed, to.duration, to.curve)},
                             {"curve", to.curve == Curve::Smooth ? "smooth" : "linear"}};
    }
    for (size_t i = 0; i < bones_.size(); ++i) {
        const BoneLayerState& bone = bones_[i];
        out["layers"].push_back({{"id", bone.spec->id}, {"clip", bone.spec->clip},
                                 {"mode", bone.spec->mode == LayerMode::Additive ? "additive" : "override"},
                                 {"seconds", bone.seconds}, {"weight", bone.weight}, {"target", target(i)},
                                 {"execution", boneRuns_[i].execution ? json(boneRuns_[i].execution) : json(nullptr)}});
    }
    for (size_t i = 0; i < recentEvents_.size(); ++i)
        out["events"].push_back(describe(recentEvents_[(nextRecentEvent_ + i) % recentEvents_.size()]));
    return out;
}
#endif

std::vector<Event> Instance::take() {
#ifdef VIGILIA_DEVELOPMENT
    constexpr size_t capacity = 32;
    const size_t begin = events_.size() > capacity ? events_.size() - capacity : 0;
    for (size_t i = begin; i < events_.size(); ++i) {
        if (recentEvents_.size() < capacity) recentEvents_.push_back(events_[i]);
        else {
            recentEvents_[nextRecentEvent_] = events_[i];
            nextRecentEvent_ = (nextRecentEvent_ + 1) % capacity;
        }
    }
#endif
    stale_ = 0;
    return std::exchange(events_, {});
}

json Instance::save() const {
    const auto saved = [](const Run& run, const std::vector<Marker>& markers) {
        json consumed = json::array();
        for (size_t i = 0; i < run.done.size(); ++i)
            if (run.done[i]) consumed.push_back(markers[i].id);
        return json{{"execution", run.execution}, {"cycle", run.cycle}, {"closed", run.closed},
                    {"consumed", std::move(consumed)}};
    };
    json parameters = json::object();
    for (size_t i = 0; i < values_.size(); ++i) parameters[definition_->parameters[i].id] = values_[i];
    json layers = json::array();
    for (const Layer& layer : layers_) {
        const State& state = definition_->states[layer.state];
        layers.push_back({{"state", state.id}, {"clip", state.clip}, {"time", layer.time}, {"elapsed", layer.elapsed},
                          {"duration", layer.duration}, {"smooth", layer.curve == Curve::Smooth},
                          {"interruptible", layer.interruptible}, {"synced", layer.synced}, {"phase", layer.phase}});
        if (layer.rootTime >= 0.f) layers.back()["root_time"] = layer.rootTime;
        if (layer.rootPhase >= 0.f) layers.back()["root_phase"] = layer.rootPhase;
    }
    json bones = json::array();
    for (size_t i = 0; i < bones_.size(); ++i) {
        const BoneLayer& layer = *bones_[i].spec;
        if (bones_[i].weight > 0.f || boneRuns_[i].execution)
            bones.push_back({{"id", layer.id}, {"clip", layer.clip}, {"weight", bones_[i].weight},
                             {"seconds", bones_[i].seconds}, {"run", saved(boneRuns_[i], layer.markers)}});
    }
    json finished = json::array();
    for (size_t slot = 0; slot < finished_.size(); ++slot) {
        if (!finished_[slot].execution) continue;
        const bool layer = slot >= definition_->states.size();
        finished.push_back({{"source", layer ? definition_->boneLayers[slot - definition_->states.size()].id
                                             : definition_->states[slot].id},
                            {"layer", layer}, {"execution", finished_[slot].execution},
                            {"completed", finished_[slot].completed}});
    }
    json events = json::array();
    for (const Event& event : events_) events.push_back(describe(event));
    json out{{"controller", definition_->id}, {"executions", executions_}, {"parameters", std::move(parameters)},
             {"layers", std::move(layers)}, {"run", saved(run_, definition_->states[layers_.back().state].markers)},
             {"bones", std::move(bones)}, {"finished", std::move(finished)}, {"events", std::move(events)}};
    for (size_t i = 0; i < weights_.size(); ++i)
        if (weights_[i]) out["weights"][definition_->boneLayers[i].id] = *weights_[i];
    if (request_)
        out["request"] = {{"state", definition_->states[request_->to].id}, {"duration", request_->duration},
                          {"smooth", request_->curve == Curve::Smooth}};
    return out;
}

Instance Instance::restore(std::shared_ptr<const Definition> definition, const json& saved) try {
    const Definition& spec = *definition;
    const auto refusal = [&](const std::string& why) {
        return std::invalid_argument("animação salva do controlador '" + spec.id + "': " + why);
    };
    constexpr float Any = std::numeric_limits<float>::max();
    const auto number = [&](const json& value, float most) {
        const float x = value.get<float>();
        if (!std::isfinite(x) || x < 0.f || x > most) throw refusal("número fora da faixa");
        return x;
    };
    // O que ficou para trás de `at` conta como consumido: conteúdo editado depois do save não dispara atrasado.
    const auto run = [](const json& item, const std::vector<Marker>& markers, float at) {
        Run read{item.at("execution").get<uint32_t>(), item.at("cycle").get<uint32_t>(), item.at("closed").get<bool>(),
                 std::vector<uint8_t>(markers.size())};
        for (size_t i = 0; i < markers.size(); ++i) read.done[i] = markers[i].time < at - Epsilon;
        for (const json& id : item.at("consumed"))
            if (const auto at = std::ranges::find(markers, id.get<std::string>(), &Marker::id); at != markers.end())
                read.done[size_t(at - markers.begin())] = 1;
        return read;
    };
    if (saved.at("controller").get<std::string>() != spec.id) throw refusal("o salvo é de outro controlador");
    Instance out{definition};

    for (const auto& [name, value] : saved.at("parameters").items()) {
        const auto index = out.find(name);
        if (!index) continue; // Parâmetro que saiu do controlador.
        const ParameterType type = spec.parameters[*index].type;
        const float x = value.get<float>();
        if (type == ParameterType::Trigger ? x != 0.f && x != 1.f : !accepts(type, x))
            throw refusal("o parâmetro '" + name + "' não aceita o valor salvo");
        out.values_[*index] = x;
    }

    const json& layers = saved.at("layers");
    if (!layers.is_array() || layers.empty()) throw refusal("sem estado corrente");
    out.layers_.clear();
    for (const json& item : layers) {
        const auto name = item.at("state").get<std::string>();
        const auto at = std::ranges::find(spec.states, name, &State::id);
        if (at == spec.states.end()) throw refusal("o estado '" + name + "' não existe");
        if (item.at("clip").get<std::string>() != at->clip) throw refusal("o estado '" + name + "' trocou de clipe");
        Layer layer{uint16_t(at - spec.states.begin())};
        layer.time = number(item.at("time"), Any);
        if (!at->clip.empty()) layer.time = std::min(layer.time, at->duration);
        layer.elapsed = number(item.at("elapsed"), Any);
        layer.duration = number(item.at("duration"), Any);
        layer.curve = item.at("smooth").get<bool>() ? Curve::Smooth : Curve::Linear;
        layer.interruptible = item.at("interruptible").get<bool>();
        layer.synced = item.at("synced").get<bool>();
        layer.phase = number(item.at("phase"), 1.f);
        if (const auto visual = item.find("root_time"); visual != item.end()) {
            if (!at->tree() && at->clip.empty()) throw refusal("tempo visual em estado sem fonte");
            layer.rootTime = number(*visual, at->tree() ? at->samples.front().duration : at->duration);
        }
        if (const auto visual = item.find("root_phase"); visual != item.end()) {
            if (!at->tree()) throw refusal("fase visual em estado sem árvore");
            layer.rootPhase = number(*visual, 1.f);
        }
        out.layers_.push_back(layer);
    }
    out.run_ = run(saved.at("run"), spec.states[out.layers_.back().state].markers, out.layers_.back().time);

    for (size_t i = 0; i < out.bones_.size(); ++i) {
        out.bones_[i].weight = out.bones_[i].seconds = 0.f;
        out.boneRuns_[i] = {};
    }
    for (const json& item : saved.at("bones")) {
        const auto name = item.at("id").get<std::string>();
        const auto at = std::ranges::find(spec.boneLayers, name, &BoneLayer::id);
        if (at == spec.boneLayers.end()) throw refusal("a camada '" + name + "' não existe");
        if (item.at("clip").get<std::string>() != at->clip) throw refusal("a camada '" + name + "' trocou de clipe");
        const auto i = size_t(at - spec.boneLayers.begin());
        out.bones_[i].weight = number(item.at("weight"), 1.f);
        out.bones_[i].seconds = std::min(number(item.at("seconds"), Any), at->duration);
        out.boneRuns_[i] = run(item.at("run"), at->markers, out.bones_[i].seconds);
    }

    std::ranges::fill(out.finished_, Finished{});
    for (const json& item : saved.at("finished")) {
        const auto name = item.at("source").get<std::string>();
        size_t slot = out.finished_.size();
        if (item.at("layer").get<bool>()) {
            if (const auto at = std::ranges::find(spec.boneLayers, name, &BoneLayer::id); at != spec.boneLayers.end())
                slot = spec.states.size() + size_t(at - spec.boneLayers.begin());
        } else if (const auto at = std::ranges::find(spec.states, name, &State::id); at != spec.states.end())
            slot = size_t(at - spec.states.begin());
        if (slot < out.finished_.size())
            out.finished_[slot] = {item.at("execution").get<uint32_t>(), item.at("completed").get<bool>()};
    }

    if (const auto weights = saved.find("weights"); weights != saved.end())
        for (const auto& [name, value] : weights->items())
            if (!out.setWeight(name, number(value, 1.f))) throw refusal("a camada '" + name + "' não existe");
    if (const auto asked = saved.find("request"); asked != saved.end()) {
        const auto name = asked->at("state").get<std::string>();
        if (!out.request(name, number(asked->at("duration"), Any),
                         asked->at("smooth").get<bool>() ? Curve::Smooth : Curve::Linear))
            throw refusal("o estado pedido '" + name + "' não existe");
    }

    out.events_.clear();
    for (const json& item : saved.at("events")) {
        const auto name = item.at("kind").get<std::string>();
        const auto kind = std::ranges::find(EventKinds, std::string_view{name});
        if (kind == EventKinds.end()) throw refusal("fato desconhecido '" + name + "'");
        out.events_.push_back({EventKind(kind - EventKinds.begin()), item.at("layer").get<bool>(),
                               item.at("source").get<std::string>(), item.at("clip").get<std::string>(),
                               item.at("marker").get<std::string>(), item.at("execution").get<uint32_t>(),
                               item.at("cycle").get<uint32_t>()});
    }
    out.executions_ = saved.at("executions").get<uint32_t>();
    out.refresh();
    return out;
} catch (const json::exception& error) {
    throw std::invalid_argument(std::string{"animação salva inválida ("} + error.what() + ")");
}

Instance& Controllers::bind(std::string entity, std::shared_ptr<const Definition> definition) {
    const auto at = instances_.find(entity);
    if (at == instances_.end())
        return instances_.try_emplace(std::move(entity), std::move(definition)).first->second;
    Instance& old = at->second;
    old.interrupt(); // Os fatos pendentes e a numeração das execuções seguem.
    Instance next{std::move(definition), old.executions_, std::move(old.events_)};
#ifdef VIGILIA_DEVELOPMENT
    next.recentEvents_ = std::move(old.recentEvents_);
    next.nextRecentEvent_ = old.nextRecentEvent_;
#endif
    return old = std::move(next);
}

void Controllers::unbind(std::string_view entity) {
    if (const auto at = instances_.find(entity); at != instances_.end()) instances_.erase(at);
}

void Controllers::step(float dt) {
    for (auto& [entity, instance] : instances_) {
        instance.events_.erase(instance.events_.begin(), instance.events_.begin() + std::ptrdiff_t(instance.stale_));
        instance.step(dt);
        instance.stale_ = instance.events_.size();
    }
}

std::vector<std::pair<std::string, Event>> Controllers::take() {
    std::vector<std::pair<std::string, Event>> out;
    for (auto& [entity, instance] : instances_)
        for (Event& event : instance.take()) out.emplace_back(entity, std::move(event));
    return out;
}

json Controllers::save() const {
    if (instances_.empty()) return nullptr;
    json entities = json::object();
    for (const auto& [entity, instance] : instances_) entities[entity] = instance.save();
    return {{"format", 1}, {"entities", std::move(entities)}};
}

void Controllers::restore(const json& saved, const Catalog& catalog) try {
    std::map<std::string, Instance, std::less<>> next;
    for (const auto& [entity, instance] : instances_) next.try_emplace(entity, instance.definition());
    if (!saved.is_null()) {
        if (saved.value("format", 0) != 1) throw std::invalid_argument("animação salva: formato não suportado");
        const json& entities = saved.at("entities");
        if (!entities.is_object()) throw std::invalid_argument("animação salva: entidades inválidas");
        for (const auto& [entity, record] : entities.items()) {
            const std::string id = record.at("controller").get<std::string>();
            const auto found = catalog.controllers.find(id);
            if (found == catalog.controllers.end())
                throw std::invalid_argument("animação salva de \"" + entity + "\": o controlador '" + id +
                                            "' não existe");
            next.insert_or_assign(entity, Instance::restore(found->second, record));
        }
    }
    instances_ = std::move(next);
} catch (const json::exception& error) {
    throw std::invalid_argument(std::string{"animação salva inválida ("} + error.what() + ")");
}
} // namespace venn::animation
