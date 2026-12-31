#pragma once
#include "../audio/acoustics.hpp"
#include "../gameplay/footing.hpp"
#include "../gameplay/mark.hpp"
#include "../world/navigation.hpp"
#include "../world/origin_frame.hpp"
#include <glm/gtc/quaternion.hpp>
#include <nlohmann/json_fwd.hpp>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace venn {
struct View;
struct WeatherConditions;

enum class Sense : uint8_t {
    Sight, Hearing, Smell, Vibration, Temperature, ElectricField, Breathing, Heartbeat, Air, Water,
    Memories, Emotions, Thoughts, Count
};
enum class Agent : uint8_t { Shot, Light, Sun, Fire, Sound, Cold, Dark, Count };

// Espécie lida de criaturas/<id>.json. Medidas em metros e segundos; referências já viraram índices,
// e o que o rascunho deixou em branco fica sem efeito.
struct Species {
    enum class Gait : uint8_t { Floor, Wall, Ceiling, Gap, Flight, Count };
    enum class Clip : uint8_t { Idle, Walk, Alert, Attack, Recoil, Pain, Death, Mutation, Flee, Withdraw, Count };
    enum class Condition : uint8_t { Always, Never, Time, Dark, Light, Presence, Wound, Silence, Noise, Count };
    enum class Cause : uint8_t { Loss, Time, Feeding, Exposure, Count };
    enum class Vitality : uint8_t { Alive, Wounded, Dead, Count };
    enum class Keep : uint8_t { Sound, Position, Threat, Place, Habit, Count };
    enum class Chore : uint8_t { Rest, Patrol, Feed, Return, Count };
    enum class When : uint8_t { Always, Sound, Sight, Presence, Wound, Threat, Light, Silence, Count };
    enum class Conduct : uint8_t {
        Routine, InvestigateSound, Approach, Avoid, FleeWound, Retaliate, RecognizeThreat, Hide, LearnHabits,
        Trap, Hunt, Plan, InvestigateClues, ProvokeTest, PreparePlan, Count
    };
    enum class SkillKind : uint8_t { Attack, Passive, Regrowth, Count };

    // O que deixa de funcionar bem sem a parte; `index` é de Sense, de Gait ou da lista de habilidades.
    enum class Need : uint8_t { Sense, Gait, Skill, Count };
    struct Dependency { Need need; int index; float gain; }; // gain 0: para.
    struct Part {
        std::string id, name;
        std::vector<std::string> meshes, bones;
        float resistance;
        float vital = 1; // Quanto da vida leva cada ponto de dano nela.
        bool lethal, detaches;
        std::vector<Dependency> dependents;
    };
    struct Moment { Condition condition; float value; };
    struct Stage {
        std::string id, name;
        float resistance; // Dano que aguenta; um segundo de exposição vale 1.
        Moment begins, ends;
        std::vector<Agent> harms;
        std::vector<int> skills;
    };
    struct Form { std::string id, name; std::vector<int> parts; };
    struct Limb { bool stage; int index; };
    struct Mutation {
        std::string id, name;
        std::optional<Cause> cause;
        std::vector<int> parts; // Perdas que contam; vazio conta todas.
        float amount;           // Perdas, segundos ou quantidade que a causa pede.
        std::optional<Vitality> state;
        std::string food;
        std::optional<Agent> agent;
        float transition;
        std::vector<Limb> removes, adds;
        int form;
        std::vector<int> frees;
    };
    struct Organ {
        enum class Source : uint8_t { Body, Environment, Part, Stage } source;
        int index; // Parte ou estágio.
        Sense sense;
        float range, threshold, angle; // angle: graus do cone inteiro.
        bool through;
    };
    struct Task { Chore chore; float seconds; };
    struct Behaviour { When when; Conduct conduct; float pace; };
    struct Skill {
        std::string id, name;
        std::optional<SkillKind> kind;
        bool exclusive, free;
        std::vector<int> parts, stages;
        std::optional<Sense> sense;
        bool noisy, leavesTrace;  // custo "faz_ruido"; evidência preenchida.
        bool deafened, dazzled;   // limitações "ruido_forte" e "luz_forte".
        int destruction;          // PD
        float range, windup, lunge, recoil, recharge, damage, arc;
        int regrows;              // Parte que volta; -1 nas demais.
        float regrowSeconds, regrowLife;
    };
    struct Model { std::string resource; float height, radius, scale; bool zUp; };

