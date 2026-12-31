#include "blueprint_program.hpp"
#include "../case/dialogue.hpp"
#include "nodes/all.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdio>
#include <deque>
#include <functional>
#include <set>
#include <tuple>
#include <unordered_map>
#include <utility>

namespace venn {
namespace blueprint_detail {

[[noreturn]] void fail(std::string message) {
    throw std::invalid_argument(std::move(message));
}

std::string display(const nlohmann::json& value) {
    if (value.is_string()) return value.get<std::string>();
    if (value.is_null()) return "None";
    if (value.is_boolean()) return value.get<bool>() ? "True" : "False";
    return value.dump();
}

std::string repr(const nlohmann::json& value) {
    if (value.is_string()) return "'" + value.get<std::string>() + "'";
    return display(value);
}

void checkObject(const nlohmann::json& value, const std::string& where) {
    if (!value.is_object()) fail(where + ": esperado um objeto");
}

void checkFields(const nlohmann::json& value, const std::string& where,
                 std::initializer_list<std::string_view> required,
                 std::initializer_list<std::string_view> optional) {
    if (!value.is_object()) fail(where + ": esperado um objeto");
    auto listed = [&](std::string_view key) {
        for (auto item : required)
            if (item == key) return true;
        for (auto item : optional)
            if (item == key) return true;
        return false;
    };
    for (const auto& [key, item] : value.items()) {
        (void)item;
        if (!listed(key)) {
            std::string message = where + ": campos esperados: ";
            bool first = true;
            for (auto item : required) {
                if (!first) message += ", ";
                message += item;
                first = false;
            }
            if (optional.size()) {
                message += " (opcionais: ";
                first = true;
                for (auto item : optional) {
                    if (!first) message += ", ";
                    message += item;
                    first = false;
                }
                message += ')';
            }
            fail(message);
        }
    }
    for (auto key : required) {
        if (!value.contains(key)) {
            std::string message = where + ": campos esperados: ";
            bool first = true;
            for (auto item : required) {
                if (!first) message += ", ";
                message += item;
                first = false;
            }
            if (optional.size()) {
                message += " (opcionais: ";
                first = true;
                for (auto item : optional) {
                    if (!first) message += ", ";
                    message += item;
                    first = false;
                }
                message += ')';
            }
            fail(message);
        }
    }
}

std::string requireId(const nlohmann::json& value, const std::string& where) {
    if (!value.is_string() || value.get_ref<const std::string&>().empty())
        fail(where + ": esperado um ID não vazio");
    return value.get_ref<const std::string&>();
}

double numberLiteral(const nlohmann::json& value, const std::string& where) {
    if (value.is_boolean() || !value.is_number()) fail(where + ": esperado um número");
    const double number = value.get<double>();
    if (!std::isfinite(number)) fail(where + ": NaN e infinito não são aceitos");
    return number;
}

std::string_view typeName(PinType type) {
    switch (type) {
    case PinType::Exec: return "exec";
    case PinType::Number: return "number";
    case PinType::Bool: return "bool";
    case PinType::Text: return "text";
    case PinType::Variable: return "variavel";
    case PinType::Light: return "light";
    case PinType::Asset: return "asset";
    case PinType::Npc: return "npc";
    case PinType::Lugar: return "lugar";
    case PinType::Target: return "alvo";
    }
    return "?";
}

bool parseType(std::string_view text, PinType& out) {
    if (text == "exec") out = PinType::Exec;
    else if (text == "number") out = PinType::Number;
    else if (text == "bool") out = PinType::Bool;
    else if (text == "text") out = PinType::Text;
    else if (text == "variavel") out = PinType::Variable;
    else if (text == "light") out = PinType::Light;
    else if (text == "asset") out = PinType::Asset;
    else if (text == "npc") out = PinType::Npc;
    else if (text == "lugar") out = PinType::Lugar;
    else if (text == "alvo") out = PinType::Target;
    else return false;
    return true;
}

struct CatalogEntry {
    std::string_view name, title, group, kind, target, pins;
};

struct PinRule {
    std::string_view node, pin, rule;
};

constexpr CatalogEntry catalogEntries[] = {
#define VENN_BLUEPRINT_NODE(id, title, group, kind, target, pins, description) \
    {id, title, group, #kind, target, pins},
#define VENN_BLUEPRINT_PIN(node, pin, rule)
#include "blueprint.inc"
#include "nodes.inc"
#undef VENN_BLUEPRINT_PIN
#undef VENN_BLUEPRINT_NODE
};

constexpr PinRule pinRules[] = {
#define VENN_BLUEPRINT_NODE(id, title, group, kind, target, pins, description)
#define VENN_BLUEPRINT_PIN(node, pin, rule) {node, pin, rule},
#include "blueprint.inc"
#include "nodes.inc"
#undef VENN_BLUEPRINT_PIN
#undef VENN_BLUEPRINT_NODE
};

std::vector<PinSpec> parsePins(std::string_view text, std::string_view where) {
    std::vector<PinSpec> pins;
    if (text.empty()) return pins;
    std::size_t start = 0;
    while (start <= text.size()) {
        auto comma = text.find(',', start);
        auto item = text.substr(start, comma == std::string_view::npos ? text.size() - start : comma - start);
        if (!item.empty()) {
            auto colon = item.find(':');
            if (colon == std::string_view::npos || colon == 0)
                fail("Catálogo de blueprints: pino inválido em " + std::string(where) + ": " + std::string(item));
            auto name = item.substr(0, colon);
            auto typeText = item.substr(colon + 1);
            bool required = false;
            if (!typeText.empty() && typeText.back() == '!') {
                required = true;
                typeText.remove_suffix(1);
            }
            PinSpec pin;
            pin.name = name;
            pin.required = required;
            if (!parseType(typeText, pin.type))
                fail("Catálogo de blueprints: tipo inválido em " + std::string(where) + ": " + std::string(item));
            for (const auto& old : pins)
                if (old.name == pin.name)
                    fail("Catálogo de blueprints: pino repetido em " + std::string(where) + ": " + std::string(name));
            pins.push_back(pin);
        }
        if (comma == std::string_view::npos) break;
        start = comma + 1;
    }
    return pins;
}

// Operação de nodes/ para o nome do nó, se ele tiver uma.
void (*runFor(std::string_view name))(NodeCall&) {
    for (const auto table : nodeTables)
        for (const NodeEntry& entry : table())
            if (entry.id == name) return entry.run;
    return nullptr;
}

void applyRule(NodeSpec& spec, const PinRule& rule) {
    const std::string where = "Catálogo de blueprints: " + std::string(rule.node) + "." + std::string(rule.pin);
    constexpr std::string_view mark = "opções: ";
    std::vector<std::string_view> options;
    if (rule.rule.starts_with(mark)) {
        for (std::string_view left = rule.rule.substr(mark.size()); !left.empty();) {
            const auto comma = left.find(", ");
            options.push_back(left.substr(0, comma));
            left = comma == std::string_view::npos ? std::string_view{} : left.substr(comma + 2);
        }
    }
    if (rule.pin == "operacao") {
        if (options.empty()) fail(where + ": esperada a lista de opções");
        spec.operations = std::move(options);
        return;
    }
    const auto pin = std::ranges::find(spec.inputs, rule.pin, &PinSpec::name);
    if (pin == spec.inputs.end()) fail(where + ": pino inexistente");
    if (rule.rule == "ações") return; // Os IDs são do jogo; quem confere é a autoria.
    if (rule.rule == "texto não vazio" && pin->type == PinType::Text) {
        pin->nonempty = true;
        return;
    }
    if (!options.empty()) {
        pin->options = std::move(options);
        return;
    }
    const auto dots = rule.rule.find("..");
    const auto number = [&](std::string_view text, double& out) {
        const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), out);
        return error == std::errc{} && end == text.data() + text.size();
    };
    if (dots == std::string_view::npos || !number(rule.rule.substr(0, dots), pin->low) ||
        !number(rule.rule.substr(dots + 2), pin->high))
        fail(where + ": regra malformada: " + std::string(rule.rule));
    pin->limited = true;
}

std::vector<NodeSpec> readCatalog() {
    std::vector<NodeSpec> specs;
    for (const auto& entry : catalogEntries) {
        NodeSpec spec{entry.name, entry.title, entry.group, entry.kind, entry.target, {}, {}, {}, runFor(entry.name)};
        const std::string name(spec.name);
        if (spec.kind != "event" && spec.kind != "action" && spec.kind != "flow" && spec.kind != "value")
            fail("Catálogo de blueprints: tipo de nó inválido: " + name);
        auto bar = entry.pins.find('|');
        if (bar == std::string_view::npos || entry.pins.find('|', bar + 1) != std::string_view::npos)
            fail("Catálogo de blueprints: pinos mal formados: " + name);
        spec.inputs = parsePins(entry.pins.substr(0, bar), spec.name);
        spec.outputs = parsePins(entry.pins.substr(bar + 1), spec.name);
        const auto flows = std::ranges::count(spec.outputs, PinType::Exec, &PinSpec::type);
        if (static_cast<std::size_t>(flows) > kMaxExits)
            fail("Catálogo de blueprints: mais de " + std::to_string(kMaxExits) + " saídas de execução em " + name);
        // Uma chamada leva até 8 entradas (NodeCall::Frame) e um fato até 5 saídas (Signal::out).
        if (spec.outputs.size() - flows > std::tuple_size_v<decltype(Signal::out)> ||
            (spec.run && std::ranges::count_if(spec.inputs, [](const PinSpec& pin) { return pin.type != PinType::Exec; }) > 8))
            fail("Catálogo de blueprints: pinos demais: " + name);
        if (std::ranges::contains(specs, spec.name, &NodeSpec::name))
            fail("Catálogo de blueprints: nó repetido: " + name);
        if (spec.name == "valor.comparar") spec.operations = {"=", "≠", "<", "≤", ">", "≥"};
        specs.push_back(std::move(spec));
    }
    for (const auto& rule : pinRules) {
        const auto found = std::ranges::find(specs, rule.node, &NodeSpec::name);
        if (found == specs.end()) fail("Catálogo de blueprints: nó inexistente: " + std::string(rule.node));
        applyRule(*found, rule);
    }
    return specs;
}

std::span<const NodeSpec> catalog() {
    static const std::vector<NodeSpec> specs = readCatalog();
    return specs;
}

std::string pinProblem(const PinSpec& pin, const Value& value) {
    if (pin.nonempty && value.text.find_first_not_of(" \t\r\n") == std::string_view::npos)
        return std::string(pin.name) + " vazio";
    if (pin.limited && !(value.number >= pin.low && value.number <= pin.high)) {
        char range[64];
        std::snprintf(range, sizeof(range), " fora de %g a %g", pin.low, pin.high);
        return std::string(pin.name) + range;
    }
    if (pin.options.empty() || std::ranges::contains(pin.options, value.text)) return {};
    std::string message = std::string(pin.name) + " não aceita \"" + std::string(value.text) + "\"; use ";
    for (std::size_t i = 0; i < pin.options.size(); ++i) {
        if (i) message += i + 1 == pin.options.size() ? " ou " : ", ";
        message += pin.options[i];
    }
    return message;
}

bool isEvent(Op op) {
    return op == Op::Switch || op == Op::ObjectActivated || op == Op::ObjectReceived ||
        op == Op::Start || op == Op::Interval || op == Op::NpcActivated || op == Op::NpcNear ||
        op == Op::NpcArrived || op == Op::Fact || op == Op::ActionAsked || op == Op::Entered || op == Op::AimChanged ||
        op == Op::ClockReached;
}

bool isValue(Op op) {
    return op == Op::Compare || op == Op::CompareText || op == Op::And || op == Op::Or ||
        op == Op::Not || op == Op::Add || op == Op::ReadVariable || op == Op::NpcDistance ||
        op == Op::NpcWalking || op == Op::CallValue || op == Op::TargetValue || op == Op::TargetPick ||
        op == Op::Calculate;
}

bool isExecutable(Op op) { return !isEvent(op) && !isValue(op); }

Op opFor(const NodeSpec& spec) {
    if (spec.run) return spec.kind == "value" ? Op::CallValue : Op::Call;
    const std::string_view name = spec.name;
    if (name == "interruptor.acionado") return Op::Switch;
    if (name == "objeto.acionado") return Op::ObjectActivated;
    if (name == "objeto.ligado") return Op::ObjectReceived;
    if (name == "evento.inicio") return Op::Start;
    if (name == "evento.intervalo") return Op::Interval;
    if (name == "relogio.chegou") return Op::ClockReached;
    if (name == "objeto.ligar") return Op::Connect;
    if (name == "luz.acender") return Op::LightOn;
    if (name == "luz.apagar") return Op::LightOff;
    if (name == "luz.alternar") return Op::LightToggle;
    if (name == "fluxo.condicao") return Op::Condition;
    if (name == "fluxo.sequencia") return Op::Sequence;
    if (name == "fluxo.esperar") return Op::Wait;
    if (name == "fluxo.enquanto") return Op::While;
    if (name == "fluxo.uma_vez") return Op::Once;
    if (name == "valor.comparar") return Op::Compare;
    if (name == "valor.comparar_texto") return Op::CompareText;
    if (name == "valor.e") return Op::And;
    if (name == "valor.ou") return Op::Or;
    if (name == "valor.nao") return Op::Not;
    if (name == "valor.somar") return Op::Add;
    if (name == "variavel.ler") return Op::ReadVariable;
    if (name == "variavel.gravar") return Op::WriteVariable;
    if (name == "npc.acionado") return Op::NpcActivated;
    if (name == "npc.perto") return Op::NpcNear;
    if (name == "npc.chegou") return Op::NpcArrived;
    if (name == "npc.andar") return Op::NpcWalk;
    if (name == "npc.parar") return Op::NpcStop;
    if (name == "npc.olhar") return Op::NpcFace;
    if (name == "npc.olhar_jogador") return Op::NpcFacePlayer;
    if (name == "npc.animar") return Op::NpcAnimate;
    if (name == "npc.derrubar") return Op::NpcFall;
    if (name == "npc.expressao") return Op::NpcMood;
    if (name == "npc.gesto") return Op::NpcGesture;
    if (name == "npc.movimento") return Op::NpcMovement;
    if (name == "animacao.tocar") return Op::AnimationPlay;
    if (name == "animacao.parar") return Op::AnimationStop;
    if (name == "animacao.aguardar") return Op::AnimationWait;
    if (name == "animacao.parametro") return Op::AnimationParameter;
    if (name == "animacao.gatilho") return Op::AnimationTrigger;
    if (name == "animacao.estado") return Op::AnimationState;
    if (name == "animacao.peso") return Op::AnimationWeight;
    if (name == "animacao.controlador") return Op::AnimationController;
    if (name == "npc.falar") return Op::NpcSpeak;
    if (name == "npc.distancia") return Op::NpcDistance;
    if (name == "npc.andando") return Op::NpcWalking;
    if (name == "npc.marcar") return Op::NpcMark;
    if (name == "npc.limpar_marcas") return Op::NpcUnmark;
    if (name == "acao.pedida") return Op::ActionAsked;
    if (name == "acao.passar") return Op::ActionPass;
    if (name == "acao.segurar") return Op::ActionHold;
    if (name == "evento.entrou") return Op::Entered;
    if (name == "mira.mudou") return Op::AimChanged;
    if (name == "fluxo.para_cada") return Op::ForEach;
    if (name == "alvo.valor") return Op::TargetValue;
    if (name == "alvo.gravar") return Op::TargetStore;
    if (name == "alvo.prazo") return Op::TargetDeadline;
    if (name == "alvo.escolher") return Op::TargetPick;
    if (name == "valor.calcular") return Op::Calculate;
    if (spec.kind == "event") return Op::Fact;
    fail("Catálogo de blueprints: nó sem operação: " + std::string(name));
}

std::string_view intern(Strings& table, std::string_view text) {
    const auto found = std::ranges::find(table, text);
    return found != table.end() ? *found : table.emplace_back(text);
}

Value parseLiteral(const nlohmann::json& value, PinType type, const std::string& where, Strings& strings) {
    Value out;
    switch (type) {
    case PinType::Number:
        out.number = numberLiteral(value, where);
        return out;
    case PinType::Bool:
        if (!value.is_boolean()) fail(where + ": valor incompatível com o tipo bool");
        out.boolean = value.get<bool>();
        return out;
    case PinType::Text:
        if (!value.is_string()) fail(where + ": valor incompatível com o tipo text");
        out.text = intern(strings, value.get_ref<const std::string&>());
        return out;
    default:
        fail(where + ": tipo não aceita literal");
    }
}

std::uint64_t fnv1a(std::string_view text) {
    std::uint64_t hash = 14695981039346656037ull;
    for (unsigned char c : text) {
        hash ^= c;
        hash *= 1099511628211ull;
    }
    return hash;
}

std::string hex64(std::uint64_t value) {
    char buffer[17];
    std::snprintf(buffer, sizeof(buffer), "%016llx", static_cast<unsigned long long>(value));
    return buffer;
}

bool validPose(std::string_view name) {
#define VENN_POSE(label, id) if (name == label) return true;
#include "../catalog/poses.inc"
#undef VENN_POSE
    return false;
}

bool validGesture(std::string_view name) {
#define VENN_GESTURE(label, id) if (name == label) return true;
#include "../catalog/gestures.inc"
#undef VENN_GESTURE
    return false;
}

bool validMood(std::string_view name) {
#define VENN_MOOD(label, id) if (name == label) return true;
#include "../catalog/moods.inc"
#undef VENN_MOOD
    return false;
}

bool isReference(PinType type) {
    return type == PinType::Light || type == PinType::Asset || type == PinType::Npc || type == PinType::Lugar ||
        type == PinType::Target;
}

// Posição da saída `index` entre as do mesmo tipo: as `exec` e as de valor contam separadas.
std::size_t pinOrder(const NodeSpec& spec, std::size_t index) {
    const bool flow = spec.outputs[index].type == PinType::Exec;
    return std::ranges::count_if(spec.outputs.begin(), spec.outputs.begin() + index,
                                 [&](const PinSpec& pin) { return (pin.type == PinType::Exec) == flow; });
}

std::uint32_t valueSlot(const NodeSpec& spec, std::size_t pinIndex) {
    std::uint32_t slot = 0;
    for (std::size_t i = 0; i < pinIndex; ++i) {
        if (i >= spec.inputs.size()) break;
        if (spec.inputs[i].type != PinType::Exec) ++slot;
    }
    return slot;
}

// Problema de um valor de pino de marca; vazio se serve. As faixas são as de markOf.
std::string markPinProblem(std::string_view pin, const Value& value) {
    if (pin == "tipo" || pin == "parte" || pin == "lado") {
        const std::string name(value.text);
        if (pin == "tipo" && !markKindNamed(name)) return "tipo de marca inexistente: " + name;
        if (pin == "parte" && !bodyPartNamed(name)) return "parte do corpo inexistente: " + name;
        if (pin == "lado" && !bodySideNamed(name)) return "lado do corpo inexistente: " + name;
        return {};
    }
    if (pin == "raio") {
        if (!(value.number >= leastMarkRadius && value.number <= mostMarkRadius)) return "raio fora de 0,01 a 0,4 m";
        return {};
    }
    if (!(value.number >= 0 && value.number <= 1)) return std::string(pin) + " fora de 0 a 1";
    return {};
}

// Põe no campo da marca o valor já validado do pino `slot`, na ordem de MarkPins.
void setMarkPin(Mark& mark, std::uint32_t slot, const Value& value) {
    switch (slot) {
    case 1: mark.kind = *markKindNamed(value.text); break;
    case 2: mark.part = *bodyPartNamed(value.text); break;
    case 3: mark.side = *bodySideNamed(value.text); break;
    case 4: mark.along = static_cast<float>(value.number); break;
    case 5: mark.radius = static_cast<float>(value.number); break;
    case 6: mark.amount = static_cast<float>(value.number); break;
    case 7: mark.age = static_cast<float>(value.number); break;
    }
}

// Põe a marca no corpo: troca a de mesmo tipo, parte e lado no mesmo lugar; com a lista cheia, sai a mais antiga.
void placeMark(MarkList& marks, const Mark& mark) {
    for (std::size_t i = 0; i < marks.size(); ++i) {
        Mark& old = marks[i];
        if (old.kind == mark.kind && old.part == mark.part && old.side == mark.side &&
            std::abs(old.along - mark.along) < .05f) {
            old = mark;
            return;
        }
    }
    if (marks.size() == MaxMarks) marks.erase(0);
    marks.add(mark);
}

// Lista de marcas de um campo do NPC; o erro sai com o caminho do campo.
MarkList marksAt(const nlohmann::json& value, const std::string& where) {
    try {
        return marksOf(value);
    } catch (const std::exception& error) {
        fail(where + ": " + error.what());
    }
}

std::size_t findPin(const std::vector<PinSpec>& pins, std::string_view name) {
    for (std::size_t i = 0; i < pins.size(); ++i)
        if (pins[i].name == name) return i;
    return static_cast<std::size_t>(-1);
}

std::size_t findVariable(const Program& prog, std::string_view name) {
    for (std::size_t i = 0; i < prog.variables.size(); ++i)
        if (prog.variables[i].name == name) return i;
    return static_cast<std::size_t>(-1);
}

std::size_t findParameter(const Program& prog, std::string_view name) {
    for (std::size_t i = 0; i < prog.parameters.size(); ++i)
        if (prog.parameters[i].name == name) return i;
    return static_cast<std::size_t>(-1);
}

PinType resolvedPinType(const Program& prog, std::uint32_t nodeIndex, PinType declared) {
    if (declared != PinType::Variable) return declared;
    const Node& node = prog.nodes[nodeIndex];
    if (node.variable >= prog.variables.size()) fail("Blueprint " + prog.name + ": variável de nó inválida");
    return prog.variables[node.variable].type;
}

std::uint64_t semanticFingerprint(const nlohmann::json& graph) {
    nlohmann::json copy = graph;
    for (auto& node : copy["nodes"]) {
        if (node.is_object()) {
            node.erase("x");
            node.erase("y");
        }
    }
    return fnv1a(copy.dump());
}

void computeStackCapacity(Program& prog, const std::string& where) {
    const std::uint64_t cap = Machine::kMaxSteps;
    std::vector<std::uint64_t> depth(prog.nodes.size(), 0);
    std::vector<std::uint8_t> queued(prog.nodes.size(), 0);
    std::deque<std::uint32_t> queue;
    std::uint64_t maxDepth = 1;
    auto seed = [&](std::uint32_t node, std::uint64_t value) {
        if (node >= prog.nodes.size()) return;
        if (value > cap)
            fail(where + ", nó " + prog.ids[node] + ": continuações de execução sem limite");
        if (value > depth[node]) {
            depth[node] = value;
            if (value > maxDepth) maxDepth = value;
            if (!queued[node]) {
                queued[node] = 1;
                queue.push_back(node);
            }
        }
    };
    for (const auto& event : prog.events) seed(event.node, 1);
    while (!queue.empty()) {
        const std::uint32_t index = queue.front();
        queue.pop_front();
        queued[index] = 0;
        const std::uint64_t d = depth[index];
        const Node& node = prog.nodes[index];
        if (node.op == Op::Sequence) {
            const OutRef& first = node.outs[0];
            const OutRef& second = node.outs[1];
            for (std::uint32_t i = 0; i < first.count; ++i)
                seed(prog.targets[first.begin + i], d - 1 + second.count + (first.count - i));
            for (std::uint32_t i = 0; i < second.count; ++i)
                seed(prog.targets[second.begin + i], d - 1 + (second.count - i));
        } else if (node.op == Op::While || node.op == Op::ForEach) {
            const OutRef& body = node.outs[0];
            const OutRef& end = node.outs[1];
            for (std::uint32_t i = 0; i < body.count; ++i)
                seed(prog.targets[body.begin + i], d + (body.count - i));
            for (std::uint32_t i = 0; i < end.count; ++i)
                seed(prog.targets[end.begin + i], d - 1 + (end.count - i));
        } else {
            for (std::uint8_t o = 0; o < node.outCount; ++o) {
                const OutRef& out = node.outs[o];
                for (std::uint32_t i = 0; i < out.count; ++i)
                    seed(prog.targets[out.begin + i], d - 1 + (out.count - i));
            }
        }
    }
    if (maxDepth > cap)
        fail(where + ": continuações de execução sem limite");
    prog.stackCapacity = static_cast<std::uint32_t>(maxDepth ? maxDepth : 1);
}

void computeReachable(Program& prog) {
    prog.reachable.assign(prog.nodes.size(), 0);
    std::vector<std::uint32_t> stack;
    // Os nós de valor que alimentam as entradas também rodam.
    const auto feed = [&](const Node& node) {
        for (std::uint32_t slot = 0; slot < node.valuePins; ++slot)
            if (const Input& input = inputAt(prog, node, slot);
                input.kind == Input::Kind::Link && isValue(prog.nodes[input.source].op)) stack.push_back(input.source);
    };
    for (const auto& event : prog.events) {
        const Node& node = prog.nodes[event.node];
        feed(node);
        for (std::uint32_t i = 0; i < node.outs[0].count; ++i)
            stack.push_back(prog.targets[node.outs[0].begin + i]);
    }
    while (!stack.empty()) {
        const std::uint32_t index = stack.back();
        stack.pop_back();
        if (prog.reachable[index]) continue;
        prog.reachable[index] = 1;
        const Node& node = prog.nodes[index];
        feed(node);
        for (std::uint8_t o = 0; o < node.outCount; ++o) {
            const OutRef& out = node.outs[o];
            for (std::uint32_t i = 0; i < out.count; ++i)
                stack.push_back(prog.targets[out.begin + i]);
        }
    }
}

struct Build {
    const NodeSpec* spec = nullptr;
    std::array<std::vector<std::uint32_t>, kMaxExits> outTargets;
};

Program parseGraph(const nlohmann::json& graph, const std::string& name) {
    const std::string where = "Blueprint " + name;
    checkObject(graph, where);
    if (!graph.contains("formato")) fail(where + ": esperado o formato 2");
    const auto& format = graph["formato"];
    if (!format.is_number() || format.get<double>() != 2.0)
        fail(where + ": formato não suportado: " + display(format));
    checkFields(graph, where, {"formato", "nodes", "edges", "parameters", "variables"});
    if (!graph["nodes"].is_array() || !graph["edges"].is_array())
        fail(where + ": nodes e edges devem ser listas");
    checkObject(graph["parameters"], where + ".parameters");
    checkObject(graph["variables"], where + ".variables");

    Program prog;
    prog.name = name;
    prog.fingerprint = semanticFingerprint(graph);
    for (const auto& [key, value] : graph["parameters"].items()) {
        if (key.empty()) fail(where + ".parameters: esperado um ID não vazio");
        if (!value.is_string()) fail(where + ".parameters." + key + ": tipo de referência desconhecido: " + repr(value));
        const auto& kind = value.get_ref<const std::string&>();
        Parameter parameter;
        parameter.name = key;
        if (kind == "light") parameter.type = PinType::Light;
        else if (kind == "asset") parameter.type = PinType::Asset;
        else if (kind == "npc") parameter.type = PinType::Npc;
        else if (kind == "lugar") parameter.type = PinType::Lugar;
        else if (kind == "alvo") parameter.type = PinType::Target;
        else fail(where + ".parameters." + key + ": tipo de referência desconhecido: " + repr(value));
        prog.parameters.push_back(std::move(parameter));
    }

    for (const auto& [key, value] : graph["variables"].items()) {
        const std::string variableWhere = where + ".variables." + key;
        if (key.empty()) fail(where + ".variables: esperado um ID não vazio");
        checkFields(value, variableWhere, {"tipo", "valor", "ajustavel"}, {"escopo"});
        if (!value["tipo"].is_string())
            fail(variableWhere + ": tipo desconhecido: " + repr(value["tipo"]));
        Variable variable;
        variable.name = key;
        const auto& kind = value["tipo"].get_ref<const std::string&>();
        if (kind == "number") variable.type = PinType::Number;
        else if (kind == "bool") variable.type = PinType::Bool;
        else if (kind == "text") variable.type = PinType::Text;
        else fail(variableWhere + ": tipo desconhecido: " + repr(value["tipo"]));
        variable.initial = parseLiteral(value["valor"], variable.type, variableWhere + ".valor", prog.strings);
        if (!value["ajustavel"].is_boolean())
            fail(variableWhere + ".ajustavel: esperado verdadeiro ou falso");
        variable.adjustable = value["ajustavel"].get<bool>();
        if (value.contains("escopo")) {
            if (value["escopo"] != "partida") fail(variableWhere + ".escopo: esperado \"partida\"");
            if (variable.adjustable) fail(variableWhere + ": variável de partida não pode ser ajustável");
            variable.shared = true;
        }
        prog.variables.push_back(std::move(variable));
    }

    std::unordered_map<std::string, std::uint32_t> nodeIndex;
    std::vector<Build> builds;
    prog.nodes.reserve(graph["nodes"].size());
    prog.ids.reserve(graph["nodes"].size());
    for (std::size_t i = 0; i < graph["nodes"].size(); ++i) {
        const auto& nodeJson = graph["nodes"][i];
        const std::string location = where + ".nodes[" + std::to_string(i) + "]";
        checkFields(nodeJson, location, {"id", "type", "values"}, {"x", "y", "variavel", "operacao"});
        const auto id = requireId(nodeJson["id"], location + ".id");
        const auto type = requireId(nodeJson["type"], location + ".type");
        const auto types = catalog();
        const auto spec = std::ranges::find(types, type, &NodeSpec::name);
        if (spec == types.end()) fail(location + ": tipo de nó desconhecido: " + type);
        if (nodeIndex.contains(id)) fail(where + ", nó " + id + ": ID de nó duplicado");
        const std::string nodeWhere = where + ", nó " + id;
        Node node;
        node.spec = &*spec;
        node.op = opFor(*spec);
        node.outCount = static_cast<std::uint8_t>(std::ranges::count(spec->outputs, PinType::Exec, &PinSpec::type));
        const std::size_t valueCount = valueSlot(*spec, spec->inputs.size());
        if (node.op == Op::ForEach) node.loop = prog.loops++;
        node.extra = static_cast<std::uint32_t>(prog.extraInputs.size());
        node.extraCount = static_cast<std::uint8_t>(valueCount > 2 ? valueCount - 2 : 0);
        node.valuePins = static_cast<std::uint8_t>(valueCount);
        prog.extraInputs.resize(prog.extraInputs.size() + node.extraCount);
        if (nodeJson.contains("x")) numberLiteral(nodeJson["x"], nodeWhere + ".x");
        if (nodeJson.contains("y")) numberLiteral(nodeJson["y"], nodeWhere + ".y");

        bool isVariableNode = node.op == Op::ReadVariable || node.op == Op::WriteVariable;
        if (isVariableNode) {
            if (!nodeJson.contains("variavel") ||
                !nodeJson["variavel"].is_string() ||
                findVariable(prog, nodeJson["variavel"].get_ref<const std::string&>()) == static_cast<std::size_t>(-1))
                fail(nodeWhere + ": variável inexistente: " +
                     (nodeJson.contains("variavel") ? display(nodeJson["variavel"]) : "None"));
            node.variable = static_cast<std::uint32_t>(
                findVariable(prog, nodeJson["variavel"].get_ref<const std::string&>()));
        } else if (nodeJson.contains("variavel")) {
            fail(nodeWhere + ": " + std::string(spec->name) + " não usa variável");
        }

        if (!spec->operations.empty()) {
            const auto chosen = nodeJson.contains("operacao") && nodeJson["operacao"].is_string()
                ? std::ranges::find(spec->operations, nodeJson["operacao"].get_ref<const std::string&>())
                : spec->operations.end();
            if (chosen == spec->operations.end()) {
                std::string message = nodeWhere + ": operação inválida: esperado uma de";
                for (const auto name : spec->operations) message += " " + std::string(name);
                fail(message);
            }
            node.operation = static_cast<std::uint8_t>(chosen - spec->operations.begin());
        } else if (nodeJson.contains("operacao")) {
            fail(nodeWhere + ": " + std::string(spec->name) + " não tem operação");
        }

        node.dataCount = static_cast<std::uint8_t>(spec->outputs.size() - node.outCount);
        auto& kept = isValue(node.op) ? prog.cacheTypes : prog.dataTypes;
        node.data = static_cast<std::uint32_t>(kept.size());
        for (const auto& pin : spec->outputs)
            if (pin.type != PinType::Exec)
                kept.push_back(pin.type == PinType::Variable ? prog.variables[node.variable].type : pin.type);

        // Tipos declarados dos pinos de valor, resolvendo `variavel` pelo tipo da variável do nó.
        for (std::size_t p = 0; p < spec->inputs.size(); ++p) {
            const auto& pin = spec->inputs[p];
            if (pin.type == PinType::Exec) continue;
            const std::uint32_t slot = valueSlot(*spec, p);
            Input& input = inputAt(prog, node, slot);
            input.spec = &pin;
            input.type = pin.type == PinType::Variable
                             ? prog.variables[node.variable].type
                             : pin.type;
        }

        checkObject(nodeJson["values"], nodeWhere + ".values");
        for (const auto& [pinName, value] : nodeJson["values"].items()) {
            const auto pinIndex = findPin(spec->inputs, pinName);
            if (pinIndex == static_cast<std::size_t>(-1))
                fail(nodeWhere + ".values: pino inexistente: " + pinName);
            const auto& pin = spec->inputs[pinIndex];
            const std::string valueWhere = nodeWhere + ".values." + pinName;
            if (pin.type == PinType::Exec || pin.type == PinType::Variable)
                fail(valueWhere + ": pino " + std::string(typeName(pin.type)) + " não recebe valor");
            const std::uint32_t slot = valueSlot(*spec, pinIndex);
            Input& input = inputAt(prog, node, slot);
            if (isReference(pin.type)) {
                if (!value.is_string())
                    fail(valueWhere + ": parâmetro inexistente ou de tipo errado: " + display(value));
                const auto& paramName = value.get_ref<const std::string&>();
                std::size_t paramIndex = static_cast<std::size_t>(-1);
                for (std::size_t p = 0; p < prog.parameters.size(); ++p)
                    if (prog.parameters[p].name == paramName &&
                        (pin.type == PinType::Target || prog.parameters[p].type == pin.type)) {
                        paramIndex = p;
                        break;
                    }
                if (paramIndex == static_cast<std::size_t>(-1))
                    fail(valueWhere + ": parâmetro inexistente ou de tipo errado: " + display(value));
                input.kind = Input::Kind::Parameter;
                input.source = static_cast<std::uint32_t>(paramIndex);
            } else {
                input.kind = Input::Kind::Literal;
                input.literal = parseLiteral(value, pin.type, valueWhere, prog.strings);
                if (const auto problem = pinProblem(pin, input.literal); !problem.empty())
                    fail(nodeWhere + ": " + problem);
                if (spec->name == "fluxo.esperar" && pinName == "segundos" && input.literal.number < 0)
                    fail(nodeWhere + ": espera negativa");
                if (spec->name == "evento.intervalo" && pinName == "segundos" && input.literal.number <= 0)
                    fail(nodeWhere + ": intervalo ≤ 0");
                if (node.op == Op::NpcAnimate && pinName == "pose" &&
                    !validPose(input.literal.text))
                    fail(nodeWhere + ": pose inexistente: " + std::string(input.literal.text));
                if (node.op == Op::NpcMood && pinName == "humor" && !validMood(input.literal.text))
                    fail(nodeWhere + ": expressão inexistente: " + std::string(input.literal.text));
                if (node.op == Op::NpcGesture && pinName == "gesto" && !validGesture(input.literal.text))
                    fail(nodeWhere + ": gesto inexistente: " + std::string(input.literal.text));
                if (node.op == Op::NpcMovement && pinName == "estado" && input.literal.text.empty())
                    fail(nodeWhere + ": estado de movimento vazio");
                if (node.op == Op::NpcFall && pinName == "forca" && !validForce(input.literal.number))
                    fail(nodeWhere + ": força de queda fora de 0 a 300 N·s");
                if (node.op == Op::NpcMark || node.op == Op::NpcUnmark) {
                    const std::string problem = markPinProblem(pinName, input.literal);
                    if (!problem.empty()) fail(nodeWhere + ": " + problem);
                }
            }
        }
        nodeIndex.emplace(id, static_cast<std::uint32_t>(i));
        prog.nodes.push_back(node);
        prog.ids.push_back(id);
        builds.push_back({&*spec, {}});
    }

    for (std::uint32_t i = 0; i < prog.nodes.size(); ++i) {
        Node& node = prog.nodes[i];
        if (isEvent(node.op)) {
            const NodeSpec* spec = builds[i].spec;
            EventInfo info;
            info.node = i;
            info.op = node.op;
            info.target = spec->target;
            info.event = static_cast<EventId>(spec - catalog().data());
            for (std::size_t p = 0; p < spec->inputs.size(); ++p) {
                const auto& pin = spec->inputs[p];
                if (pin.type == PinType::Npc && spec->name.starts_with("animacao."))
                    info.animatedNpc = static_cast<int>(valueSlot(*spec, p));
                if (pin.type != PinType::Text) continue;
                if (pin.name == "grupo") info.group = static_cast<int>(valueSlot(*spec, p));
                else if (info.filter < 0) info.filter = static_cast<int>(valueSlot(*spec, p));
            }
            node.wire = static_cast<std::uint32_t>(prog.events.size());
            prog.events.push_back(info);
            prog.hasEvent = true;
            if (node.op == Op::ObjectReceived) prog.hasReceived = true;
            if (node.op == Op::Switch || node.op == Op::ObjectActivated || node.op == Op::NpcActivated)
                prog.hasPlayer = true;
        }
        if (node.op == Op::Once) {
            node.once = static_cast<std::uint32_t>(prog.onceNodes.size());
            prog.onceNodes.push_back(i);
        }
    }

    std::set<std::tuple<std::uint32_t, std::size_t, std::uint32_t, std::size_t>> pairs;
    std::vector<std::vector<std::uint8_t>> linked(prog.nodes.size());
    std::vector<std::vector<std::uint32_t>> valueSources(prog.nodes.size());
    for (std::uint32_t i = 0; i < prog.nodes.size(); ++i)
        linked[i].assign(builds[i].spec->inputs.size(), 0);

    auto parseEndpoint = [&](const nlohmann::json& endpoint, const std::string& location) {
        const auto& text = requireId(endpoint, location);
        auto dot = text.rfind('.');
        std::pair<std::string, std::string> result;
        if (dot == std::string::npos) {
            result = {"", ""};
        } else {
            result = {text.substr(0, dot), text.substr(dot + 1)};
        }
        if (result.first.empty() || result.second.empty())
            fail(location + ": ligação deve ser \"nó.pino\": " + text);
        return result;
    };

    for (std::size_t e = 0; e < graph["edges"].size(); ++e) {
        const std::string edgeWhere = where + ".edges[" + std::to_string(e) + "]";
        const auto& edge = graph["edges"][e];
        if (!edge.is_array() || edge.size() != 2)
            fail(edgeWhere + ": esperados dois pinos [origem, destino]");
        auto [sourceNode, sourcePin] = parseEndpoint(edge[0], edgeWhere);
        auto [targetNode, targetPin] = parseEndpoint(edge[1], edgeWhere);
        auto sourceIt = nodeIndex.find(sourceNode);
        if (sourceIt == nodeIndex.end())
            fail(where + ", nó " + sourceNode + ": nó inexistente");
        auto targetIt = nodeIndex.find(targetNode);
        if (targetIt == nodeIndex.end())
            fail(where + ", nó " + targetNode + ": nó inexistente");
        const std::uint32_t s = sourceIt->second;
        const std::uint32_t t = targetIt->second;
        const NodeSpec& sourceSpec = *builds[s].spec;
        const NodeSpec& targetSpec = *builds[t].spec;
        const std::size_t sp = findPin(sourceSpec.outputs, sourcePin);
        if (sp == static_cast<std::size_t>(-1)) {
            if (findPin(sourceSpec.inputs, sourcePin) != static_cast<std::size_t>(-1))
                fail(where + ", nó " + sourceNode + ": sentido errado: " + sourcePin + " não é saída");
            fail(where + ", nó " + sourceNode + ": pino inexistente: " + sourcePin);
        }
        const std::size_t tp = findPin(targetSpec.inputs, targetPin);
        if (tp == static_cast<std::size_t>(-1)) {
            if (findPin(targetSpec.outputs, targetPin) != static_cast<std::size_t>(-1))
                fail(where + ", nó " + targetNode + ": sentido errado: " + targetPin + " não é entrada");
            fail(where + ", nó " + targetNode + ": pino inexistente: " + targetPin);
        }
        const PinType st = resolvedPinType(prog, s, sourceSpec.outputs[sp].type);
        const PinType tt = resolvedPinType(prog, t, targetSpec.inputs[tp].type);
        if (st == PinType::Exec || tt == PinType::Exec) {
            if (st != tt) fail(where + ", nó " + sourceNode + ": exec não liga a valor");
        } else if (st != tt && !(st == PinType::Target && isReference(tt))) {
            fail(where + ", nó " + targetNode + ": tipos incompatíveis: " +
                 std::string(typeName(st)) + " não liga a " + std::string(typeName(tt)));
        }
        if (!pairs.emplace(s, sp, t, tp).second)
            fail(where + ", nó " + targetNode + ": aresta duplicada");
        if (tt != PinType::Exec) {
            if (linked[t][tp])
                fail(where + ", nó " + targetNode + ": segunda ligação na entrada de valor " + targetPin);
            linked[t][tp] = 1;
            // Saída de evento, ação ou fluxo já está guardada no fio: só nó de valor pode dar a volta.
            if (isValue(prog.nodes[s].op) || s == t) valueSources[t].push_back(s);
            const std::uint32_t slot = valueSlot(targetSpec, tp);
            Input& input = inputAt(prog, prog.nodes[t], slot);
            input.kind = Input::Kind::Link;
            input.type = tt;
            input.source = s;
            input.pin = static_cast<std::uint8_t>(pinOrder(sourceSpec, sp));
        } else {
            linked[t][tp] = 1;
            builds[s].outTargets[pinOrder(sourceSpec, sp)].push_back(t);
        }
    }

    for (std::uint32_t i = 0; i < prog.nodes.size(); ++i) {
        const NodeSpec& spec = *builds[i].spec;
        if (prog.nodes[i].op == Op::AnimationParameter) {
            const auto filled = [&](std::string_view name) {
                return inputAt(prog, prog.nodes[i], valueSlot(spec, findPin(spec.inputs, name))).kind != Input::Kind::None;
            };
            if (filled("numero") == filled("sim"))
                fail(where + ", nó " + prog.ids[i] + ": preencha só numero ou só sim");
        }
        for (std::size_t p = 0; p < spec.inputs.size(); ++p) {
            const auto& pin = spec.inputs[p];
            if (!pin.required) continue;
            bool present = linked[i][p] != 0;
            if (!present) {
                for (const auto& [key, value] : graph["nodes"][i]["values"].items()) {
                    (void)value;
                    if (key == pin.name) present = true;
                }
            }
            if (!present)
                fail(where + ", nó " + prog.ids[i] + ": entrada obrigatória vazia: " + std::string(pin.name));
        }
    }

    std::vector<std::uint8_t> done(prog.nodes.size(), 0);
    std::vector<std::uint32_t> path;
    std::function<void(std::uint32_t)> visit = [&](std::uint32_t id) {
        auto found = std::find(path.begin(), path.end(), id);
        if (found != path.end()) {
            std::string message = where + ", nó " + prog.ids[id] + ": ciclo de valores: ";
            for (auto it = found; it != path.end(); ++it)
                message += prog.ids[*it] + " → ";
            message += prog.ids[id];
            fail(message);
        }
        if (done[id]) return;
        path.push_back(id);
        for (std::uint32_t source : valueSources[id]) visit(source);
        path.pop_back();
        done[id] = 1;
    };
    for (std::uint32_t i = 0; i < prog.nodes.size(); ++i) visit(i);

    prog.targets.clear();
    for (std::uint32_t i = 0; i < prog.nodes.size(); ++i) {
        Node& node = prog.nodes[i];
        for (std::uint8_t o = 0; o < node.outCount; ++o) {
            OutRef& out = node.outs[o];
            out.begin = static_cast<std::uint32_t>(prog.targets.size());
            for (std::uint32_t target : builds[i].outTargets[o]) prog.targets.push_back(target);
            out.count = static_cast<std::uint32_t>(prog.targets.size()) - out.begin;
        }
    }

    computeStackCapacity(prog, where);
    computeReachable(prog);

    // Só grafos com o fio antigo precisam de índices para conferir a migração.
    const auto& edges = graph["edges"];
    const auto endpoint = [](const nlohmann::json& value) -> std::string_view {
        return value.get_ref<const std::string&>();
    };
    const auto split = [](std::string_view text) {
        const auto dot = text.rfind('.');
        return std::pair{text.substr(0, dot), text.substr(dot + 1)};
    };
    const auto isLegacy = [&](const nlohmann::json& edge) {
        const auto [id, pin] = split(endpoint(edge[0]));
        return pin == "alvo" && prog.nodes[nodeIndex.at(std::string(id))].spec->name == "criatura.percebeu";
    };
    if (std::any_of(edges.begin(), edges.end(), isLegacy)) {
        using Edge = const nlohmann::json*;
        std::unordered_map<std::string_view, std::vector<Edge>> incoming, outgoing;
        for (const auto& edge : edges) {
            incoming[endpoint(edge[1])].push_back(&edge);
            outgoing[split(endpoint(edge[0])).first].push_back(&edge);
        }
        const auto singleInput = [&](const std::string& pin) -> Edge {
            const auto found = incoming.find(pin);
            return found != incoming.end() && found->second.size() == 1 ? found->second.front() : nullptr;
        };
        for (const auto& edge : edges) {
            if (!isLegacy(edge)) continue;
            const auto eventId = split(endpoint(edge[0])).first;
            const auto [compareId, comparePin] = split(endpoint(edge[1]));
            const auto eventIndex = nodeIndex.at(std::string(eventId));
            const auto compareIndex = nodeIndex.at(std::string(compareId));
            const Node& compare = prog.nodes[compareIndex];
            const auto& values = graph["nodes"][compareIndex]["values"];
            bool valid = compare.spec->name == "alvo.igual" && (comparePin == "a" || comparePin == "b") &&
                         !values.contains("a") && !values.contains("b");
            if (valid) {
                const std::string other = std::string(compareId) + (comparePin == "a" ? ".b" : ".a");
                const Edge playerEdge = singleInput(other);
                valid = playerEdge != nullptr;
                if (valid) {
                    const auto [playerId, playerPin] = split(endpoint((*playerEdge)[0]));
                    valid = playerPin == "jogador" &&
                            prog.nodes[nodeIndex.at(std::string(playerId))].spec->name == "jogador.quem";
                }
            }
            const auto output = outgoing.find(compareId);
            valid = valid && output != outgoing.end() && output->second.size() == 1;
            std::uint32_t conditionIndex = 0;
            if (valid) {
                const Edge result = output->second.front();
                const auto resultPin = split(endpoint((*result)[0])).second;
                const auto [conditionId, conditionPin] = split(endpoint((*result)[1]));
                conditionIndex = nodeIndex.at(std::string(conditionId));
                const Node& condition = prog.nodes[conditionIndex];
                const Edge execution = singleInput(std::string(conditionId) + ".entrada");
                valid = resultPin == "resultado" && conditionPin == "teste" &&
                        condition.spec->name == "fluxo.condicao" &&
                        !graph["nodes"][conditionIndex]["values"].contains("teste") &&
                        execution && endpoint((*execution)[0]) == std::string(eventId) + ".saida";
            }
            if (!valid)
                fail(where + ": " + std::string(endpoint(edge[0])) + " → " + std::string(endpoint(edge[1])) +
                     ": o alvo percebido não é uma entidade viva; ligue ponto para posição ou viu_jogador para identidade visual");
            Node& condition = prog.nodes[conditionIndex];
            Input& test = inputAt(prog, condition, valueSlot(*condition.spec, findPin(condition.spec->inputs, "teste")));
            const NodeSpec& eventSpec = *prog.nodes[eventIndex].spec;
            test.source = eventIndex;
            test.pin = static_cast<std::uint8_t>(pinOrder(eventSpec, findPin(eventSpec.outputs, "viu_jogador")));
        }
    }
    return prog;
}

glm::vec3 readPoint(const nlohmann::json& value, const std::string& where) {
    if (!value.is_array() || value.size() != 3) fail(where + ": esperado [x, y, z]");
    return {static_cast<float>(numberLiteral(value[0], where)),
            static_cast<float>(numberLiteral(value[1], where)),
            static_cast<float>(numberLiteral(value[2], where))};
}

void parseNpcs(const nlohmann::json& data, std::vector<NpcDef>& out) {
    auto it = data.find("npcs");
    if (it == data.end()) return;
    if (!it->is_object()) fail("Blueprints.npcs: esperado um objeto");
    for (const auto& [id, item] : it->items()) {
        const std::string where = "Blueprints.npcs." + id;
        if (id.empty()) fail("Blueprints.npcs: esperado um ID não vazio");
        checkObject(item, where);
        checkFields(item, where, {"position"},
                    {"name", "yaw", "height", "radius", "voice_actor", "pose", "speed", "push_yaw", "push_force",
                     "falas", "marks", "movimentos"});
        NpcDef def;
        def.id = id;
        if (item.contains("name")) {
            if (!item["name"].is_string()) fail(where + ".name: esperado texto");
            def.name = item["name"].get<std::string>();
        }
        if (item.contains("movimentos")) {
            if (!item["movimentos"].is_array()) fail(where + ".movimentos: esperado uma lista");
            for (const auto& state : item["movimentos"]) {
                if (!state.is_string()) fail(where + ".movimentos: esperado texto");
                def.movements.push_back(state.get<std::string>());
            }
        }
        def.feet = readPoint(item["position"], where + ".position");
        if (item.contains("yaw")) def.yaw = static_cast<float>(numberLiteral(item["yaw"], where + ".yaw"));
        if (item.contains("height")) def.height = static_cast<float>(numberLiteral(item["height"], where + ".height"));
        if (item.contains("radius")) def.radius = static_cast<float>(numberLiteral(item["radius"], where + ".radius"));
        if (item.contains("speed")) def.speed = static_cast<float>(numberLiteral(item["speed"], where + ".speed"));
        if (item.contains("marks")) def.marks = marksAt(item["marks"], where + ".marks");
        if (def.height <= 0 || def.radius <= 0 || def.speed <= 0)
            fail(where + ": altura, raio e velocidade precisam ser positivos");
        if (item.contains("push_yaw")) {
            def.pushYaw = static_cast<float>(numberLiteral(item["push_yaw"], where + ".push_yaw"));
            if (!(def.pushYaw >= -180 && def.pushYaw <= 180)) fail(where + ".push_yaw: giro fora de -180 a 180 graus");
        }
        if (item.contains("push_force")) {
            const double force = numberLiteral(item["push_force"], where + ".push_force");
            if (!validForce(force)) fail(where + ".push_force: força fora de 0 a 300 N·s");
            def.pushForce = static_cast<float>(force);
        }
        if (item.contains("pose")) {
            if (!item["pose"].is_string() || !validPose(item["pose"].get_ref<const std::string&>()))
                fail(where + ".pose: pose inexistente");
            def.pose = item["pose"].get<std::string>();
        }
        if (item.contains("voice_actor")) {
            const auto& voice = item["voice_actor"];
            if (!voice.is_number_integer() || voice.get<long long>() < 0) fail(where + ".voice_actor: esperado um inteiro não negativo");
            def.voice = voice.get<int>();
        }
        if (item.contains("falas")) {
            if (!item["falas"].is_array()) fail(where + ".falas: esperado uma lista");
            std::set<std::string> ids;
            for (std::size_t i = 0; i < item["falas"].size(); ++i) {
                const std::string lineWhere = where + ".falas[" + std::to_string(i) + "]";
                const auto& raw = item["falas"][i];
                checkObject(raw, lineWhere);
                checkFields(raw, lineWhere, {"text"}, {"id", "title"});
                if (!raw["text"].is_string()) fail(lineWhere + ".text: esperado texto");
                NpcLine line;
                line.text = raw["text"].get<std::string>();
                if (raw.contains("id")) {
                    if (!raw["id"].is_string() || raw["id"].get_ref<const std::string&>().empty()) fail(lineWhere + ".id: esperado texto");
                    line.id = raw["id"].get<std::string>();
                    if (!ids.insert(line.id).second) fail(lineWhere + ".id: fala duplicada: " + line.id);
                }
                if (raw.contains("title") && !raw["title"].is_null()) {
                    if (!raw["title"].is_string()) fail(lineWhere + ".title: esperado texto");
                    line.title = raw["title"].get<std::string>();
                }
                line.seconds = dialogue::estimateDuration(line.text);
                def.lines.push_back(std::move(line));
            }
        }
        out.push_back(std::move(def));
    }
}

void parseLugares(const nlohmann::json& data, std::vector<LugarDef>& out) {
    auto it = data.find("lugares");
    if (it == data.end()) return;
    if (!it->is_object()) fail("Blueprints.lugares: esperado um objeto");
    for (const auto& [id, value] : it->items()) {
        if (id.empty()) fail("Blueprints.lugares: esperado um ID não vazio");
        out.push_back({id, readPoint(value, "Blueprints.lugares." + id)});
    }
}

bool sameHouse(std::string_view a, std::string_view b) {
    return a.substr(0, a.find('/')) == b.substr(0, b.find('/'));
}

const NpcLine* findLine(const NpcDef& def, std::string_view query) {
    for (const auto& line : def.lines) if (!line.id.empty() && line.id == query) return &line;
    const NpcLine* found = nullptr;
    for (const auto& line : def.lines) if (line.title && *line.title == query) {
        if (found) fail("Blueprint, NPC " + def.id + ": título de fala ambíguo: " + std::string(query));
        found = &line;
    }
    return found;
}

} // namespace blueprint_detail

EventId eventNamed(std::string_view node) {
    const auto types = blueprint_detail::catalog();
    const auto found = std::ranges::find(types, node, &blueprint_detail::NodeSpec::name);
    if (found == types.end() || found->kind != "event")
        blueprint_detail::fail("Evento de blueprint desconhecido: " + std::string(node));
    return static_cast<EventId>(found - types.begin());
}

std::string graphFingerprint(const nlohmann::json& graph) {
    return blueprint_detail::hex64(blueprint_detail::semanticFingerprint(graph));
}

} // namespace venn
