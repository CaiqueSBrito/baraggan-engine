#pragma once

// Execução dos grafos. Interno a blueprint_*.cpp: blueprint_machine.cpp monta e roda, blueprint_world.cpp cuida de
// alvos, eventos e propriedades, blueprint_save.cpp grava e lê.
#include "blueprint_program.hpp"
#include "../world/navigation.hpp"
#include "../intelligence/intelligence.hpp"

#include <array>
#include <map>
#include <unordered_map>

namespace venn {
namespace blueprint_detail {

// Valor guardado entre chamadas, dono do próprio texto. Entre abrir a partida e o primeiro avanço, um alvo lido do save
// está só em `text`, como ID.
struct Slot {
    Value value;
    std::string text;

    Value read() const {
        Value out = value;
        out.text = text;
        return out;
    }
    void put(const Value& next) {
        text.assign(next.text);
        value = next;
        value.text = {};
    }
    void clear() {
        value = {};
        text.clear();
    }
};

// Volta de fluxo.para_cada em andamento.
struct Loop {
    std::vector<Slot> items; // Só o alvo de cada um.
    std::size_t next = 0;
};

// Marca, na pilha, o nó que já começou e continua: fluxo.para_cada no meio da lista.
constexpr std::uint32_t kContinues = 1u << 31;
// Fatos que um nó de evento guarda enquanto o fio dele está ocupado.
constexpr std::size_t kQueue = 8;
// A cena perdeu o relógio com alguém esperando por ele.
constexpr const char* kClockLost =
    "este blueprint espera pelo relógio, e esta cena não tem relógio. Desligue pelo_relogio ou abra uma cena com relógio.";

struct AnimationWait { std::string npc; std::uint32_t execution; };

struct Wire {
    std::vector<std::uint32_t> stack;
    double remaining = 0;
    double elapsed = 0;
    bool waiting = false;
    bool fresh = false;
    bool waitDue = false;
    bool clocked = false; // A espera corre no relógio do jogo.
    bool offered = false; // Ação pedida que ainda pode ser passada adiante.
    bool passed = false;
    std::uint32_t ticket = 0; // Do nó no topo da pilha, que espera um sistema; zero: nenhum.
    std::optional<AnimationWait> animation; // Do nó Aguardar no topo; só o resultado desta execução libera o fio.
    bool holding = false;     // O nó no topo da pilha é acao.segurar, em curso.
    ActionId action{};
    Target held;
    double reach = 0;
    std::vector<Slot> data; // Saídas de valor de eventos, ações e fluxos, como em Program::dataTypes.
    std::vector<Loop> loops;
    std::vector<Slot> queue; // kQueue lugares com as saídas do evento, em anel.
    std::size_t head = 0, queued = 0;
    std::vector<Slot> inside; // Quem está na área de evento.entrou.
    Slot aimed;               // Última mira entregue por mira.mudou.
};

struct Instance {
    std::string object;
    Program* program = nullptr;
    bool rule = false;
    std::uint32_t node = Machine::kNoInstance; // Nó que executava; vazio se parou fora dele.
    std::uint32_t wire = 0;                    // Fio que lê as entradas agora.
    std::vector<std::uint32_t> refs;           // Posição de cada parâmetro na lista do tipo dele.
    std::vector<std::string> names;            // O ID de cada parâmetro.
    std::vector<Slot> initial;                 // Variáveis como o vínculo as deixou.
    std::vector<Slot> variables;
    std::vector<Wire> wires;
    std::vector<std::uint8_t> once;
    std::vector<std::uint8_t> near;
    std::vector<Slot> cache; // Saídas dos nós de valor, como em Program::cacheTypes.
    std::vector<std::uint64_t> stamps;
    std::uint64_t stamp = 0;
    std::uint32_t steps = 0;
    bool started = false;
    bool halted = false;
    bool playable = false;
    bool running = false; // Há um fio dele rodando abaixo na pilha de chamadas.
    std::string error;