    std::string id, name, published;
    uint64_t content = 0; // Muda com qualquer campo jogável da ficha.
    bool diesWithHost = false;
    bool bodiless = false; // Age por estágios de manifestação, não por partes.
    Model model;
    float life = 1;
    std::vector<Part> parts;
    std::vector<Stage> stages;
    std::vector<Form> forms;
    std::vector<Mutation> mutations;
    std::array<std::optional<float>,size_t(Gait::Count)> speeds;
    float clearance = 0; // Folga por onde passa em fresta.
    std::string animations;
    std::array<std::string,size_t(Clip::Count)> clips;
    float stride = 0;
    std::vector<Organ> senses;
    std::array<bool,size_t(Keep::Count)> keeps{};
    float memorySeconds = 0;
    std::vector<Task> routine;
    std::vector<Behaviour> behaviours;
    std::vector<Skill> skills;
    bool leavesTrail = false; // Assinatura preenchida.
    std::vector<std::string> counters;

    // Lançam std::runtime_error com o caminho do campo. Um rascunho serve se tiver uma parte ou um estágio.
    static Species load(const std::string& path);
    static Species parse(const nlohmann::json& json);
};

// Identificadores do JSON, na ordem de cada enum.
template<class E> struct Catalog;
template<> struct Catalog<Sense> { static constexpr std::array ids{"visao", "audicao", "olfato", "vibracao",
    "temperatura", "campo_eletrico", "respiracao", "batimentos", "ar", "agua", "memorias", "emocoes", "pensamentos"}; };
template<> struct Catalog<Agent> { static constexpr std::array ids{"tiro", "luz", "sol", "fogo", "som", "frio", "escuro"}; };
template<> struct Catalog<Species::Gait> { static constexpr std::array ids{"chao", "parede", "teto", "fresta", "voo"}; };
template<> struct Catalog<Species::Clip> { static constexpr std::array ids{"parado", "andar", "alerta", "ataque",
    "recuo", "dor", "morte", "mutacao", "fuga", "recolhido"}; };
template<> struct Catalog<Species::Condition> { static constexpr std::array ids{"sempre", "nunca", "tempo", "escuro",
    "luz", "presenca", "ferida", "silencio", "ruido"}; };
template<> struct Catalog<Species::Cause> { static constexpr std::array ids{"perda", "tempo", "alimentacao", "exposicao"}; };
template<> struct Catalog<Species::Vitality> { static constexpr std::array ids{"viva", "ferida", "morta"}; };
template<> struct Catalog<Species::Keep> { static constexpr std::array ids{"som", "posicao", "ameaca", "lugar", "habito"}; };
template<> struct Catalog<Species::Chore> { static constexpr std::array ids{"repousar", "rondar", "alimentar", "voltar"}; };
template<> struct Catalog<Species::When> { static constexpr std::array ids{"sempre", "som", "visao", "presenca",
    "ferida", "ameaca", "luz", "silencio"}; };
template<> struct Catalog<Species::Conduct> { static constexpr std::array ids{"rotina", "investigar_som", "aproximar",
    "evitar", "fugir_ferida", "revidar", "reconhecer_ameaca", "esconder", "aprender_habitos", "armar_armadilha",
    "cacar", "planejar", "investigar_pistas", "provocar_teste", "preparar_plano"}; };
template<> struct Catalog<Species::SkillKind> { static constexpr std::array ids{"ataque", "passiva", "regeneracao"}; };
template<> struct Catalog<Species::Need> { static constexpr std::array ids{"sentido", "deslocamento", "habilidade"}; };

