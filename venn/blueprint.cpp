#include "blueprint.hpp"
#include "dialogue.hpp"
#include "navigation.hpp"
#include "nodes/energia.hpp"
#include "nodes/tela.hpp"
#include <glm/geometric.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <deque>
#include <functional>
#include <iterator>
#include <map>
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
                 std::initializer_list<std::string_view> optional = {}) {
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
    else return false;
    return true;
}

struct PinSpec {
    std::string_view name;
    PinType type = PinType::Exec;
    bool required = false;
};

struct NodeSpec {
    std::string_view name, title, group, kind, target;
    std::vector<PinSpec> inputs, outputs;
    void (*run)(NodeCall&) = nullptr; // Operação de nodes/; nulo para os nós do switch.
};

struct CatalogEntry {
    std::string_view name, title, group, kind, target, pins;
};

constexpr CatalogEntry catalogEntries[] = {
#define VENN_BLUEPRINT_NODE(id, title, group, kind, target, pins, description) \
    {id, title, group, #kind, target, pins},
#include "blueprint.inc"
#include "nodes/energia.inc"
#include "nodes/tela.inc"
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
    for (const NodeEntry& entry : powerNodes())
        if (entry.id == name) return entry.run;
    for (const NodeEntry& entry : screenNodes())
        if (entry.id == name) return entry.run;
    return nullptr;
}

class Catalog {
public:
    Catalog() {
        for (const auto& entry : catalogEntries) {
            NodeSpec spec;
            spec.name = entry.name;
            spec.title = entry.title;
            spec.group = entry.group;
            spec.kind = entry.kind;
            spec.target = entry.target;
            spec.run = runFor(spec.name);
            if (spec.kind != "event" && spec.kind != "action" && spec.kind != "flow" && spec.kind != "value")
                fail("Catálogo de blueprints: tipo de nó inválido: " + std::string(spec.name));
            auto bar = entry.pins.find('|');
            if (bar == std::string_view::npos || entry.pins.find('|', bar + 1) != std::string_view::npos)
                fail("Catálogo de blueprints: pinos mal formados: " + std::string(spec.name));
            spec.inputs = parsePins(entry.pins.substr(0, bar), spec.name);
            spec.outputs = parsePins(entry.pins.substr(bar + 1), spec.name);
            if (spec.outputs.size() > 2)
                fail("Catálogo de blueprints: pinos demais: " + std::string(spec.name));
            for (const auto& old : specs_)
                if (old.name == spec.name)
                    fail("Catálogo de blueprints: nó repetido: " + std::string(spec.name));
            specs_.push_back(std::move(spec));
        }
    }

    const NodeSpec* find(std::string_view name) const {
        for (const auto& spec : specs_)
            if (spec.name == name) return &spec;
        return nullptr;
    }

    static const Catalog& get() {
        static const Catalog catalog;
        return catalog;
    }

private:
    std::vector<NodeSpec> specs_;
};

enum class Op : std::uint8_t {
    Switch, ObjectActivated, ObjectReceived, Start, Interval,
    Connect, LightOn, LightOff, LightToggle,
    Condition, Sequence, Wait, While, Once,
    Compare, CompareText, And, Or, Not, Add,
    ReadVariable, WriteVariable,
    NpcActivated, NpcNear, NpcArrived, NpcWalk, NpcStop, NpcFace, NpcFacePlayer,
    NpcAnimate, NpcFall, NpcMood, NpcGesture, NpcSpeak, NpcDistance, NpcWalking, NpcMark, NpcUnmark,
    Call, CallValue,
};

bool isEvent(Op op) {
    return op == Op::Switch || op == Op::ObjectActivated || op == Op::ObjectReceived ||
        op == Op::Start || op == Op::Interval || op == Op::NpcActivated || op == Op::NpcNear ||
        op == Op::NpcArrived;
}

bool isValue(Op op) {
    return op == Op::Compare || op == Op::CompareText || op == Op::And || op == Op::Or ||
        op == Op::Not || op == Op::Add || op == Op::ReadVariable || op == Op::NpcDistance ||
        op == Op::NpcWalking || op == Op::CallValue;
}

bool isExecutable(Op op) { return !isEvent(op) && !isValue(op); }

Op opFor(std::string_view name) {
    if (name == "interruptor.acionado") return Op::Switch;
    if (name == "objeto.acionado") return Op::ObjectActivated;
    if (name == "objeto.ligado") return Op::ObjectReceived;
    if (name == "evento.inicio") return Op::Start;
    if (name == "evento.intervalo") return Op::Interval;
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
    if (name == "npc.falar") return Op::NpcSpeak;
    if (name == "npc.distancia") return Op::NpcDistance;
    if (name == "npc.andando") return Op::NpcWalking;
    if (name == "npc.marcar") return Op::NpcMark;
    if (name == "npc.limpar_marcas") return Op::NpcUnmark;
    fail("Catálogo de blueprints: nó sem operação: " + std::string(name));
}

struct Value {
    double number = 0;
    std::uint32_t text = 0;
    bool boolean = false;
};

std::uint32_t internString(std::vector<std::string>& table, std::string_view text) {
    for (std::uint32_t i = 0; i < table.size(); ++i)
        if (table[i] == text) return i;
    table.emplace_back(text);
    return static_cast<std::uint32_t>(table.size() - 1);
}

Value parseLiteral(const nlohmann::json& value, PinType type, const std::string& where,
                   std::vector<std::string>& strings) {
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
        out.text = internString(strings, value.get_ref<const std::string&>());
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

struct Input {
    enum class Kind : std::uint8_t { None, Literal, Link, Parameter };
    Kind kind = Kind::None;
    PinType type = PinType::Exec;
    Value literal;
    std::uint32_t source = 0;
};

struct OutRef {
    std::uint32_t begin = 0;
    std::uint32_t count = 0;
};

struct Node {
    Op op = Op::Start;
    Input a, b;
    std::uint32_t extra = 0; // Entradas de valor a partir do terceiro pino: em Program::extraInputs.
    std::uint8_t extraCount = 0;
    OutRef outs[2];
    std::uint32_t variable = Machine::kNoInstance;
    std::uint32_t once = Machine::kNoInstance;
    std::uint32_t wire = Machine::kNoInstance;
    std::uint8_t outCount = 0;
    std::uint8_t operation = 0;
    std::uint8_t valuePins = 0; // Pinos de valor do nó de nodes/, em ordem: cada um é o slot de mesmo número.
    void (*run)(NodeCall&) = nullptr;
};

struct EventInfo {
    std::uint32_t node = 0;
    Op op = Op::Start;
    std::string_view target;
};

struct Variable {
    std::string name;
    PinType type = PinType::Number;
    bool adjustable = false;
    Value initial;
};

struct Parameter {
    std::string name;
    PinType type = PinType::Light;
};

bool validPose(std::string_view name) {
#define VENN_POSE(label, id) if (name == label) return true;
#include "poses.inc"
#undef VENN_POSE
    return false;
}

// Pose em que o NPC está caído no chão; o nó derrubar a usa e o andar a tira.
constexpr std::string_view kFallPose = "Caindo";
// Pose sentada: o NPC levanta antes de andar.
constexpr std::string_view kSitPose = "Sentado";

bool validGesture(std::string_view name) {
#define VENN_GESTURE(label, id) if (name == label) return true;
#include "gestures.inc"
#undef VENN_GESTURE
    return false;
}

// Força de um golpe em N·s, de 0 a 300. NaN não passa.
bool validForce(double force) { return force >= 0 && force <= 300; }

bool validMood(std::string_view name) {
#define VENN_MOOD(label, id) if (name == label) return true;
#include "moods.inc"
#undef VENN_MOOD
    return false;
}

struct NpcLine {
    std::string id, text;
    std::optional<std::string> title;
    float seconds = 1.8f;
};

struct NpcDef {
    std::string id;
    glm::vec3 feet{};
    float yaw = 0, height = 1.7f, radius = .25f;
    float speed = NpcState::defaultSpeed;
    std::string pose;    // Vazia: parado.
    float pushYaw = 0, pushForce = 0; // Golpe de quem começa caído: giro em graus a partir da frente e N·s.
    std::optional<int> voice;
    std::vector<NpcLine> lines;
    MarkList marks; // Marcas da planta; a máquina parte delas.

    NpcState initial() const {
        NpcState state;
        state.id = id;
        state.pose = pose;
        state.feet = feet;
        state.yaw = glm::radians(yaw);
        state.poseSeconds = pose.empty() ? 0.f : -1.f;
        state.voice = voice;
        state.marks = marks;
        if (pose == kFallPose) state.push = kick(state.yaw, glm::radians(pushYaw), pushForce);
        return state;
    }
};

struct LugarDef {
    std::string id;
    glm::vec3 position{};
};

struct Program {
    std::string name;
    std::uint64_t fingerprint = 0;
    std::vector<Node> nodes;
    std::vector<Input> extraInputs;
    std::vector<std::string> ids;
    std::vector<std::uint32_t> targets;
    std::vector<EventInfo> events;
    std::vector<Variable> variables;
    std::vector<Parameter> parameters;
    std::vector<std::string> strings;
    std::vector<std::uint32_t> onceNodes;
    std::vector<std::uint8_t> reachable;
    std::uint32_t stackCapacity = 1;
    bool hasEvent = false;
    bool hasReceived = false;
    bool hasPlayer = false;
};

std::uint32_t valueSlot(const NodeSpec& spec, std::size_t pinIndex) {
    std::uint32_t slot = 0;
    for (std::size_t i = 0; i < pinIndex; ++i) {
        if (i >= spec.inputs.size()) break;
        if (spec.inputs[i].type != PinType::Exec) ++slot;
    }
    return slot;
}

// Entrada de valor `slot` do nó: 0 é `a`, 1 é `b`, e as demais ficam em Program::extraInputs a partir de `extra`.
Input& inputAt(Program& prog, Node& node, std::uint32_t slot) {
    if (slot < 2) return slot == 0 ? node.a : node.b;
    return prog.extraInputs[node.extra + slot - 2];
}
const Input& inputAt(const Program& prog, const Node& node, std::uint32_t slot) {
    if (slot < 2) return slot == 0 ? node.a : node.b;
    return prog.extraInputs[node.extra + slot - 2];
}

// Pinos de valor de npc.marcar depois do NPC, na ordem do slot; npc.limpar_marcas usa só o primeiro.
constexpr std::string_view MarkPins[] = {"tipo", "parte", "lado", "altura", "raio", "forca", "idade"};

// Problema de um valor de pino de marca; vazio se serve. As faixas são as de markOf.
std::string markPinProblem(const Program& prog, std::string_view pin, const Value& value) {
    if (pin == "tipo" || pin == "parte" || pin == "lado") {
        const std::string& name = prog.strings.at(value.text);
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
void setMarkPin(Mark& mark, std::uint32_t slot, const Value& value, const Program& prog) {
    switch (slot) {
    case 1: mark.kind = *markKindNamed(prog.strings.at(value.text)); break;
    case 2: mark.part = *bodyPartNamed(prog.strings.at(value.text)); break;
    case 3: mark.side = *bodySideNamed(prog.strings.at(value.text)); break;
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
        if (isEvent(node.op)) {
            const OutRef& out = node.outs[0];
            for (std::uint32_t i = 0; i < out.count; ++i)
                seed(prog.targets[out.begin + i], d - 1 + (out.count - i));
        } else if (node.op == Op::Condition) {
            for (std::uint8_t o = 0; o < 2; ++o) {
                const OutRef& out = node.outs[o];
                for (std::uint32_t i = 0; i < out.count; ++i)
                    seed(prog.targets[out.begin + i], d - 1 + (out.count - i));
            }
        } else if (node.op == Op::Sequence) {
            const OutRef& first = node.outs[0];
            const OutRef& second = node.outs[1];
            for (std::uint32_t i = 0; i < first.count; ++i)
                seed(prog.targets[first.begin + i], d - 1 + second.count + (first.count - i));
            for (std::uint32_t i = 0; i < second.count; ++i)
                seed(prog.targets[second.begin + i], d - 1 + (second.count - i));
        } else if (node.op == Op::While) {
            seed(index, d);
            const OutRef& body = node.outs[0];
            const OutRef& end = node.outs[1];
            for (std::uint32_t i = 0; i < body.count; ++i)
                seed(prog.targets[body.begin + i], d + (body.count - i));
            for (std::uint32_t i = 0; i < end.count; ++i)
                seed(prog.targets[end.begin + i], d - 1 + (end.count - i));
        } else if (isExecutable(node.op)) {
            if (node.outCount > 0) {
                const OutRef& ref = node.outs[0];
                for (std::uint32_t i = 0; i < ref.count; ++i)
                    seed(prog.targets[ref.begin + i], d - 1 + (ref.count - i));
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
    for (const auto& event : prog.events) {
        const Node& node = prog.nodes[event.node];
        for (std::uint32_t i = 0; i < node.outs[0].count; ++i)
            stack.push_back(prog.targets[node.outs[0].begin + i]);
    }
    while (!stack.empty()) {
        const std::uint32_t index = stack.back();
        stack.pop_back();
        if (prog.reachable[index]) continue;
        prog.reachable[index] = 1;
        const Node& node = prog.nodes[index];
        for (std::uint8_t o = 0; o < node.outCount; ++o) {
            const OutRef& out = node.outs[o];
            for (std::uint32_t i = 0; i < out.count; ++i)
                stack.push_back(prog.targets[out.begin + i]);
        }
    }
}

struct Build {
    const NodeSpec* spec = nullptr;
    Op op = Op::Start;
    std::vector<std::vector<std::uint32_t>> outTargets;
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
    const Catalog& catalog = Catalog::get();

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
        else fail(where + ".parameters." + key + ": tipo de referência desconhecido: " + repr(value));
        prog.parameters.push_back(std::move(parameter));
    }

    for (const auto& [key, value] : graph["variables"].items()) {
        const std::string variableWhere = where + ".variables." + key;
        if (key.empty()) fail(where + ".variables: esperado um ID não vazio");
        checkFields(value, variableWhere, {"tipo", "valor", "ajustavel"});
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
        const NodeSpec* spec = catalog.find(type);
        if (!spec) fail(location + ": tipo de nó desconhecido: " + type);
        if (nodeIndex.contains(id)) fail(where + ", nó " + id + ": ID de nó duplicado");
        const std::string nodeWhere = where + ", nó " + id;
        Node node;
        node.run = spec->run;
        node.op = !spec->run ? opFor(spec->name)
            : spec->kind == "value" ? Op::CallValue : Op::Call;
        node.outCount = static_cast<std::uint8_t>(spec->outputs.size());
        std::size_t valueCount = 0;
        for (const auto& pin : spec->inputs)
            if (pin.type != PinType::Exec) ++valueCount;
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

        if (node.op == Op::Compare) {
            if (!nodeJson.contains("operacao") || !nodeJson["operacao"].is_string())
                fail(nodeWhere + ": operação inválida: esperado uma de = ≠ < ≤ > ≥");
            const auto& operation = nodeJson["operacao"].get_ref<const std::string&>();
            if (operation == "=") node.operation = 0;
            else if (operation == "≠") node.operation = 1;
            else if (operation == "<") node.operation = 2;
            else if (operation == "≤") node.operation = 3;
            else if (operation == ">") node.operation = 4;
            else if (operation == "≥") node.operation = 5;
            else fail(nodeWhere + ": operação inválida: esperado uma de = ≠ < ≤ > ≥");
        } else if (nodeJson.contains("operacao")) {
            fail(nodeWhere + ": " + std::string(spec->name) + " não tem operação");
        }

        // Tipos declarados dos pinos de valor, resolvendo `variavel` pelo tipo da variável do nó.
        for (std::size_t p = 0; p < spec->inputs.size(); ++p) {
            const auto& pin = spec->inputs[p];
            if (pin.type == PinType::Exec) continue;
            const std::uint32_t slot = valueSlot(*spec, p);
            Input& input = inputAt(prog, node, slot);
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
            input.type = pin.type == PinType::Variable
                             ? prog.variables[node.variable].type
                             : pin.type;
            if (pin.type == PinType::Light || pin.type == PinType::Asset ||
                pin.type == PinType::Npc || pin.type == PinType::Lugar) {
                if (!value.is_string())
                    fail(valueWhere + ": parâmetro inexistente ou de tipo errado: " + display(value));
                const auto& paramName = value.get_ref<const std::string&>();
                std::size_t paramIndex = static_cast<std::size_t>(-1);
                for (std::size_t p = 0; p < prog.parameters.size(); ++p)
                    if (prog.parameters[p].name == paramName && prog.parameters[p].type == pin.type) {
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
                if (spec->name == "fluxo.esperar" && pinName == "segundos" && input.literal.number < 0)
                    fail(nodeWhere + ": espera negativa");
                if (spec->name == "evento.intervalo" && pinName == "segundos" && input.literal.number <= 0)
                    fail(nodeWhere + ": intervalo ≤ 0");
                if (node.op == Op::NpcAnimate && pinName == "pose" &&
                    !validPose(prog.strings.at(input.literal.text)))
                    fail(nodeWhere + ": pose inexistente: " + prog.strings.at(input.literal.text));
                if (node.op == Op::NpcMood && pinName == "humor" && !validMood(prog.strings.at(input.literal.text)))
                    fail(nodeWhere + ": expressão inexistente: " + prog.strings.at(input.literal.text));
                if (node.op == Op::NpcGesture && pinName == "gesto" && !validGesture(prog.strings.at(input.literal.text)))
                    fail(nodeWhere + ": gesto inexistente: " + prog.strings.at(input.literal.text));
                if (node.op == Op::NpcFall && pinName == "forca" && !validForce(input.literal.number))
                    fail(nodeWhere + ": força de queda fora de 0 a 300 N·s");
                if (node.op == Op::NpcMark || node.op == Op::NpcUnmark) {
                    const std::string problem = markPinProblem(prog, pinName, input.literal);
                    if (!problem.empty()) fail(nodeWhere + ": " + problem);
                }
            }
        }
        nodeIndex.emplace(id, static_cast<std::uint32_t>(i));
        prog.nodes.push_back(node);
        prog.ids.push_back(id);
        builds.push_back({spec, node.op, {}});
        builds.back().outTargets.resize(spec->outputs.size());
    }

    for (std::uint32_t i = 0; i < prog.nodes.size(); ++i) {
        Node& node = prog.nodes[i];
        if (isEvent(node.op)) {
            const NodeSpec* spec = builds[i].spec;
            EventInfo info;
            info.node = i;
            info.op = node.op;
            info.target = spec->target;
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
        } else if (st != tt) {
            fail(where + ", nó " + targetNode + ": tipos incompatíveis: " +
                 std::string(typeName(st)) + " não liga a " + std::string(typeName(tt)));
        }
        if (!pairs.emplace(s, sp, t, tp).second)
            fail(where + ", nó " + targetNode + ": aresta duplicada");
        if (tt != PinType::Exec) {
            if (linked[t][tp])
                fail(where + ", nó " + targetNode + ": segunda ligação na entrada de valor " + targetPin);
            linked[t][tp] = 1;
            valueSources[t].push_back(s);
            const std::uint32_t slot = valueSlot(targetSpec, tp);
            Input& input = inputAt(prog, prog.nodes[t], slot);
            input.kind = Input::Kind::Link;
            input.type = tt;
            input.source = s;
        } else {
            linked[t][tp] = 1;
            builds[s].outTargets[sp].push_back(t);
        }
    }

    for (std::uint32_t i = 0; i < prog.nodes.size(); ++i) {
        const NodeSpec& spec = *builds[i].spec;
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
    return prog;
}

struct Wire {
    std::vector<std::uint32_t> stack;
    double remaining = 0;
    double elapsed = 0;
    bool waiting = false;
    bool fresh = false;
    bool waitDue = false;
};

struct Instance {
    std::string object;
    Program* program = nullptr;
    std::uint32_t node = Machine::kNoInstance; // Nó que executava; vazio se parou fora dele.
    std::vector<std::uint32_t> refs;
    std::vector<Value> variables;
    std::vector<Wire> wires;
    std::vector<std::uint8_t> once;
    std::vector<std::uint8_t> near;
    std::vector<Value> cache;
    std::vector<std::uint64_t> stamps;
    std::uint64_t stamp = 0;
    std::uint32_t steps = 0;
    bool started = false;
    bool halted = false;
    bool playable = false;
    std::string error;
};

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
                    {"yaw", "height", "radius", "voice_actor", "pose", "speed", "push_yaw", "push_force", "falas", "marks"});
        NpcDef def;
        def.id = id;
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

std::size_t findDef(const auto& defs, std::string_view id) {
    for (std::size_t i = 0; i < defs.size(); ++i) if (defs[i].id == id) return i;
    return static_cast<std::size_t>(-1);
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

struct NpcRuntime {
    Route route;
    glm::vec3 destination{};
    std::string destinationId;
    std::uint32_t owner = Machine::kNoInstance;
    std::uint32_t node = Machine::kNoInstance; // O npc.andar da rota; vazio depois de restaurar.
    float failTime = 0;
    bool controlled = false;
};

} // namespace blueprint_detail
// Estado de uma chamada de nodes/: o nó só lê e escreve por NodeCall.
struct NodeCall::Frame {
    const blueprint_detail::Program& program;
    std::array<blueprint_detail::Value, 8> in{}; // Pinos de valor; o maior nó tem 2.
    std::array<bool, 8> given{};                 // Pino ligado ou com valor no grafo.
    blueprint_detail::Value out;
    int exit = -1;                               // Saída escolhida; -1 termina o fio.
    std::string reason;                          // Motivo da parada; vazio se não parou.
};

double NodeCall::number(std::size_t pin, double otherwise) const {
    return frame_.given[pin] ? frame_.in[pin].number : otherwise;
}

bool NodeCall::flag(std::size_t pin) const {
    return frame_.given[pin] && frame_.in[pin].boolean;
}

std::string_view NodeCall::text(std::size_t pin) const {
    return frame_.program.strings[frame_.in[pin].text];
}

void NodeCall::out(bool value) { frame_.out.boolean = value; }

void NodeCall::go(std::size_t exit) { frame_.exit = static_cast<int>(exit); }

void NodeCall::stop(std::string reason) { frame_.reason = std::move(reason); }


using namespace blueprint_detail;

std::string graphFingerprint(const nlohmann::json& graph) { return hex64(semanticFingerprint(graph)); }

struct Machine::Impl {
    std::vector<Program> programs;
    std::vector<Instance> instances;
    std::unordered_map<std::string, std::uint32_t> byObject;
    LightMask controlledMask;
    std::optional<std::string> failure;
    Machine::Halt haltAt; // Do primeiro erro; some no próximo avanço ou gatilho.
    std::vector<NpcDef> npcDefs;
    std::vector<LugarDef> lugarDefs;
    std::vector<NpcState> npcViews;
    std::vector<NpcRuntime> npcRuntime;
    Host* activeHost = nullptr;

    std::uint32_t find(std::string_view object) const {
        auto found = byObject.find(std::string(object));
        return found == byObject.end() ? Machine::kNoInstance : found->second;
    }

    void build(const nlohmann::json& data, std::span<const std::string> lights) {
        if (!data.is_object()) fail("Blueprints: esperado um objeto");
        auto graphsIt = data.find("graphs");
        if (graphsIt == data.end()) fail("Blueprints: campo ausente: graphs");
        if (!graphsIt->is_object()) fail("Blueprints.graphs: esperado um objeto");
        auto bindingsIt = data.find("bindings");
        if (bindingsIt == data.end()) fail("Blueprints: campo ausente: bindings");
        if (!bindingsIt->is_object()) fail("Blueprints.bindings: esperado um objeto");
        const auto& graphs = *graphsIt;
        const auto& bindings = *bindingsIt;
        parseNpcs(data, npcDefs);
        parseLugares(data, lugarDefs);
        npcRuntime.resize(npcDefs.size());
        npcViews.reserve(npcDefs.size());
        for (const auto& def : npcDefs) npcViews.push_back(def.initial());

        programs.reserve(graphs.size());
        std::unordered_map<std::string, Program*> programByName;
        for (const auto& [name, graph] : graphs.items()) {
            programs.push_back(parseGraph(graph, name));
            programByName.emplace(name, &programs.back());
        }

        instances.reserve(bindings.size());
        byObject.reserve(bindings.size());
        std::vector<const nlohmann::json*> bindingJson;
        for (const auto& [objectId, binding] : bindings.items()) {
            const std::string where = "bindings." + objectId;
            if (objectId.empty()) fail("bindings: esperado um ID não vazio");
            checkFields(binding, where, {"graph", "refs"}, {"values"});
            if (!binding["graph"].is_string() || binding["graph"].get_ref<const std::string&>().empty())
                fail(where + ".graph: esperado um ID não vazio");
            const auto& graphName = binding["graph"].get_ref<const std::string&>();
            auto found = programByName.find(graphName);
            if (found == programByName.end()) fail(where + ": grafo desconhecido: " + graphName);
            Program* program = found->second;
            if (!program->hasEvent)
                fail("Blueprint " + graphName + ": grafo vinculado sem evento");
            std::set<std::string_view> targets;
            for (const auto& event : program->events)
                if (!event.target.empty()) targets.insert(event.target);
            if (targets.size() > 1)
                fail("Blueprint " + graphName + ": grafo vinculado tem eventos de entidades diferentes");
            if (targets.contains("npc") && findDef(npcDefs, objectId) == static_cast<std::size_t>(-1))
                fail(where + ": o vínculo com eventos de NPC precisa apontar para um NPC: " + objectId);
            checkObject(binding["refs"], where + ".refs");
            if (binding["refs"].size() != program->parameters.size())
                fail(where + ".refs: informe todos e apenas os parâmetros do grafo");
            for (const auto& parameter : program->parameters) {
                auto ref = binding["refs"].find(parameter.name);
                if (ref == binding["refs"].end())
                    fail(where + ".refs: informe todos e apenas os parâmetros do grafo");
                requireId(*ref, where + ".refs." + parameter.name);
            }
            if (binding.contains("values"))
                checkObject(binding["values"], where + ".values");

            Instance instance;
            instance.object = objectId;
            instance.program = program;
            instance.refs.assign(program->parameters.size(), Machine::kNoInstance);
            for (const auto& variable : program->variables) instance.variables.push_back(variable.initial);
            instance.wires.resize(program->events.size());
            for (auto& wire : instance.wires) wire.stack.reserve(program->stackCapacity);
            instance.once.assign(program->onceNodes.size(), 0);
            instance.near.assign(program->events.size(), 0);
            instance.cache.resize(program->nodes.size());
            instance.stamps.assign(program->nodes.size(), 0);
            instance.playable = program->hasPlayer;
            const std::uint32_t index = static_cast<std::uint32_t>(instances.size());
            byObject.emplace(objectId, index);
            instances.push_back(std::move(instance));
            bindingJson.push_back(&binding);
        }

        for (std::uint32_t index = 0; index < instances.size(); ++index) {
            Instance& instance = instances[index];
            Program& program = *instance.program;
            const nlohmann::json& binding = *bindingJson[index];
            const std::string where = "bindings." + instance.object;

            std::vector<std::uint8_t> used(program.parameters.size(), 0);
            for (std::uint32_t i = 0; i < program.nodes.size(); ++i) {
                if (!program.reachable[i]) continue;
                const Node& node = program.nodes[i];
                if (node.a.kind == Input::Kind::Parameter && node.a.source < used.size())
                    used[node.a.source] = 1;
                if (node.b.kind == Input::Kind::Parameter && node.b.source < used.size())
                    used[node.b.source] = 1;
                for (std::uint8_t k = 0; k < node.extraCount; ++k) {
                    const Input& extra = program.extraInputs[node.extra + k];
                    if (extra.kind == Input::Kind::Parameter && extra.source < used.size())
                        used[extra.source] = 1;
                }
            }
            for (std::uint32_t p = 0; p < program.parameters.size(); ++p) {
                if (!used[p]) continue;
                const Parameter& parameter = program.parameters[p];
                const auto& ref = binding["refs"][parameter.name].get_ref<const std::string&>();
                if (parameter.type == PinType::Npc || parameter.type == PinType::Lugar) {
                    const std::size_t found = parameter.type == PinType::Npc
                        ? findDef(npcDefs, ref) : findDef(lugarDefs, ref);
                    if (found == static_cast<std::size_t>(-1))
                        fail(where + ".refs." + parameter.name + ": " +
                             (parameter.type == PinType::Npc ? "NPC" : "lugar") + " desconhecido: " + ref);
                    if (!sameHouse(instance.object, ref))
                        fail(where + ".refs." + parameter.name + ": escolha uma referência da mesma residência");
                    instance.refs[p] = static_cast<std::uint32_t>(found);
                } else if (parameter.type == PinType::Light) {
                    bool found = false;
                    for (std::uint32_t l = 0; l < lights.size(); ++l) {
                        if (lights[l] == ref) {
                            instance.refs[p] = l;
                            found = true;
                            break;
                        }
                    }
                    if (!found) fail("Luz de blueprint ausente: " + ref);
                } else {
                    auto target = byObject.find(ref);
                    if (target == byObject.end())
                        fail(where + ": " + ref + " precisa de um blueprint com o evento objeto.ligado");
                    if (!instances[target->second].program->hasReceived)
                        fail(where + ": " + ref + " precisa de um blueprint com o evento objeto.ligado");
                    instance.refs[p] = target->second;
                }
            }

            for (const Node& node : program.nodes) {
                if (node.op == Op::NpcAnimate && node.b.kind == Input::Kind::Literal) {
                    const auto& pose = program.strings.at(node.b.literal.text);
                    if (!validPose(pose)) fail(where + ": pose inexistente: " + pose);
                }
                if (node.op == Op::NpcSpeak && node.b.kind == Input::Kind::Literal &&
                    node.a.kind == Input::Kind::Parameter && node.a.source < instance.refs.size()) {
                    const auto& line = program.strings.at(node.b.literal.text);
                    const NpcDef& npc = npcDefs.at(instance.refs[node.a.source]);
                    if (!findLine(npc, line))
                        fail(where + ": fala inexistente para " + npc.id + ": " + line);
                }
            }
            if (binding.contains("values")) {
                for (const auto& [name, raw] : binding["values"].items()) {
                    const auto variableIndex = findVariable(program, name);
                    const std::string valueWhere = where + ".values." + name;
                    if (variableIndex == static_cast<std::size_t>(-1) || !program.variables[variableIndex].adjustable)
                        fail(valueWhere + ": variável inexistente ou não ajustável");
                    const PinType type = program.variables[variableIndex].type;
                    instance.variables[variableIndex] =
                        parseLiteral(raw, type, valueWhere, program.strings);
                }
            }
        }

        // Alvos estáticos de `objeto.ligar` por evento e classe (recebido ou não), para ciclo e luzes.
        auto collectTargets = [&](std::uint32_t instanceIndex, bool received) {
            const Instance& instance = instances[instanceIndex];
            const Program& program = *instance.program;
            std::vector<std::uint32_t> result;
            std::vector<std::uint8_t> visited(program.nodes.size(), 0);
            std::function<void(std::uint32_t)> walk = [&](std::uint32_t nodeIndex) {
                if (visited[nodeIndex]) return;
                visited[nodeIndex] = 1;
                const Node& node = program.nodes[nodeIndex];
                if (node.op == Op::Connect && node.a.kind == Input::Kind::Parameter) {
                    const std::uint32_t target = instance.refs[node.a.source];
                    if (target != Machine::kNoInstance &&
                        std::find(result.begin(), result.end(), target) == result.end())
                        result.push_back(target);
                }
                for (std::uint8_t o = 0; o < node.outCount; ++o) {
                    const OutRef& out = node.outs[o];
                    for (std::uint32_t i = 0; i < out.count; ++i)
                        walk(program.targets[out.begin + i]);
                }
            };
            for (const auto& event : program.events) {
                if ((event.op == Op::ObjectReceived) != received) continue;
                const Node& node = program.nodes[event.node];
                for (std::uint32_t i = 0; i < node.outs[0].count; ++i)
                    walk(program.targets[node.outs[0].begin + i]);
            }
            return result;
        };

        std::function<void(std::uint32_t, bool, std::vector<std::uint32_t>&)> follow =
            [&](std::uint32_t current, bool received, std::vector<std::uint32_t>& path) {
                for (std::uint32_t target : collectTargets(current, received)) {
                    const Instance& targetInstance = instances[target];
                    if (!targetInstance.program->hasReceived)
                        fail("bindings." + instances[path[0]].object + ": " + targetInstance.object +
                             " precisa de um blueprint com o evento objeto.ligado");
                    if (std::find(path.begin(), path.end(), target) != path.end()) {
                        std::string message = "bindings." + instances[path[0]].object + ": ligação circular: ";
                        for (std::size_t i = 0; i < path.size(); ++i) {
                            if (i) message += " → ";
                            message += instances[path[i]].object;
                        }
                        message += " → " + targetInstance.object;
                        fail(message);
                    }
                    path.push_back(target);
                    follow(target, true, path);
                    path.pop_back();
                }
            };
        for (std::uint32_t i = 0; i < instances.size(); ++i) {
            for (bool received : {false, true}) {
                std::vector<std::uint32_t> path{i};
                follow(i, received, path);
            }
        }

        std::set<std::uint64_t> seenStates;
        std::function<void(std::uint32_t, bool)> collect = [&](std::uint32_t instanceIndex, bool received) {
            const std::uint64_t key = (static_cast<std::uint64_t>(instanceIndex) << 1) | (received ? 1u : 0u);
            if (!seenStates.insert(key).second) return;
            const Instance& instance = instances[instanceIndex];
            const Program& program = *instance.program;
            std::vector<std::uint8_t> visited(program.nodes.size(), 0);
            std::function<void(std::uint32_t)> walk = [&](std::uint32_t nodeIndex) {
                if (visited[nodeIndex]) return;
                visited[nodeIndex] = 1;
                const Node& node = program.nodes[nodeIndex];
                if (node.op == Op::LightOn || node.op == Op::LightOff || node.op == Op::LightToggle) {
                    if (node.a.kind == Input::Kind::Parameter) {
                        const std::uint32_t light = instance.refs[node.a.source];
                        if (light < maxLights) controlledMask.set(light);
                    }
                } else if (node.op == Op::Connect && node.a.kind == Input::Kind::Parameter) {
                    const std::uint32_t target = instance.refs[node.a.source];
                    if (target != Machine::kNoInstance) collect(target, true);
                }
                for (std::uint8_t o = 0; o < node.outCount; ++o) {
                    const OutRef& out = node.outs[o];
                    for (std::uint32_t i = 0; i < out.count; ++i)
                        walk(program.targets[out.begin + i]);
                }
            };
            for (const auto& event : program.events) {
                if ((event.op == Op::ObjectReceived) != received) continue;
                const Node& node = program.nodes[event.node];
                for (std::uint32_t i = 0; i < node.outs[0].count; ++i)
                    walk(program.targets[node.outs[0].begin + i]);
            }
        };
        for (std::uint32_t i = 0; i < instances.size(); ++i) collect(i, false);
    }

    void halt(Instance& instance, const std::string& reason, bool atNode = false) {
        if (instance.halted) return;
        instance.halted = true;
        std::string where = "Blueprint " + instance.program->name + ", objeto " + instance.object;
        if (atNode) where += ", nó " + instance.program->ids[instance.node];
        instance.error = where + ": " + reason;
        if (!failure) {
            failure = instance.error;
            const bool known = instance.node != Machine::kNoInstance;
            haltAt = {instance.program->name, known ? instance.program->ids[instance.node] : "", instance.object};
        }
    }

    bool step(Instance& instance) {
        if (instance.steps >= Machine::kMaxSteps) {
            halt(instance, "limite de 4096 passos por quadro excedido");
            return false;
        }
        ++instance.steps;
        return true;
    }

    void beginConsumption(Instance& instance) {
        ++instance.stamp;
        if (instance.stamp == 0) {
            std::fill(instance.stamps.begin(), instance.stamps.end(), 0);
            instance.stamp = 1;
        }
    }

    Value evalInput(Instance& instance, const Input& input) {
        switch (input.kind) {
        case Input::Kind::Literal:
            return input.literal;
        case Input::Kind::Parameter: {
            Value value;
            value.text = instance.refs[input.source];
            return value;
        }
        case Input::Kind::Link:
            return evalValue(instance, input.source);
        case Input::Kind::None:
            break;
        }
        return {};
    }

    // Roda um nó de nodes/. As entradas vêm antes; se alguma parar o grafo, o nó não roda.
    bool callNode(Instance& instance, std::uint32_t nodeIndex, NodeCall::Frame& frame) {
        const Program& program = *instance.program;
        const Node& node = program.nodes[nodeIndex];
        for (std::uint8_t pin = 0; pin < node.valuePins; ++pin) {
            const Input& input = inputAt(program, node, pin);
            frame.given[pin] = input.kind != Input::Kind::None;
            if (frame.given[pin]) frame.in[pin] = evalInput(instance, input);
            if (instance.halted) return false;
        }
        Systems* scene = activeHost ? activeHost->systems() : nullptr;
        static Systems empty;
        NodeCall call(scene ? *scene : empty, frame);
        node.run(call);
        if (frame.reason.empty()) return true;
        instance.node = nodeIndex;
        halt(instance, frame.reason, true);
        return false;
    }

    Value evalValue(Instance& instance, std::uint32_t nodeIndex) {
        if (instance.stamps[nodeIndex] == instance.stamp) return instance.cache[nodeIndex];
        const Node& node = instance.program->nodes[nodeIndex];
        Value result;
        switch (node.op) {
        case Op::CallValue: {
            NodeCall::Frame frame{*instance.program};
            if (callNode(instance, nodeIndex, frame)) result = frame.out;
            break;
        }
        case Op::ReadVariable:
            result = instance.variables[node.variable];
            break;
        case Op::Compare: {
            const Value a = evalInput(instance, node.a);
            const Value b = evalInput(instance, node.b);
            bool answer = false;
            switch (node.operation) {
            case 0: answer = a.number == b.number; break;
            case 1: answer = a.number != b.number; break;
            case 2: answer = a.number < b.number; break;
            case 3: answer = a.number <= b.number; break;
            case 4: answer = a.number > b.number; break;
            default: answer = a.number >= b.number; break;
            }
            result.boolean = answer;
            break;
        }
        case Op::CompareText:
            result.boolean = evalInput(instance, node.a).text == evalInput(instance, node.b).text;
            break;
        case Op::And: {
            const bool a = evalInput(instance, node.a).boolean;
            result.boolean = a && evalInput(instance, node.b).boolean;
            break;
        }
        case Op::Or: {
            const bool a = evalInput(instance, node.a).boolean;
            result.boolean = a || evalInput(instance, node.b).boolean;
            break;
        }
        case Op::Not:
            result.boolean = !evalInput(instance, node.a).boolean;
            break;
        case Op::Add:
            result.number = evalInput(instance, node.a).number + evalInput(instance, node.b).number;
            break;
        case Op::NpcDistance: {
            const auto player = activeHost ? activeHost->player() : std::nullopt;
            if (!player) {
                halt(instance, "npc.distancia sem suporte do host para o jogador");
                break;
            }
            const std::uint32_t npc = node.a.kind == Input::Kind::Parameter ? instance.refs[node.a.source] : 0;
            result.number = glm::length(npcViews.at(npc).feet - *player);
            break;
        }
        case Op::NpcWalking: {
            const std::uint32_t npc = node.a.kind == Input::Kind::Parameter ? instance.refs[node.a.source] : 0;
            result.boolean = npcViews.at(npc).walking;
            break;
        }
        default:
            break;
        }
        instance.cache[nodeIndex] = result;
        instance.stamps[nodeIndex] = instance.stamp;
        return result;
    }

    bool pushOut(Instance& instance, Wire& wire, const Node& node, std::uint8_t output) {
        if (output >= node.outCount) return true;
        const OutRef& out = node.outs[output];
        for (std::uint32_t i = out.count; i-- > 0;) {
            if (wire.stack.size() >= instance.program->stackCapacity) {
                halt(instance, "pilha de execução excedeu o limite do blueprint");
                return false;
            }
            wire.stack.push_back(instance.program->targets[out.begin + i]);
        }
        return true;
    }

    bool npcCommand(Instance& instance, std::uint32_t npc, Host& host) {
        const NpcDef& def = npcDefs.at(npc);
        if (!host.npcBusy(def.id)) return true;
        halt(instance, "NPC do elenco controlado pelo caso: " + def.id);
        return false;
    }

    void runWire(Instance& instance, std::uint32_t wireIndex, Host& host) {
        Wire& wire = instance.wires[wireIndex];
        const Program& program = *instance.program;
        for (;;) {
            if (instance.halted) return;
            if (wire.stack.empty()) return;
            const std::uint32_t nodeIndex = wire.stack.back();
            wire.stack.pop_back();
            instance.node = nodeIndex;
            if (!step(instance)) return;
            const Node& node = program.nodes[nodeIndex];
            switch (node.op) {
            case Op::Call: {
                beginConsumption(instance);
                NodeCall::Frame frame{program};
                if (!callNode(instance, nodeIndex, frame)) return;
                if (frame.exit >= 0 && !pushOut(instance, wire, node, static_cast<std::uint8_t>(frame.exit))) return;
                break;
            }
            case Op::Condition: {
                beginConsumption(instance);
                const Value test = evalInput(instance, node.a);
                if (!pushOut(instance, wire, node, test.boolean ? 0 : 1)) return;
                break;
            }
            case Op::Sequence:
                if (!pushOut(instance, wire, node, 1)) return;
                if (!pushOut(instance, wire, node, 0)) return;
                break;
            case Op::Wait: {
                beginConsumption(instance);
                const double seconds = evalInput(instance, node.a).number;
                if (!std::isfinite(seconds)) {
                    halt(instance, "espera inválida");
                    return;
                }
                if (seconds < 0) {
                    halt(instance, "espera negativa");
                    return;
                }
                if (!pushOut(instance, wire, node, 0)) return;
                wire.waiting = true;
                wire.remaining = seconds;
                wire.fresh = true;
                wire.waitDue = false;
                return;
            }
            case Op::While: {
                beginConsumption(instance);
                const bool test = evalInput(instance, node.a).boolean;
                if (test) {
                    if (wire.stack.size() >= program.stackCapacity) {
                        halt(instance, "pilha de execução excedeu o limite do blueprint");
                        return;
                    }
                    wire.stack.push_back(nodeIndex);
                    if (!pushOut(instance, wire, node, 0)) return;
                } else {
                    if (!pushOut(instance, wire, node, 1)) return;
                }
                break;
            }
            case Op::Once:
                if (instance.once[node.once]) break;
                instance.once[node.once] = 1;
                if (!pushOut(instance, wire, node, 0)) return;
                break;
            case Op::LightOn:
            case Op::LightOff:
            case Op::LightToggle: {
                const std::uint32_t light = instance.refs[node.a.source];
                const LightAction action = node.op == Op::LightOn ? LightAction::On
                                           : node.op == Op::LightOff ? LightAction::Off
                                                                     : LightAction::Toggle;
                host.light(light, action);
                if (!pushOut(instance, wire, node, 0)) return;
                break;
            }
            case Op::Connect: {
                const std::uint32_t target = instance.refs[node.a.source];
                host.connect(target);
                if (target < instances.size()) {
                    Instance& targetInstance = instances[target];
                    if (!targetInstance.halted) {
                        const Program& targetProgram = *targetInstance.program;
                        for (std::uint32_t w = 0;
                             w < targetProgram.events.size() && !targetInstance.halted; ++w) {
                            if (targetProgram.events[w].op != Op::ObjectReceived) continue;
                            fireEvent(targetInstance, w, host);
                        }
                    }
                }
                if (instance.halted) return;
                if (!pushOut(instance, wire, node, 0)) return;
                break;
            }
            case Op::NpcWalk: {
                const std::uint32_t npc = instance.refs[node.a.source];
                if (!npcCommand(instance, npc, host)) return;
                const std::uint32_t lugar = instance.refs[node.b.source];
                Navigator* nav = host.navigator();
                if (!nav) {
                    halt(instance, "npc.andar sem suporte do host para navegação");
                    return;
                }
                const NpcDef& def = npcDefs[npc];
                NpcRuntime& runtime = npcRuntime[npc];
                NpcState& view = npcViews[npc];
                Traveler traveler{def.radius, def.height, def.radius * 2.f, true};
                traveler.opens = true;
                runtime.destination = lugarDefs[lugar].position;
                runtime.destinationId = lugarDefs[lugar].id;
                runtime.failTime = 0;
                runtime.owner = static_cast<std::uint32_t>(&instance - instances.data());
                runtime.node = nodeIndex;
                runtime.route.clear();
                nav->plan(runtime.route, view.feet, runtime.destination, traveler);
                if (runtime.route.points.empty()) {
                    runtime.route.clear();
                    view.walking = false;
                    halt(instance, "destino inalcançável para " + def.id + ": " + lugarDefs[lugar].id);
                    return;
                }
                runtime.route.assigned = true;
                runtime.controlled = true;
                view.walking = true;
                if (view.pose == kSitPose) view.rising = 1.35f;
                view.pose.clear();
                view.poseSeconds = 0;
                view.push = {};
                if (!pushOut(instance, wire, node, 0)) return;
                break;
            }
            case Op::NpcStop: {
                const std::uint32_t npc = instance.refs[node.a.source];
                if (!npcCommand(instance, npc, host)) return;
                NpcRuntime& runtime = npcRuntime[npc];
                runtime.route.clear();
                runtime.route.assigned = false;
                runtime.failTime = 0;
                runtime.owner = Machine::kNoInstance;
                runtime.controlled = true;
                npcViews[npc].walking = false;
                if (!pushOut(instance, wire, node, 0)) return;
                break;
            }
            case Op::NpcFace:
            case Op::NpcFacePlayer: {
                const std::uint32_t npc = instance.refs[node.a.source];
                if (!npcCommand(instance, npc, host)) return;
                glm::vec3 target{};
                if (node.op == Op::NpcFace) {
                    target = lugarDefs[instance.refs[node.b.source]].position;
                } else {
                    auto player = host.player();
                    if (!player) {
                        halt(instance, "npc.olhar_jogador sem suporte do host para o jogador");
                        return;
                    }
                    target = *player;
                }
                NpcState& view = npcViews[npc];
                const glm::vec3 d = target - view.feet;
                const glm::vec2 flat{d.x, d.z};
                if (glm::dot(flat, flat) > 1e-6f) view.yaw = std::atan2(d.x, d.z);
                npcRuntime[npc].controlled = true;
                if (!pushOut(instance, wire, node, 0)) return;
                break;
            }
            case Op::NpcAnimate: {
                const std::uint32_t npc = instance.refs[node.a.source];
                if (!npcCommand(instance, npc, host)) return;
                const std::string& pose = program.strings.at(evalInput(instance, node.b).text);
                if (!validPose(pose)) {
                    halt(instance, "pose inexistente: " + pose);
                    return;
                }
                NpcState& view = npcViews[npc];
                view.pose = pose;
                view.poseSeconds = 0;
                view.push = {};
                npcRuntime[npc].controlled = true;
                if (!pushOut(instance, wire, node, 0)) return;
                break;
            }
            case Op::NpcFall: {
                const std::uint32_t npc = instance.refs[node.a.source];
                if (!npcCommand(instance, npc, host)) return;
                const double direction = evalInput(instance, node.b).number;
                const double force = evalInput(instance, inputAt(program, node, 2)).number;
                if (!validForce(force)) {
                    halt(instance, "força de queda fora de 0 a 300 N·s: " + std::to_string(force));
                    return;
                }
                NpcRuntime& runtime = npcRuntime[npc];
                NpcState& view = npcViews[npc];
                runtime.controlled = true;
                // Já caído e parado: nada muda. Andando, para de andar e cai de onde está.
                if (view.walking || view.pose != kFallPose) {
                    runtime.route.clear();
                    runtime.route.assigned = false;
                    runtime.failTime = 0;
                    runtime.owner = Machine::kNoInstance;
                    view.walking = false;
                    view.pose = std::string(kFallPose);
                    view.poseSeconds = 0;
                    view.push = kick(view.yaw, static_cast<float>(glm::radians(direction)), static_cast<float>(force));
                }
                if (!pushOut(instance, wire, node, 0)) return;
                break;
            }
            case Op::NpcMood: {
                const std::uint32_t npc = instance.refs[node.a.source];
                if (!npcCommand(instance, npc, host)) return;
                const std::string& mood = program.strings.at(evalInput(instance, node.b).text);
                if (!validMood(mood)) {
                    halt(instance, "expressão inexistente: " + mood);
                    return;
                }
                npcViews[npc].mood = mood;
                npcRuntime[npc].controlled = true;
                if (!pushOut(instance, wire, node, 0)) return;
                break;
            }
            case Op::NpcGesture: {
                const std::uint32_t npc = instance.refs[node.a.source];
                if (!npcCommand(instance, npc, host)) return;
                const std::string& gesture = program.strings.at(evalInput(instance, node.b).text);
                if (!validGesture(gesture)) {
                    halt(instance, "gesto inexistente: " + gesture);
                    return;
                }
                npcViews[npc].gesture = gesture;
                npcRuntime[npc].controlled = true;
                if (!pushOut(instance, wire, node, 0)) return;
                break;
            }
            case Op::NpcMark: {
                const std::uint32_t npc = instance.refs[node.a.source];
                if (!npcCommand(instance, npc, host)) return;
                Mark mark;
                for (std::uint32_t slot = 1; slot <= std::size(MarkPins); ++slot) {
                    const Input& input = inputAt(program, node, slot);
                    if (input.kind == Input::Kind::None) continue;
                    const Value value = evalInput(instance, input);
                    const std::string problem = markPinProblem(program, MarkPins[slot - 1], value);
                    if (!problem.empty()) {
                        halt(instance, problem);
                        return;
                    }
                    setMarkPin(mark, slot, value, program);
                }
                placeMark(npcViews[npc].marks, mark);
                npcRuntime[npc].controlled = true;
                if (!pushOut(instance, wire, node, 0)) return;
                break;
            }
            case Op::NpcUnmark: {
                const std::uint32_t npc = instance.refs[node.a.source];
                if (!npcCommand(instance, npc, host)) return;
                MarkList& marks = npcViews[npc].marks;
                const Input& input = inputAt(program, node, 1);
                if (input.kind == Input::Kind::None) {
                    marks.clear();
                } else {
                    const Value value = evalInput(instance, input);
                    const std::string problem = markPinProblem(program, MarkPins[0], value);
                    if (!problem.empty()) {
                        halt(instance, problem);
                        return;
                    }
                    const MarkKind kind = *markKindNamed(program.strings.at(value.text));
                    for (std::size_t i = marks.size(); i-- > 0;)
                        if (marks[i].kind == kind) marks.erase(i);
                }
                npcRuntime[npc].controlled = true;
                if (!pushOut(instance, wire, node, 0)) return;
                break;
            }
            case Op::NpcSpeak: {
                const std::uint32_t npc = instance.refs[node.a.source];
                if (!npcCommand(instance, npc, host)) return;
                const std::string& query = program.strings.at(evalInput(instance, node.b).text);
                try {
                    const NpcLine* line = findLine(npcDefs[npc], query);
                    if (!line) {
                        halt(instance, "fala inexistente para " + npcDefs[npc].id + ": " + query);
                        return;
                    }
                    NpcState& view = npcViews[npc];
                    view.speech = line->text;
                    view.voice = npcDefs[npc].voice;
                    view.speechRemaining = view.voice ? host.speechSeconds(*view.voice,line->text,line->seconds) : line->seconds;
                } catch (const std::exception& error) {
                    halt(instance, error.what());
                    return;
                }
                npcRuntime[npc].controlled = true;
                if (!pushOut(instance, wire, node, 0)) return;
                break;
            }
            case Op::WriteVariable: {
                beginConsumption(instance);
                const Value value = evalInput(instance, node.a);
                instance.variables[node.variable] = value;
                if (!pushOut(instance, wire, node, 0)) return;
                break;
            }
            default:
                break;
            }
        }
    }

    void fireNpcArrived(std::string_view npc, Host& host) {
        for (Instance& instance : instances) {
            if (instance.halted || instance.object != npc) continue;
            const Program& program = *instance.program;
            for (std::uint32_t w = 0; w < program.events.size() && !instance.halted; ++w)
                if (program.events[w].op == Op::NpcArrived && !instance.wires[w].waiting)
                    fireEvent(instance, w, host);
        }
    }

    void updateNpcs(double seconds, Host& host) {
        for (std::size_t index = 0; index < npcDefs.size(); ++index) {
            NpcState& view = npcViews[index];
            NpcRuntime& runtime = npcRuntime[index];
            view.voice = npcDefs[index].voice;
            view.door = -1;
            if (!view.pose.empty() && view.poseSeconds >= 0) view.poseSeconds += static_cast<float>(seconds);
            if (view.speechRemaining > 0) {
                view.speechRemaining -= static_cast<float>(seconds);
                if (view.speechRemaining <= 0) {
                    view.speechRemaining = 0;
                    view.speech.reset();
                }
            }
            if (view.rising > 0) {
                view.rising -= static_cast<float>(seconds);
                continue;
            }
            if (!runtime.route.assigned) {
                view.walking = false;
                continue;
            }
            if (runtime.owner < instances.size() && instances[runtime.owner].halted) {
                runtime.route.clear();
                runtime.route.assigned = false;
                runtime.owner = Machine::kNoInstance;
                runtime.failTime = 0;
                view.walking = false;
                continue;
            }
            Navigator* nav = host.navigator();
            if (!nav) {
                const std::uint32_t owner = runtime.owner;
                runtime.route.clear();
                runtime.route.assigned = false;
                runtime.owner = Machine::kNoInstance;
                view.walking = false;
                if (owner < instances.size()) {
                    instances[owner].node = runtime.node;
                    halt(instances[owner], "npc.andar sem suporte do host para navegação");
                }
                continue;
            }
            const NpcDef& def = npcDefs[index];
            Traveler traveler{def.radius, def.height, def.radius * 2.f, true};
            traveler.opens = true;
            runtime.route.goal = runtime.destination;
            runtime.route.assigned = true;
            const auto progress = nav->follow(runtime.route, view.feet, view.yaw, runtime.destination,
                                              static_cast<float>(seconds), def.speed, traveler, .05f);
            if (progress.traveled > 0) runtime.failTime = 0;
            if (progress.door >= 0) {
                view.door = progress.door;
                host.door(progress.door);
            }
            if (progress.arrived) {
                runtime.route.clear();
                runtime.route.assigned = false;
                runtime.owner = Machine::kNoInstance;
                runtime.failTime = 0;
                view.walking = false;
                fireNpcArrived(def.id, host);
            } else if (runtime.route.points.empty()) {
                view.walking = false;
                runtime.failTime += static_cast<float>(seconds);
                if (runtime.failTime >= 1.5f) {
                    const std::uint32_t owner = runtime.owner;
                    runtime.route.clear();
                    runtime.route.assigned = false;
                    runtime.owner = Machine::kNoInstance;
                    runtime.failTime = 0;
                    if (owner < instances.size()) {
                        instances[owner].node = runtime.node;
                        halt(instances[owner], "destino inalcançável para " + def.id + ": " + runtime.destinationId);
                    }
                }
            } else {
                runtime.failTime = 0;
                view.walking = true;
            }
        }

        for (Instance& instance : instances) {
            if (instance.halted) continue;
            const Program& program = *instance.program;
            for (std::uint32_t w = 0; w < program.events.size() && !instance.halted; ++w) {
                if (program.events[w].op != Op::NpcNear) continue;
                instance.node = program.events[w].node;
                const auto player = host.player();
                if (!player) {
                    halt(instance, "npc.perto sem suporte do host para o jogador");
                    break;
                }
                const std::size_t npc = findDef(npcDefs, instance.object);
                if (npc == static_cast<std::size_t>(-1)) {
                    halt(instance, "npc.perto vinculado a entidade que não é NPC: " + instance.object);
                    break;
                }
                const Node& node = program.nodes[program.events[w].node];
                const float radius = static_cast<float>(evalInput(instance, node.a).number);
                if (!std::isfinite(radius) || radius < 0) {
                    halt(instance, "raio de npc.perto inválido");
                    break;
                }
                const bool insideNow = glm::length(npcViews[npc].feet - *player) <= radius;
                if (insideNow && !instance.near[w]) {
                    instance.near[w] = 1;
                    if (!instance.wires[w].waiting) fireEvent(instance, w, host);
                } else if (!insideNow && instance.near[w]) {
                    instance.near[w] = 0;
                }
            }
        }
    }

    void fireEvent(Instance& instance, std::uint32_t wireIndex, Host& host) {
        if (instance.halted) return;
        Wire& wire = instance.wires[wireIndex];
        if (wire.waiting) return;
        const Program& program = *instance.program;
        instance.node = program.events[wireIndex].node;
        if (!step(instance)) return;
        const Node& eventNode = program.nodes[instance.node];
        if (!pushOut(instance, wire, eventNode, 0)) return;
        runWire(instance, wireIndex, host);
    }

    std::optional<std::string> advance(double seconds, Host& host) {
        failure.reset();
        haltAt = {};
        activeHost = &host;
        if (!std::isfinite(seconds) || seconds < 0) seconds = 0;
        updateNpcs(seconds, host);

        for (auto& instance : instances) {
            if (instance.halted) continue;
            for (auto& wire : instance.wires) {
                wire.waitDue = false;
                if (wire.waiting) {
                    if (wire.fresh) {
                        wire.fresh = false;
                    } else {
                        wire.remaining -= seconds;
                        if (wire.remaining <= 0) wire.waitDue = true;
                    }
                }
            }
        }

        for (auto& instance : instances) {
            if (instance.halted) continue;
            const Program& program = *instance.program;
            if (!instance.started) {
                instance.started = true;
                for (std::uint32_t w = 0; w < instance.wires.size() && !instance.halted; ++w)
                    if (program.events[w].op == Op::Start) fireEvent(instance, w, host);
            }
            for (std::uint32_t w = 0; w < instance.wires.size() && !instance.halted; ++w) {
                Wire& wire = instance.wires[w];
                if (wire.waitDue) {
                    wire.waitDue = false;
                    if (wire.waiting) {
                        wire.waiting = false;
                        wire.remaining = 0;
                        wire.fresh = false;
                        runWire(instance, w, host);
                    }
                }
                if (instance.halted) break;
                if (program.events[w].op == Op::Interval) {
                    const Node& eventNode = program.nodes[program.events[w].node];
                    instance.node = program.events[w].node;
                    beginConsumption(instance);
                    const double period = evalInput(instance, eventNode.a).number;
                    if (!std::isfinite(period) || period <= 0) {
                        halt(instance, !std::isfinite(period) ? "intervalo inválido" : "intervalo ≤ 0");
                        break;
                    }
                    wire.elapsed += seconds;
                    if (wire.elapsed >= period) {
                        if (!wire.waiting) fireEvent(instance, w, host);
                        wire.elapsed = std::fmod(wire.elapsed, period);
                    }
                }
            }
        }

        for (auto& instance : instances) {
            instance.steps = 0;
            instance.node = Machine::kNoInstance;
            for (auto& wire : instance.wires) {
                wire.waitDue = false;
                wire.fresh = false;
            }
        }
        activeHost = nullptr;
        return failure;
    }

    std::optional<std::string> trigger(std::uint32_t index, Host& host) {
        failure.reset();
        haltAt = {};
        activeHost = &host;
        if (index >= instances.size()) { activeHost = nullptr; return std::nullopt; }
        Instance& instance = instances[index];
        if (instance.halted) { activeHost = nullptr; return std::nullopt; }
        const Program& program = *instance.program;
        const bool isNpc = findDef(npcDefs, instance.object) != static_cast<std::size_t>(-1);
        for (std::uint32_t w = 0; w < program.events.size() && !instance.halted; ++w) {
            const Op op = program.events[w].op;
            const bool matches = isNpc ? op == Op::NpcActivated : (op == Op::Switch || op == Op::ObjectActivated);
            if (!matches) continue;
            if (!instance.wires[w].waiting) fireEvent(instance, w, host);
        }
        for (auto& reached : instances) reached.node = Machine::kNoInstance; // objeto.ligar executa outros.
        activeHost = nullptr;
        return failure;
    }
};

Machine::Machine() : impl_(std::make_unique<Impl>()) {}

Machine::Machine(const nlohmann::json& data, std::span<const std::string> lights)
    : impl_(std::make_unique<Impl>()) {
    impl_->build(data, lights);
}

Machine::~Machine() = default;
Machine::Machine(Machine&&) noexcept = default;

const Machine::Halt& Machine::lastHalt() const { return impl_->haltAt; }
Machine& Machine::operator=(Machine&&) noexcept = default;

bool Machine::empty() const { return impl_->instances.empty(); }
std::size_t Machine::size() const { return impl_->instances.size(); }

std::uint32_t Machine::find(std::string_view object) const {
    auto found = impl_->byObject.find(std::string(object));
    if (found == impl_->byObject.end()) return kNoInstance;
    return found->second;
}

std::string_view Machine::object(std::uint32_t instance) const {
    if (instance >= impl_->instances.size()) return {};
    return impl_->instances[instance].object;
}

bool Machine::playable(std::uint32_t instance) const {
    if (instance >= impl_->instances.size()) return false;
    return impl_->instances[instance].playable;
}

bool Machine::playable(std::string_view object) const { return playable(find(object)); }

LightMask Machine::controlled() const { return impl_->controlledMask; }

std::span<const NpcState> Machine::npcs() const { return impl_->npcViews; }

void Machine::lay(std::string_view npc, glm::vec3 feet) {
    const std::size_t index = findDef(impl_->npcDefs, npc);
    if (index == static_cast<std::size_t>(-1)) fail("NPC desconhecido no blueprint: " + std::string(npc));
    NpcState& view = impl_->npcViews[index];
    if (view.feet == feet) return;
    view.feet = feet;
    impl_->npcRuntime[index].controlled = true;
}

std::optional<std::string> Machine::advance(double gameSeconds, Host& host) {
    return impl_->advance(gameSeconds, host);
}

std::optional<std::string> Machine::trigger(std::uint32_t instance, Host& host) {
    return impl_->trigger(instance, host);
}

std::optional<std::string> Machine::trigger(std::string_view object, Host& host) {
    return impl_->trigger(find(object), host);
}

void Machine::save(nlohmann::json& out) const {
    using namespace blueprint_detail;
    out = nlohmann::json::object();
    out["versao"] = 1;
    auto objects = nlohmann::json::object();
    for (const auto& instance : impl_->instances) {
        const Program& program = *instance.program;
        auto saved = nlohmann::json::object();
        saved["grafo"] = program.name;
        saved["impressao"] = hex64(program.fingerprint);
        saved["iniciado"] = instance.started;
        saved["parado"] = instance.halted;
        auto variables = nlohmann::json::object();
        for (std::size_t i = 0; i < program.variables.size(); ++i) {
            const Variable& variable = program.variables[i];
            const Value& value = instance.variables[i];
            switch (variable.type) {
            case PinType::Number: variables[variable.name] = value.number; break;
            case PinType::Bool: variables[variable.name] = value.boolean; break;
            case PinType::Text: variables[variable.name] = program.strings.at(value.text); break;
            default: break;
            }
        }
        saved["variaveis"] = std::move(variables);
        auto wires = nlohmann::json::object();
        for (std::size_t w = 0; w < program.events.size(); ++w) {
            const Wire& wire = instance.wires[w];
            const bool interval = program.events[w].op == Op::Interval;
            if (!interval && !wire.waiting) continue;
            auto entry = nlohmann::json::object();
            if (interval) entry["intervalo"] = wire.elapsed;
            if (wire.waiting) {
                entry["espera"] = wire.remaining;
                auto stack = nlohmann::json::array();
                for (auto it = wire.stack.rbegin(); it != wire.stack.rend(); ++it)
                    stack.push_back(program.ids[*it]);
                entry["pilha"] = std::move(stack);
            }
            wires[program.ids[program.events[w].node]] = std::move(entry);
        }
        saved["fios"] = std::move(wires);
        auto once = nlohmann::json::array();
        for (std::size_t k = 0; k < program.onceNodes.size(); ++k)
            if (instance.once[k]) once.push_back(program.ids[program.onceNodes[k]]);
        saved["uma_vez"] = std::move(once);
        auto near = nlohmann::json::array();
        for (std::size_t w = 0; w < program.events.size(); ++w)
            if (program.events[w].op == Op::NpcNear && instance.near[w])
                near.push_back(program.ids[program.events[w].node]);
        if (!near.empty()) saved["perto"] = std::move(near);
        objects[instance.object] = std::move(saved);
    }
    out["objetos"] = std::move(objects);
    auto npcs = nlohmann::json::object();
    for (std::size_t index = 0; index < impl_->npcDefs.size(); ++index) {
        const NpcRuntime& runtime = impl_->npcRuntime[index];
        if (!runtime.controlled) continue;
        const NpcState& view = impl_->npcViews[index];
        auto saved = nlohmann::json::object();
        saved["pes"] = {view.feet.x, view.feet.y, view.feet.z};
        saved["giro"] = view.yaw;
        saved["andando"] = runtime.route.assigned;
        saved["pose"] = view.pose;
        saved["pose_segundos"] = view.poseSeconds;
        if (view.push != glm::vec3{}) saved["empurrao"] = {view.push.x, view.push.y, view.push.z};
        if (!view.mood.empty()) saved["humor"] = view.mood;
        if (!view.gesture.empty()) saved["gesto"] = view.gesture;
        if (!(view.marks == impl_->npcDefs[index].marks)) saved["marcas"] = jsonOf(view.marks);
        if (view.speech) {
            saved["fala"] = *view.speech;
            saved["fala_restante"] = view.speechRemaining;
        }
        if (runtime.route.assigned) {
            saved["lugar"] = runtime.destinationId;
            saved["destino"] = {runtime.destination.x, runtime.destination.y, runtime.destination.z};
            if (runtime.owner < impl_->instances.size())
                saved["dono"] = impl_->instances[runtime.owner].object;
            auto route = nlohmann::json::object();
            auto points = nlohmann::json::array();
            for (const auto& point : runtime.route.points)
                points.push_back({point.p.x, point.p.y, point.p.z, point.climb});
            route["pontos"] = std::move(points);
            route["proximo"] = runtime.route.next;
            route["espera"] = runtime.route.retry;
            saved["rota"] = std::move(route);
        }
        npcs[impl_->npcDefs[index].id] = std::move(saved);
    }
    if (!npcs.empty()) out["npcs"] = std::move(npcs);
}

void Machine::restore(const nlohmann::json& in) {
    using namespace blueprint_detail;
    const std::string root = "Estado dos blueprints";
    checkFields(in, root, {"versao", "objetos"}, {"npcs"});
    if (!in["versao"].is_number() || in["versao"].get<double>() != 1.0)
        fail(root + ": versão desconhecida: " + display(in["versao"]));
    checkObject(in["objetos"], root + ".objetos");

    for (const auto& [key, value] : in["objetos"].items()) {
        (void)value;
        if (!impl_->byObject.contains(key))
            fail(root + ": objeto desconhecido no salvamento: " + key);
    }
    for (const auto& instance : impl_->instances) {
        if (!in["objetos"].contains(instance.object))
            fail("Blueprint " + instance.program->name + ", objeto " + instance.object +
                 ": estado ausente no salvamento");
    }

    struct PendingWire {
        double elapsed = 0;
        bool waiting = false;
        double remaining = 0;
        std::vector<std::uint32_t> stack;
    };
    struct PendingObject {
        bool started = false;
        bool halted = false;
        std::vector<Value> variables;
        std::vector<std::uint8_t> once;
        std::vector<std::uint8_t> near;
        std::vector<PendingWire> wires;
    };
    std::vector<PendingObject> pending(impl_->instances.size());

    auto findNode = [](const Program& program, std::string_view id) -> std::uint32_t {
        for (std::uint32_t i = 0; i < program.ids.size(); ++i)
            if (program.ids[i] == id) return i;
        return Machine::kNoInstance;
    };

    for (std::uint32_t index = 0; index < impl_->instances.size(); ++index) {
        const Instance& instance = impl_->instances[index];
        Program& program = *instance.program;
        const std::string where = "Blueprint " + program.name + ", objeto " + instance.object;
        const auto& saved = in["objetos"][instance.object];
        checkFields(saved, where, {"grafo", "impressao", "iniciado", "parado", "variaveis", "fios", "uma_vez"}, {"perto"});
        if (!saved["grafo"].is_string() || saved["grafo"].get_ref<const std::string&>() != program.name)
            fail(where + ": o grafo salvo não corresponde: " + display(saved["grafo"]));
        if (!saved["impressao"].is_string() ||
            saved["impressao"].get_ref<const std::string&>() != hex64(program.fingerprint))
            fail(where + ": o grafo mudou desde o salvamento");
        if (!saved["iniciado"].is_boolean())
            fail(where + ".iniciado: esperado verdadeiro ou falso");
        if (!saved["parado"].is_boolean())
            fail(where + ".parado: esperado verdadeiro ou falso");
        PendingObject& stage = pending[index];
        stage.started = saved["iniciado"].get<bool>();
        stage.halted = saved["parado"].get<bool>();
        stage.variables.resize(program.variables.size());
        stage.once.assign(program.onceNodes.size(), 0);
        stage.wires.resize(program.events.size());
        stage.near.assign(program.events.size(), 0);
        if (saved.contains("perto")) {
            if (!saved["perto"].is_array()) fail(where + ".perto: esperado uma lista");
            for (const auto& item : saved["perto"]) {
                if (!item.is_string()) fail(where + ".perto: nó inválido: " + display(item));
                const std::string& name = item.get_ref<const std::string&>();
                const std::uint32_t nodeIndex = findNode(program, name);
                if (nodeIndex == Machine::kNoInstance || program.nodes[nodeIndex].op != Op::NpcNear)
                    fail(where + ".perto: nó desconhecido: " + name);
                const std::uint32_t wireIndex = program.nodes[nodeIndex].wire;
                if (wireIndex >= program.events.size() || program.events[wireIndex].node != nodeIndex)
                    fail(where + ".perto: nó desconhecido: " + name);
                stage.near[wireIndex] = 1;
            }
        }

        checkObject(saved["variaveis"], where + ".variaveis");
        if (saved["variaveis"].size() != program.variables.size())
            fail(where + ".variaveis: variáveis diferentes do grafo");
        for (std::size_t v = 0; v < program.variables.size(); ++v) {
            const auto& variable = program.variables[v];
            auto it = saved["variaveis"].find(variable.name);
            if (it == saved["variaveis"].end())
                fail(where + ": variável ausente: " + variable.name);
            stage.variables[v] = parseLiteral(*it, variable.type,
                                              where + ".variaveis." + variable.name, program.strings);
        }

        checkObject(saved["fios"], where + ".fios");
        for (const auto& [wireName, entry] : saved["fios"].items()) {
            const std::uint32_t nodeIndex = findNode(program, wireName);
            if (nodeIndex == Machine::kNoInstance)
                fail(where + ": fio desconhecido: " + wireName);
            const Node& node = program.nodes[nodeIndex];
            if (!isEvent(node.op))
                fail(where + ": fio desconhecido: " + wireName);
            const std::string wireWhere = where + ", fio " + wireName;
            checkFields(entry, wireWhere, {}, {"intervalo", "espera", "pilha"});
            const std::uint32_t w = node.wire;
            PendingWire& wire = stage.wires[w];
            if (entry.contains("intervalo")) {
                if (node.op != Op::Interval)
                    fail(wireWhere + ": intervalo em fio que não é de intervalo");
                if (!entry["intervalo"].is_number() || !std::isfinite(entry["intervalo"].get<double>()) ||
                    entry["intervalo"].get<double>() < 0)
                    fail(wireWhere + ": intervalo inválido");
                wire.elapsed = entry["intervalo"].get<double>();
            }
            if (entry.contains("espera")) {
                if (!entry["espera"].is_number() || !std::isfinite(entry["espera"].get<double>()) ||
                    entry["espera"].get<double>() < 0)
                    fail(wireWhere + ": espera inválida");
                wire.waiting = true;
                wire.remaining = entry["espera"].get<double>();
                if (!entry.contains("pilha") || !entry["pilha"].is_array())
                    fail(wireWhere + ": espera sem pilha");
                if (entry["pilha"].size() > program.stackCapacity)
                    fail(wireWhere + ": pilha excede o limite do blueprint");
                for (const auto& item : entry["pilha"]) {
                    if (!item.is_string())
                        fail(wireWhere + ": nó da pilha inválido: " + display(item));
                    const auto& id = item.get_ref<const std::string&>();
                    const std::uint32_t stacked = findNode(program, id);
                    if (stacked == Machine::kNoInstance)
                        fail(wireWhere + ": nó da pilha desconhecido: " + id);
                    if (!isExecutable(program.nodes[stacked].op))
                        fail(wireWhere + ": nó da pilha não executa: " + id);
                    wire.stack.push_back(stacked);
                }
            } else if (entry.contains("pilha")) {
                fail(wireWhere + ": pilha sem espera");
            }
        }

        if (!saved["uma_vez"].is_array())
            fail(where + ".uma_vez: esperado uma lista");
        for (const auto& item : saved["uma_vez"]) {
            if (!item.is_string())
                fail(where + ": uma_vez inválido: " + display(item));
            const auto& id = item.get_ref<const std::string&>();
            const std::uint32_t nodeIndex = findNode(program, id);
            if (nodeIndex == Machine::kNoInstance ||
                program.nodes[nodeIndex].once == Machine::kNoInstance)
                fail(where + ": uma_vez desconhecido: " + id);
            stage.once[program.nodes[nodeIndex].once] = 1;
        }
    }

    std::vector<NpcState> stagedViews;
    std::vector<NpcRuntime> stagedRuntime(impl_->npcDefs.size());
    stagedViews.reserve(impl_->npcDefs.size());
    for (const auto& def : impl_->npcDefs) stagedViews.push_back(def.initial());
    if (in.contains("npcs")) {
        checkObject(in["npcs"], root + ".npcs");
        for (const auto& [id, saved] : in["npcs"].items()) {
            const std::size_t index = findDef(impl_->npcDefs, id);
            const std::string where = root + ".npcs." + id;
            if (index == static_cast<std::size_t>(-1)) fail(where + ": NPC desconhecido: " + id);
            checkFields(saved, where, {"pes", "giro", "andando", "pose", "pose_segundos"},
                        {"humor", "gesto", "fala", "fala_restante", "lugar", "destino", "dono", "rota", "empurrao", "marcas"});
            NpcState& view = stagedViews[index];
            NpcRuntime& runtime = stagedRuntime[index];
            runtime.controlled = true;
            view.feet = readPoint(saved["pes"], where + ".pes");
            view.yaw = static_cast<float>(numberLiteral(saved["giro"], where + ".giro"));
            if (!saved["andando"].is_boolean()) fail(where + ".andando: esperado verdadeiro ou falso");
            runtime.route.assigned = saved["andando"].get<bool>();
            if (!saved["pose"].is_string()) fail(where + ".pose: esperado texto");
            view.pose = saved["pose"].get<std::string>();
            if (!view.pose.empty() && !validPose(view.pose)) fail(where + ".pose: pose inexistente: " + view.pose);
            view.poseSeconds = static_cast<float>(numberLiteral(saved["pose_segundos"], where + ".pose_segundos"));
            if (view.poseSeconds < 0 && (view.pose.empty() || view.pose != impl_->npcDefs[index].pose))
                fail(where + ".pose_segundos: valor negativo");
            if (saved.contains("empurrao")) view.push = readPoint(saved["empurrao"], where + ".empurrao");
            if (saved.contains("marcas")) view.marks = marksAt(saved["marcas"], where + ".marcas");
            if (saved.contains("humor")) {
                if (!saved["humor"].is_string() || !validMood(saved["humor"].get_ref<const std::string&>()))
                    fail(where + ".humor: expressão inexistente");
                view.mood = saved["humor"].get<std::string>();
            }
            if (saved.contains("gesto")) {
                if (!saved["gesto"].is_string() || !validGesture(saved["gesto"].get_ref<const std::string&>()))
                    fail(where + ".gesto: gesto inexistente");
                view.gesture = saved["gesto"].get<std::string>();
            }
            if (saved.contains("fala") != saved.contains("fala_restante"))
                fail(where + ": fala e fala_restante devem vir juntas");
            if (saved.contains("fala")) {
                if (!saved["fala"].is_string()) fail(where + ".fala: esperado texto");
                view.speech = saved["fala"].get<std::string>();
                view.speechRemaining = static_cast<float>(numberLiteral(saved["fala_restante"], where + ".fala_restante"));
                if (view.speechRemaining < 0) fail(where + ".fala_restante: valor negativo");
            }
            if (runtime.route.assigned) {
                if (!saved.contains("lugar") || !saved["lugar"].is_string() || !saved.contains("destino") ||
                    !saved.contains("rota"))
                    fail(where + ": rota incompleta");
                runtime.destinationId = saved["lugar"].get<std::string>();
                runtime.destination = readPoint(saved["destino"], where + ".destino");
                if (saved.contains("dono")) {
                    if (!saved["dono"].is_string()) fail(where + ".dono: esperado texto");
                    const std::uint32_t owner = impl_->find(saved["dono"].get<std::string>());
                    if (owner == Machine::kNoInstance) fail(where + ".dono: vínculo desconhecido");
                    runtime.owner = owner;
                }
                const auto& route = saved["rota"];
                checkFields(route, where + ".rota", {"pontos", "proximo", "espera"});
                if (!route["pontos"].is_array()) fail(where + ".rota.pontos: esperado uma lista");
                runtime.route.goal = runtime.destination;
                runtime.route.assigned = true;
                for (const auto& raw : route["pontos"]) {
                    if (!raw.is_array() || raw.size() != 4 || !raw[3].is_boolean())
                        fail(where + ".rota.pontos: ponto inválido");
                    Waypoint point{readPoint(nlohmann::json::array({raw[0], raw[1], raw[2]}), where + ".rota.pontos"),
                                   raw[3].get<bool>()};
                    runtime.route.points.push_back(point);
                }
                const auto& next = route["proximo"];
                if (!next.is_number_unsigned() || next.get<std::size_t>() > runtime.route.points.size())
                    fail(where + ".rota.proximo: índice inválido");
                runtime.route.next = next.get<std::size_t>();
                runtime.route.retry = static_cast<float>(numberLiteral(route["espera"], where + ".rota.espera"));
                if (runtime.route.retry < 0) fail(where + ".rota.espera: valor negativo");
            } else if (saved.contains("lugar") || saved.contains("destino") || saved.contains("rota") || saved.contains("dono")) {
                fail(where + ": rota presente com andando falso");
            }
            view.walking = runtime.route.assigned;
        }
    }

    for (std::uint32_t index = 0; index < impl_->instances.size(); ++index) {
        Instance& instance = impl_->instances[index];
        PendingObject& stage = pending[index];
        instance.started = stage.started;
        instance.halted = stage.halted;
        instance.error.clear();
        instance.variables = std::move(stage.variables);
        instance.once = std::move(stage.once);
        instance.near = std::move(stage.near);
        instance.steps = 0;
        instance.stamp = 0;
        std::fill(instance.stamps.begin(), instance.stamps.end(), 0);
        for (std::uint32_t w = 0; w < instance.wires.size(); ++w) {
            Wire& wire = instance.wires[w];
            wire.elapsed = stage.wires[w].elapsed;
            wire.waiting = stage.wires[w].waiting;
            wire.remaining = stage.wires[w].remaining;
            wire.fresh = false;
            wire.waitDue = false;
            wire.stack.clear();
            for (auto it = stage.wires[w].stack.rbegin(); it != stage.wires[w].stack.rend(); ++it)
                wire.stack.push_back(*it);
        }
    }
    impl_->npcViews = std::move(stagedViews);
    impl_->npcRuntime = std::move(stagedRuntime);
    impl_->activeHost = nullptr;
    impl_->failure.reset();
    impl_->haltAt = {};
}

} // namespace venn