    void reset(); // Como no começo da partida, com os espaços reservados.
};

struct HelpRequest {
    intelligence::Observation observation;
    double age{};
    bool fulfilled{};
};
struct NpcPerception {
    std::optional<intelligence::Observation> latest;
    std::optional<HelpRequest> help;
};

struct CognitionPulse {
    double next{};
    std::uint64_t phase{};
    std::uint8_t level{255};
    intelligence::Reason owner{intelligence::Reason::Eligible};
    bool dirty{};
};

struct NpcRuntime {
    Route route;
    glm::vec3 destination{};
    std::string destinationId;
    std::uint32_t owner = Machine::kNoInstance;
    std::uint32_t node = Machine::kNoInstance; // O npc.andar da rota; vazio depois de restaurar.
    float pace = 1;    // Vezes a velocidade do NPC.
    float failTime = 0;
    bool controlled = false;
    std::unique_ptr<NpcPerception> perception;
    intelligence::Execution cognition;
    intelligence::Reason cognitionReason{intelligence::Reason::Eligible};
    std::uint64_t interview{};
    bool explicitOrder{};
    bool reconsiderCompleted{};
    bool retryRoute{};
    double stayed{};                   // Segundos do relógio no destino da regra concluída.
    std::optional<std::size_t> rested; // Regra que cumpriu a permanência e cede a vez.
    bool borrowed{};                   // Outro sistema moveu o corpo no último passo; ver Host::npcPuppet.
};

// Números gravados nos alvos: nome → ID → valor. Zero não ocupa lugar.
using Properties = std::map<std::string, std::map<std::string, double, std::less<>>, std::less<>>;
bool grouped(const Properties& properties, const Targets& targets, const Target& target, std::string_view group);
// Quem é do grupo, do sistema ou por propriedade; cada um uma vez.
void every(const Properties& properties, const Targets& targets, std::string_view group,
           const std::function<void(const Target&)>& visit);

struct Deadline {
    std::string id, name;
    double remaining = 0;
    bool clocked = false, fresh = true;
};

struct Listener {
    std::uint32_t instance = 0, wire = 0;
};

} // namespace blueprint_detail
using namespace blueprint_detail;

// Estado de uma chamada de nodes/: o nó só lê e escreve por NodeCall.
struct NodeCall::Frame {
    std::string_view owner;
    std::span<Slot> outs;
    const Properties& properties;
    Ticket ticket;
    std::array<Value, 8> in{};   // Pinos de valor.
    std::array<bool, 8> given{}; // Pino ligado ou com valor no grafo.
    int exit = -1;               // Saída escolhida; -1 termina o fio.
    bool parked = false;
    std::string reason; // Motivo da parada; vazio se não parou.
};

struct Machine::Impl {
    std::vector<Program> programs;
    std::vector<Instance> instances; // Por ID do dono, a ordem de entrega dos eventos.
    std::unordered_map<std::string, std::uint32_t> byObject;
    std::vector<std::string> lights;
    LightMask controlledMask, wiredMask;
    std::optional<std::string> failure; // Primeiro erro ainda não devolvido.
    Machine::Halt failureAt, haltAt;
    std::vector<NpcDef> npcDefs;
    std::vector<LugarDef> lugarDefs;
    std::vector<NpcState> npcViews;
    std::vector<NpcRuntime> npcRuntime;
    std::shared_ptr<const intelligence::Package> intelligencePackage;
    std::vector<const intelligence::Profile*> intelligenceProfiles;
    intelligence::Monitor intelligenceMonitor{};
    std::vector<CognitionPulse> intelligencePulses;
    double intelligenceTime{};
    double clockStep{};                // Segundos do relógio neste avanço; sem relógio, os do quadro.
    std::optional<double> clockMinute; // Minuto do dia; nulo sem relógio.
    std::vector<std::size_t> intelligenceArrivals;
    std::vector<std::string> commonNames; // Variáveis de partida.
    std::vector<PinType> commonTypes;
    std::vector<Slot> commonInitial, common;
    Properties authored, properties;
    std::vector<Deadline> deadlines;
    std::vector<std::vector<Listener>> listeners; // Por EventId, os fios que ouvem o fato.
    std::vector<Listener> askers;                 // Os de acao.pedida.
    std::optional<double> clockAt;                // Relógio no último avanço.
    bool unresolved = false;                      // Há alvo lido do save só pelo ID.
    std::vector<std::pair<double, Target>> found; // Rascunho de quem escolhe ou percorre um grupo.
    std::vector<Target> present;                  // Rascunho de evento.entrou.
    std::vector<std::pair<double, std::uint32_t>> asked; // Rascunho de `request`: prioridade e posição em askers.
    Host* host = nullptr; // Nulo fora de uma chamada.
    Systems* scene = nullptr;
    Systems none; // De quem roda sem sistemas: só a fila de eventos.