template<class E> const char* idOf(E value) {
    static_assert(Catalog<E>::ids.size() == size_t(E::Count));
    return Catalog<E>::ids[size_t(value)];
}
template<class E> std::optional<E> fromId(std::string_view id) {
    static_assert(Catalog<E>::ids.size() == size_t(E::Count));
    for (size_t i = 0; i < Catalog<E>::ids.size(); ++i) if (id == Catalog<E>::ids[i]) return E(i);
    return std::nullopt;
}

// Exemplar posto numa ocorrência: um item de `criaturas`.
struct Individual {
    struct Memory { Sense sense; glm::vec3 point; };
    struct Territory { glm::vec3 center; float radius; };
    std::string id;
    glm::vec3 position{};
    float yaw = 0; // Radianos; no JSON, `direcao` vem em graus.
    std::vector<std::pair<std::string,float>> wounds; // Fração da resistência de uma parte ou estágio.
    std::vector<Memory> memory;
    std::vector<std::string> traumas;
    std::array<float,size_t(Agent::Count)> adaptation = [] {
        std::array<float,size_t(Agent::Count)> a; a.fill(1); return a;
    }();
    std::optional<Territory> territory;
    std::string host;

    static Individual parse(const nlohmann::json& json);
};

// Luz artificial e sol num ponto, de 0 a 1.
struct Ambient {
    virtual ~Ambient() = default;
    virtual float light(glm::vec3 p) const = 0;
    virtual float sun(glm::vec3 p) const = 0;
};
struct Emission { Sense sense; float strength; }; // O quanto a presença se deixa perceber agora, de 0 a 1.
struct Presence {
    int id;
    glm::vec3 point; // Centro do corpo.
    float radius;    // Contato com um bote.
    std::span<const Emission> emits;
    std::string_view food; // Vazio: não é alimento.
    int token = -1; // Identidade da cena; não é o slot de contato.
};
struct Noise { glm::vec3 point; float loudness; std::size_t helpPulse = 0; };

// O mundo num quadro. Navegação e acústica já acompanham `view`; `presences` não traz a própria criatura.
struct World {
    const Room& room;
    const View& view;
    Navigator& navigation;
    const Terrain& terrain;
    const Acoustics* acoustics; // Nulo: o som atravessa tudo.
    const Ambient& ambient;
    std::span<const Presence> presences;
    std::span<const Noise> noises;
    const WeatherConditions* weather = nullptr;
};

// Linha de visão livre contra a geometria viva.
bool visible(const Room& room, const View& view, glm::vec3 from, glm::vec3 to);

// Um ouvido no quadro atual. O campo de som só é calculado se algo puder ser ouvido, e nada passa de um
// quadro ao outro: o resultado não depende do que já foi escutado.
class Ear {
public:
    void reset() { ready = false; }
    float gain(const Acoustics& acoustics, glm::vec3 ear, glm::vec3 source, float range);
private:
    Acoustics::Field field;
    float reach = 0;
    bool ready = false;
};

// Força com que `strength` chega ao órgão; 0 fora do alcance, do ângulo, da vista ou abaixo do limiar.
float sensed(const Room& room, const View& view, const Acoustics* acoustics, Ear& ear, const Species::Organ& organ,
             glm::vec3 at, float yaw, glm::vec3 source, float strength, const WeatherConditions* weather = nullptr);

// Vida e partes de um corpo. Serve sozinho a quem conduz a criatura por fases próprias.
class Wounds {
public:
    explicit Wounds(const Species& species);
    struct Result { bool lost = false, dead = false; };
    // Tira vida e, com `part` >= 0, fere também a parte.
    Result hit(int part, float amount);
    void mark(int part, float share); // Fração da resistência já perdida, sem tirar vida.
    void heal(int part);
    void spend(float amount) { life_ -= amount; }
    void revive();
    void present(int part, bool there) { parts[part].there = there; }
    bool there(int part) const { return parts[part].there; }
    float life() const { return life_; }
    bool hurt() const;
    bool lost(int part) const { return parts[part].lost; }
    bool usable(int part) const { return parts[part].there && !parts[part].lost; }
    // Continua no corpo, mesmo inutilizada.
    bool attached(int part) const;
    bool dropped(int part) const { return parts[part].dropped; } // Arrancada por um golpe: a peça está na cena.
    float wound(int part) const { return parts[part].wound; }
    float share(int part) const; // Quanto da parte está ferido, de 0 a 1.
    // Uma ferida por parte machucada que continua no corpo; os textos são da espécie.
    MarkList marks() const;
    // Quanto resta de um sentido, deslocamento ou habilidade: 1 inteiro, 0 parado.
    float gain(Species::Need need, int index) const;

