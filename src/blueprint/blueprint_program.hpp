#pragma once

// Grafo já lido e conferido: o que a máquina percorre. Interno a blueprint_*.cpp.
#include "blueprint.hpp"

#include <glm/trigonometric.hpp>

#include <deque>
#include <initializer_list>

namespace venn::blueprint_detail {

// Saídas `exec` de um nó: o catálogo recusa mais que isso.
constexpr std::size_t kMaxExits = 3;

[[noreturn]] void fail(std::string message);
std::string display(const nlohmann::json& value);
void checkObject(const nlohmann::json& value, const std::string& where);
void checkFields(const nlohmann::json& value, const std::string& where,
                 std::initializer_list<std::string_view> required,
                 std::initializer_list<std::string_view> optional = {});
std::string requireId(const nlohmann::json& value, const std::string& where);
double numberLiteral(const nlohmann::json& value, const std::string& where);
std::string hex64(std::uint64_t value);
std::uint64_t semanticFingerprint(const nlohmann::json& graph);

enum class Op : std::uint8_t {
    Switch, ObjectActivated, ObjectReceived, Start, Interval, ClockReached,
    Connect, LightOn, LightOff, LightToggle,
    Condition, Sequence, Wait, While, Once,
    Compare, CompareText, And, Or, Not, Add,
    ReadVariable, WriteVariable,
    NpcActivated, NpcNear, NpcArrived, NpcWalk, NpcStop, NpcFace, NpcFacePlayer,
    NpcAnimate, NpcFall, NpcMood, NpcGesture, NpcMovement, NpcSpeak, NpcDistance, NpcWalking, NpcMark, NpcUnmark,
    AnimationPlay, AnimationStop, AnimationWait, AnimationParameter, AnimationTrigger, AnimationState, AnimationWeight, AnimationController,
    Fact, // Evento que chega por Signal: o nó ouve o que o sistema dele avisa.
    ActionAsked, ActionPass, ActionHold, Entered, AimChanged, ForEach,
    TargetValue, TargetStore, TargetDeadline, TargetPick, Calculate,
    Call, CallValue,
};

bool isEvent(Op op);
bool isValue(Op op);
bool isExecutable(Op op);

// Textos fixos de um grafo; o deque não os muda de lugar ao crescer nem ao mover o programa.
using Strings = std::deque<std::string>;

// Maior texto montado durante a partida, em bytes.
constexpr std::size_t kMaxText = 1024;

Value parseLiteral(const nlohmann::json& value, PinType type, const std::string& where, Strings& strings);

struct PinSpec {
    std::string_view name;
    PinType type = PinType::Exec;
    bool required = false;
    bool nonempty = false;
    bool limited = false; // Só aceita de `low` a `high`.
    double low = 0, high = 0;
    std::vector<std::string_view> options; // Vazio: qualquer texto.
};

struct NodeSpec {
    std::string_view name, title, group, kind, target;
    std::vector<PinSpec> inputs, outputs;
    std::vector<std::string_view> operations; // Valores do campo `operacao`; vazio: o nó não tem.
    void (*run)(NodeCall&) = nullptr; // Operação de nodes/; nulo para os nós que a máquina roda.
};

// Tipo que aponta para algo da cena, por parâmetro ou por fio.
bool isReference(PinType type);
// Todos os nós; o índice de um evento é o EventId dele.
std::span<const NodeSpec> catalog();
// Por que o pino recusa o valor; vazio se serve.
std::string pinProblem(const PinSpec& pin, const Value& value);

struct Input {
    enum class Kind : std::uint8_t { None, Literal, Link, Parameter };
    Kind kind = Kind::None;
    PinType type = PinType::Exec;
    std::uint8_t pin = 0; // Saída de valor da origem, contada sem os `exec`.
    std::uint32_t source = 0;
    Value literal;
    const PinSpec* spec = nullptr;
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
    OutRef outs[kMaxExits]; // Saídas `exec`, na ordem do catálogo.
    std::uint32_t data = 0; // Primeira saída de valor: em Instance::cache se o nó é de valor; senão, em Wire::data.
    std::uint8_t dataCount = 0;
    std::uint32_t variable = Machine::kNoInstance;
    std::uint32_t once = Machine::kNoInstance;
    std::uint32_t wire = Machine::kNoInstance;
    std::uint8_t outCount = 0;
    std::uint8_t operation = 0;
    std::uint8_t valuePins = 0; // Pinos de valor, em ordem: cada um é o slot de mesmo número.
    const NodeSpec* spec = nullptr;
    std::uint32_t loop = 0; // De fluxo.para_cada: posição em Wire::loops.
};

struct EventInfo {
    std::uint32_t node = 0;
    Op op = Op::Start;
    std::string_view target;
    EventId event = 0;
    int filter = -1, group = -1; // Pinos comparados com Signal::filter e Signal::about.
    int animatedNpc = -1; // Referência opcional dos eventos de animação.
};

struct Variable {
    std::string name;
    PinType type = PinType::Number;
    bool adjustable = false;
    bool shared = false;      // Vale para a partida toda, com o mesmo nome em qualquer grafo.
    std::uint32_t common = 0; // De `shared`: posição em Machine::Impl::common.
    Value initial;
};

struct Parameter {
    std::string name;
    PinType type = PinType::Light;
};

// Pose em que o NPC está caído no chão; o nó derrubar a usa e o andar a tira.
constexpr std::string_view kFallPose = "Caindo";
// Pose sentada: o NPC levanta antes de andar.
constexpr std::string_view kSitPose = "Sentado";

bool validPose(std::string_view name);
bool validGesture(std::string_view name);
bool validMood(std::string_view name);
// Força de um golpe em N·s, de 0 a 300. NaN não passa.
inline bool validForce(double force) { return force >= 0 && force <= 300; }

struct NpcLine {
    std::string id, text;
    std::optional<std::string> title;
    float seconds = 1.8f;
};

struct NpcDef {
    std::string id;
    std::string name;
    glm::vec3 feet{};
    float yaw = 0, height = 1.7f, radius = .25f;
    float speed = NpcState::defaultSpeed;
    std::string pose;    // Vazia: parado.
    float pushYaw = 0, pushForce = 0; // Golpe de quem começa caído: giro em graus a partir da frente e N·s.
    std::optional<int> voice;
    std::vector<NpcLine> lines;
    std::vector<std::string> movements; // Estados livres do movimento configurado para este NPC.
    MarkList marks; // Marcas da planta; a máquina parte delas.