    std::uint32_t find(std::string_view object) const;
    void build(const nlohmann::json& data, std::span<const std::string> lights, std::span<const std::string> cited);

    void enter(Host& next);
    struct Turn; // Uma chamada de fora em curso; dentro dela, outra é erro de quem programou o nó.
    std::optional<std::string> leave(); // Devolve o primeiro erro e o esquece.
    void adopt(std::vector<Instance>&& loaded); // Troca pelos lidos do save.
    void halt(Instance& instance, const std::string& reason, bool atNode = false);
    // Para no nó, com o tipo dele antes da causa.
    void refuse(Instance& instance, std::uint32_t nodeIndex, const std::string& cause);
    bool step(Instance& instance);
    void beginConsumption(Instance& instance, std::uint32_t wireIndex);
    bool timed() const; // Alguém conta o tempo do relógio: a hora do último avanço vai para o save.
    bool given(const Instance& instance, std::uint32_t nodeIndex, std::uint32_t slot) const;
    // Entrada `slot` do nó. Alvo vazio, sumido ou valor fora da faixa param o grafo; confira `halted`.
    Value read(Instance& instance, std::uint32_t nodeIndex, std::uint32_t slot);
    double number(Instance& instance, std::uint32_t nodeIndex, std::uint32_t slot, double otherwise);
    bool flag(Instance& instance, std::uint32_t nodeIndex, std::uint32_t slot);
    // Posição na lista do tipo do pino (luz, vínculo ou NPC); falso se parou.
    bool reference(Instance& instance, std::uint32_t nodeIndex, std::uint32_t slot, std::uint32_t& out);
    bool place(Instance& instance, std::uint32_t nodeIndex, std::uint32_t slot, glm::vec3& at, std::string& id);
    bool store(Instance& instance, std::uint32_t nodeIndex, Slot& slot, const Value& value);
    // Roda um nó de nodes/. As entradas vêm antes; se alguma parar o grafo, o nó não roda.
    bool callNode(Instance& instance, std::uint32_t nodeIndex, NodeCall::Frame& frame);
    void evaluate(Instance& instance, std::uint32_t nodeIndex);
    bool pushOut(Instance& instance, Wire& wire, const Node& node, std::uint8_t output);
    bool npcCommand(Instance& instance, std::uint32_t npc, Host& host, bool take = true);
    void takeNpc(std::uint32_t npc, Host& host);
    void endWalk(std::size_t npc);
    bool beginWalk(std::size_t, glm::vec3, std::string_view id, float pace, std::uint32_t owner, std::uint32_t node, Navigator&, bool waitForPath = false);
    // Onde o NPC para diante do destino de uma regra do perfil, que pode ser o centro de um móvel; nulo: não há lado livre.
    // `kept` é o ponto de uma marcha já começada, mantido enquanto servir.
    std::optional<glm::vec3> profileStop(std::size_t npc, std::size_t place, const Navigator&, std::optional<glm::vec3> kept = {}) const;
    void beginSpeech(std::size_t, const NpcLine&, float, Host&, std::uint64_t interview = 0);
    void stepIntelligence(std::size_t npc, Host& host, double seconds, std::optional<glm::vec3> observer,
                          const std::optional<NpcPuppet>& puppet);
    bool finishIntelligence(std::size_t, std::uint64_t, intelligence::Phase, Host*,
                            intelligence::Reason reason = intelligence::Reason::Eligible);
    void reportIntelligenceController(std::size_t npc, intelligence::Reason owner, std::optional<glm::vec3> destination) const;
    bool cognitiveWalk(std::size_t) const;
    bool cognitiveSpeech(std::size_t) const;
    void runWire(Instance& instance, std::uint32_t wireIndex, Host& host);
    void runNode(Instance& instance, std::uint32_t wireIndex, std::uint32_t nodeIndex, bool continues, Host& host);
    void finishAnimation(std::string_view npc, std::uint32_t execution, bool ended, Host&);
    // Roda o fio e, quando ele termina, os fatos que esperavam por ele.
    void run(Instance& instance, std::uint32_t wireIndex, Host& host);
    bool begin(Instance& instance, std::uint32_t wireIndex, std::span<const Value> data);
    void fireEvent(Instance& instance, std::uint32_t wireIndex, Host& host, std::span<const Value> data = {});
    void fireNpcArrived(std::string_view npc, Host& host);
    void updateNpcs(double seconds, Host& host);
    void updateNear(Host& host);
    std::optional<std::string> advance(double seconds, Host& host);
    std::optional<std::string> trigger(std::uint32_t index, Host& host);