    void save(nlohmann::json& out) const;
    void restore(const nlohmann::json& in);

private:
    struct Part { float wound = 0; bool lost = false, there = true, dropped = false; };
    const Species* species;
    std::vector<Part> parts;
    float life_;
};

// Preparo, bote e recuo de um ataque. O preparo nunca é instantâneo: todo bote é anunciado.
struct Strike {
    enum class Phase : uint8_t { Idle, Windup, Lunge, Recoil, Count } phase = Phase::Idle;
    float time = 0;
    static constexpr float leastWindup = .15f;

    static float duration(const Species::Skill& skill, Phase phase);
    void enter(Phase next) { phase = next; time = 0; }
    // Verdadeiro quando a fase acabou e a seguinte começou.
    bool advance(const Species::Skill& skill, float dt);
    static glm::vec3 path(glm::vec3 origin, glm::vec3 end, float arc, float t);
    // Posição, de 0 a 1 no trecho, em que ele mais se aproxima de um alvo tocado.
    static std::optional<float> touches(glm::vec3 from, glm::vec3 to, glm::vec3 target, float radius);
};

struct Percept {
    int presence = -1; // Slot de amostragem; pode durar entre duas escutas.
    int source() const; // Slot reconhecido pela percepção, ou -1 para pista anônima.
    Sense sense{};
    float strength = 0, distance = 0;
    glm::vec3 point{};
    bool threat = false, food = false;
    std::size_t helpPulse = 0; // Transitório; válido apenas no avanço corrente.
    int token = -1;
};
struct Memory {
    Species::Keep keep{};
    Sense sense{};
    int presence = -1;
    glm::vec3 point{};
    float left = 0; // Segundos até esquecer; lugares ficam.
    bool examined = false;
    int token = -1;
};
struct Decision {
    enum class Act : uint8_t { Conduct, Attack, Mutate, Exposed, Fall, Dead, Count } act = Act::Conduct;
    Species::Conduct conduct = Species::Conduct::Routine;
    Species::When when = Species::When::Always;
    // Percepção que a motivou, quando houve uma.
    bool prompted = false, remembered = false;
    int presence = -1;
    Sense sense{};
    glm::vec3 point{}; // Aonde vai ou o que encara.
    int token = -1;
    bool operator==(const Decision&) const = default;
};
const char* label(Sense sense);
const char* label(const Decision& decision);
std::string reason(const Decision& decision);

struct CreatureEvent {
    enum class Kind : uint8_t {
        Warning,  // Preparo do ataque: `skill`, alvo e ponto.
        Contact,  // `presence` -1: bateu no cenário. `amount` é o dano.
        Trace,    // Vestígio; `skill` -1 é o rastro da espécie.
        Stage,    // `amount` 1 surgiu, 0 terminou.
        Mutation, // `amount` 0 começou, 1 terminou.
        Lost,     // `part` ou `stage`.
        Noise,    // `amount` é a intensidade.
        Feed,     // Alcançou o alimento `presence`; quem chama o retira e usa feed().
        Death,
        Count
    } kind{};
    int skill = -1, presence = -1, part = -1, stage = -1, mutation = -1, destruction = 0;
    glm::vec3 point{};
    float amount = 0;
    glm::vec3 up{}; // Num ruído de passo, a normal do apoio em `point`; zero nos demais. Não é salva.
};