    const std::string& displayName() const { return name.empty() ? id : name; }
    bool hasMovement(std::string_view state) const {
        for (const auto& item : movements)
            if (item == state) return true;
        return false;
    }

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
    Strings strings;
    std::vector<std::uint32_t> onceNodes;
    std::vector<PinType> dataTypes;  // Saídas de valor de eventos, ações e fluxos.
    std::vector<PinType> cacheTypes; // Saídas dos nós de valor.
    std::uint32_t loops = 0;
    std::vector<std::uint8_t> reachable;
    std::uint32_t stackCapacity = 1;
    bool hasEvent = false;
    bool hasReceived = false;
    bool hasPlayer = false;
};

// Entrada de valor `slot` do nó: 0 é `a`, 1 é `b`, e as demais ficam em Program::extraInputs a partir de `extra`.
inline Input& inputAt(Program& prog, Node& node, std::uint32_t slot) {
    if (slot < 2) return slot == 0 ? node.a : node.b;
    return prog.extraInputs[node.extra + slot - 2];
}
inline const Input& inputAt(const Program& prog, const Node& node, std::uint32_t slot) {
    if (slot < 2) return slot == 0 ? node.a : node.b;
    return prog.extraInputs[node.extra + slot - 2];
}

// Pinos de valor de npc.marcar depois do NPC, na ordem do slot; npc.limpar_marcas usa só o primeiro.
constexpr std::string_view MarkPins[] = {"tipo", "parte", "lado", "altura", "raio", "forca", "idade"};
std::string markPinProblem(std::string_view pin, const Value& value);
void setMarkPin(Mark& mark, std::uint32_t slot, const Value& value);
void placeMark(MarkList& marks, const Mark& mark);
MarkList marksAt(const nlohmann::json& value, const std::string& where);

std::size_t findVariable(const Program& prog, std::string_view name);
Program parseGraph(const nlohmann::json& graph, const std::string& name);

glm::vec3 readPoint(const nlohmann::json& value, const std::string& where);
void parseNpcs(const nlohmann::json& data, std::vector<NpcDef>& out);
void parseLugares(const nlohmann::json& data, std::vector<LugarDef>& out);
bool sameHouse(std::string_view a, std::string_view b);
const NpcLine* findLine(const NpcDef& def, std::string_view query);

std::size_t findDef(const auto& defs, std::string_view id) {
    for (std::size_t i = 0; i < defs.size(); ++i) if (defs[i].id == id) return i;
    return static_cast<std::size_t>(-1);
}

} // namespace venn::blueprint_detail