    // blueprint_world.cpp
    Targets* targets(Instance& instance, std::uint32_t nodeIndex); // Nulo: parou, a cena não tem alvos.
    Clock* clock(Instance& instance, std::uint32_t nodeIndex);
    bool alive(const Target& target) const;
    std::string label(const Target& target) const; // Para mensagens.
    bool action(Instance& instance, std::uint32_t nodeIndex, std::uint32_t slot, ActionId& out);
    void resolveSaved();
    // Põe em `found` quem está no grupo, com a distância até `from`, dentro de `radius`, do mais perto ao mais longe.
    void gather(const Targets& targets, std::string_view group, glm::vec3 from, double radius);
    void pick(Instance& instance, std::uint32_t nodeIndex);
    bool startLoop(Instance& instance, Wire& wire, std::uint32_t nodeIndex);
    bool stepLoop(Instance& instance, Wire& wire, std::uint32_t nodeIndex);
    void storeProperty(const std::string& id, std::string_view name, double value);
    void setDeadline(const std::string& id, std::string_view name, double seconds, bool clocked);
    void expire(double seconds, double clockSeconds, Host& host);
    bool hears(Instance& instance, std::uint32_t wireIndex, const Signal& signal);
    bool deliver(const Signal& signal, Host& host);
    void drain(Host& host);
    bool request(ActionId action, const Aim& aim, Host& host, bool early);
    bool awaits(ActionId action, const Actions* actions) const;
    bool resume(const Ticket& ticket, std::size_t exit, Host& host, std::span<const Value> out,
                const std::function<std::string_view()>* apply = nullptr);
    void watchArea(Instance& instance, std::uint32_t wireIndex, Host& host);
    void watchAim(Instance& instance, std::uint32_t wireIndex, Host& host);
    // `before`: o relógio no avanço anterior; nulo no primeiro.
    void watchClock(Instance& instance, std::uint32_t wireIndex, std::optional<double> before, Host& host);
    void hold(Instance& instance, std::uint32_t wireIndex, double seconds, Host& host);
};

struct Machine::Impl::Turn {
    Turn(Impl& m, Host& host) : machine(m) {
        if (m.host) throw std::logic_error("Máquina de blueprints chamada de dentro de um nó; use Systems::signals.");
        m.enter(host);
    }
    ~Turn() { machine.host = nullptr; }
    Turn(const Turn&) = delete;
    Turn& operator=(const Turn&) = delete;
    Impl& machine;
};

} // namespace venn