// Um indivíduo. Só age com o que percebeu por um sentido funcional ou lembra.
class Creature {
public:
    static constexpr float bright = .5f, dark = .15f; // Conta como luz e como escuro.
    static constexpr float loud = .5f;                // Ruído que encobre os demais.
    static constexpr float painSeconds = 5.5f;        // Por quanto tempo reage a um ferimento.

    enum class OrderKind : uint8_t { None, Flee, Investigate, Return, Launch, Count };
    struct Order {
        OrderKind kind = OrderKind::None;
        glm::vec3 point{}, origin{}, end{};
        float left = 0, duration = 0;
    };

    // A espécie precisa durar mais que a criatura.
    Creature(const Species& species, const Individual& individual);

    void advance(const World& world, float dt);
    // `part` -1 fere só a vida. Sem corpo, fere o estágio atual, e só se o agente o afeta.
    void hit(int part, float amount, Agent agent);
    // advance() já conta luz, sol e escuro de onde ela está.
    void expose(Agent agent, float seconds);
    void feed(std::string_view food, float amount);
    void hostDied();
    // Presa por fora: não age nem ataca até o tempo acabar; zero ou menos solta.
    void hold(float seconds);
    // Deixa uma parte vulnerável por fora por `seconds` segundos; zero ou menos limpa.
    void exposePart(int part, float seconds);
    int exposedPart() const { return exposedPartTime_ > 0 ? exposedPart_ : -1; }
    float exposedPartTime() const { return exposedPartTime_; }
    // Ordem externa de deslocamento ou lançamento; sobrescreve a ordem anterior.
    void order(OrderKind kind, glm::vec3 point, float seconds = 12.f);
    OrderKind activeOrder() const { return order_.kind; }
    // Abriga a criatura em um hospedeiro ou a solta no ponto informado.
    void setHosted(bool hosted, glm::vec3 at);
    bool hosted() const { return hosted_; }
    // Esconde ou mostra a criatura; escondida não percebe, não anda nem ataca.
    void setHidden(bool hidden);
    bool hidden() const { return hidden_; }
    // Texto curto do que a criatura está fazendo agora.
    const char* activity() const;
    // Retira um sentido, para a prova de coerência.
    void mute(Sense sense, bool muted) { muted_[size_t(sense)] = muted; }

    // O estado do corpo; os vínculos perceptivos pertencem à cena, não à cápsula.
    void save(nlohmann::json& out, const OriginFrame& frame) const;
    // Em erro, lança com a causa e não altera a criatura.
    void restore(const nlohmann::json& in, const OriginFrame& frame);
    // O estado salvo com outra versão da ficha, ajustado a esta: a vida guarda a proporção, a parte nova vem inteira
    // e a que deixou de existir some.
    [[nodiscard]] nlohmann::json revised(nlohmann::json saved) const;
    void perceivedSources(std::vector<int>& out) const;
    void restorePerceivedSources(std::span<const int> values);

    const Species& species() const { return *species_; }
    const Wounds& wounds() const { return wounds_; }
    bool alive() const { return alive_; }
    bool manifested() const { return !hosted_ && !hidden_ && (!species_->bodiless || stage_ >= 0); }
    glm::vec3 feet() const { return feet_+slip_; } // Onde o corpo toca o piso, a parede ou o teto.
    // Morta e caída, quem a carrega é a física do corpo: ela fica onde for posta e não cai mais por conta própria.
    void lay(glm::vec3 feet);
    bool restrained() const { return exposed_ > 0; } // Presa por `hold`.
    bool laid() const { return laid_; }
    glm::vec3 center() const { return feet()+axis()*(height()*(laid_ ? .14f : .5f)); }
    glm::vec3 up() const { return up_; }           // Normal do apoio.
    // Leva +Z à frente e +Y para fora do apoio; muda sem saltos. No chão é só `yaw`.
    glm::quat orientation() const { return upright_ ? glm::angleAxis(yaw_,glm::vec3(0,1,0)) : stance_; }
    float yaw() const { return yaw_; } // Para onde encara, visto de cima.
    float speed() const { return speed_; }
    int stage() const { return stage_; }
    int form() const { return form_; }
    int mutation() const { return mutation_; }
    float mutationProgress() const;
    // Quanto a parte já voltou a crescer; negativo se não está crescendo.
    float regrowth(int part) const;
    // Quanto resta de um sentido ou de uma habilidade agora; 0 não funciona.
    float acuity(Sense sense) const;
    float power(int skill) const;
    const Strike& strike() const { return attack_.strike; }
    Species::Clip pose() const { return pose_; }
    std::span<const Percept> percepts() const { return percepts_; }
    std::span<const Memory> memory() const { return memory_; }
    const Decision& decision() const { return decision_; }
    // Acumulam até clearEvents().
    std::span<const CreatureEvent> events() const { return events_; }
    void clearEvents() { events_.clear(); }
    // A base da cena mudou: soma d às posições guardadas. Tempos, normais e células de hábitos não mudam.
    void translate(glm::vec3 d) {
        home_ += d, feet_ += d, aim_ += d;
        decision_.point += d;
        attack_.point += d, attack_.origin += d, attack_.end += d;
        order_.point += d, order_.origin += d, order_.end += d;
        task_.from += d, task_.goal += d;
        scheme_.point += d;
        for (auto& percept : percepts_) percept.point += d;
        for (auto& memory : memory_) memory.point += d;
        for (auto& habit : habits_) habit.point += d;
        for (auto& event : events_) event.point += d;
        const auto shift = [&](auto& path) {
            path.goal += d;
            for (auto& point : path.points) point.p += d;
        };
        shift(route_), shift(probe_), shift(trek_), shift(probeTrek_);
        ear_.reset();
    }

private:
    using Conduct = Species::Conduct;
    using When = Species::When;
    using Keep = Species::Keep;
    using Event = CreatureEvent;
    enum class Walk { Moving, Arrived, Blocked };
    enum class Shelter { Far, Hidden, Dark };
    struct Locomotion { Traveler traveler; float speed; Climber climber; bool climbs; }; // `speed` é a do chão.
    struct Cue { bool found = false, remembered = false; int presence = -1; Sense sense{}; glm::vec3 point{}; int token = -1; };
    struct Attack { Strike strike; int skill = -1, target = -1; glm::vec3 point{}, origin{}, end{}; int token = -1; };
    // Andamento da conduta atual; recomeça quando a conduta muda.
    struct Task { glm::vec3 from{}, goal{}; bool set = false; int step = 0; float timer = 0; int feedToken = -1; };
    struct Habit { glm::ivec3 cell; int count; glm::vec3 point; };
    struct Passage { int from, to, count; };
    struct Track { int presence, habit; int token = -1; };
    struct Scheme { bool active = false, ready = false; glm::vec3 point{}; float left = 0; };

    template<class Self, class Archive> static void fields(Self& self, Archive& archive, const OriginFrame& frame);
    template<class Self, class F> static void eachSource(Self& self, F visit);

    float height() const { return species_->model.height; }
    glm::vec3 axis() const { return upright_ ? up_ : stance_*glm::vec3(0,1,0); } // Do contato ao alto do corpo.
    glm::vec3 organ() const { return feet()+axis()*(height()*.65f); }
    float random();
    Event& emit(Event::Kind kind);
    void refreshBody();
    void die();
    void hurt();
    void lose(int part, int stage);
    void strikeStage(float amount);
    void enterStage(int stage);
    bool changes(const Species::Mutation& mutation) const;
    void progress(Species::Cause cause, float amount, auto&& matches);
    bool met(const Species::Moment& moment, float seconds, float wound) const;
    bool hears() const;

    void perceive(const World& world, float dt);
    void remember(Keep keep, const Percept& percept);
    bool feared(int presence) const;
    int habit(glm::vec3 point, glm::ivec3 cell); // Conta uma passagem pelo lugar; -1 se a memória encheu.
    void learn(const OriginFrame& frame);
    int expected() const;
    int frequented() const;
    Cue cue(When when) const;
    bool holds(When when) const;

    void stageStep(float dt);
    bool mutationStep(float dt);
    void regrowthStep(float dt);
    bool attackStep(const World& world, float dt);
    bool orderStep(const World& world, float dt);
    bool beginAttack(const World& world);
    bool fall(const World& world, float dt);
    bool sink(const World& world, float dt);
    void lean();
    void release(const World& world);
    void settle(float dt);
    void decide(const World& world, float dt);
    bool run(const World& world, const Species::Behaviour& behaviour, float dt);
    bool perform(const World& world, const Species::Behaviour& behaviour, Cue& cue, float dt);
    void routine(const World& world, float pace, float dt);
    void wander(const World& world, float pace, float dt);
    bool chase(const World& world, const Cue& cue, float pace, float dt);
    bool escape(const World& world, Conduct conduct, Shelter shelter, glm::vec3 danger, float pace, float dt);
    bool findShelter(const World& world, Shelter shelter, glm::vec3 danger);
    bool scheme(const World& world, float pace, float dt);

    // Único ponto que traduz os deslocamentos da espécie para a navegação; vazio se não consegue andar.
    std::optional<Locomotion> locomotion() const;
    Traveler traveler() const { return {species_->model.radius,height()}; }
    // A espécie tem parede, teto ou voo, mesmo que agora não possa usá-los.
    bool climber() const {
        using Gait = Species::Gait;
        return species_->speeds[size_t(Gait::Wall)] || species_->speeds[size_t(Gait::Ceiling)] ||
               species_->speeds[size_t(Gait::Flight)];
    }
    Walk walk(const World& world, glm::vec3 goal, float pace, float dt);
    glm::vec3 ground(const World& world, glm::vec3 p) const;
    void look(glm::vec3 point, float dt);

    const Species* species_;
    std::string id_;
    glm::vec3 home_;
    float roam_;
    bool wary_;
    std::array<float,size_t(Agent::Count)> adaptation_;

    glm::vec3 feet_;
    float yaw_, speed_ = 0, fallSpeed_ = 0, stride_ = 0, trail_ = 0;
    glm::vec3 up_{0,1,0};
    // Enquanto o corpo gira para acompanhar `up_`; `slip_` leva o contato antigo ao novo sem salto.
    bool upright_ = true;
    glm::quat stance_{1,0,0,0};
    glm::vec3 slip_{}, wish_{}; // `wish_` é a frente pedida no quadro atual.
    float light_ = 0; // Do quadro atual.
    bool alive_ = true;
    Wounds wounds_;
    std::vector<uint8_t> grown_, stageGrown_, stageLost_, freed_;
    std::vector<float> stageWound_, cooldown_, regrow_, progress_;
    std::array<uint8_t,size_t(Sense::Count)> muted_{};
    int stage_ = -1, lastStage_ = -1, form_ = -1, mutation_ = -1;
    float stageTime_ = 0, stageHurt_ = 0, mutationTime_ = 0;
    float hurt_ = 0, deafened_ = 0, quiet_ = 0, listen_ = 0, exposed_ = 0, testRest_ = 0, planRest_ = 0;
    std::array<float,size_t(Conduct::Count)> searchRest_{};
    int chore_ = 0, clues_ = 0, prey_ = -1, preyToken_ = -1;
    float choreTime_ = 0;
    uint32_t rng_;
    Route route_, probe_;
    Footing footing_; // Não é salvo.
    Trek trek_, probeTrek_; // No lugar delas quando a parede, o teto ou o voo funciona.
    Attack attack_;
    Task task_;
    Scheme scheme_;
    std::vector<Percept> percepts_;
    std::vector<Memory> memory_;
    std::vector<Habit> habits_;
    std::vector<Passage> passages_;
    std::vector<Track> tracks_;
    std::vector<Event> events_;
    Decision decision_;
    Species::Clip pose_ = Species::Clip::Idle;
    Order order_{};
    int exposedPart_ = -1;
    float exposedPartTime_ = 0;
    bool hosted_ = false;
    bool hidden_ = false;
    bool laid_ = false; // Não é salvo: quem repõe o corpo a põe de novo.
    glm::vec3 aim_{};
    Ear ear_;
};
} // namespace venn
