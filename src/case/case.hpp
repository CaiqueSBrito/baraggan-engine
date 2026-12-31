#pragma once

#include "../gameplay/clinic.hpp"
#include "../gameplay/devices.hpp"
#include "../gameplay/devices_camera.hpp"
#include "../ui/dossier.hpp"
#include "../gameplay/exploration.hpp"
#include "../actors/fallen.hpp"
#include "../actors/habitat.hpp"
#include "../blueprint/nodes/caso.hpp"
#include "../blueprint/nodes/itens.hpp"
#include "../blueprint/nodes/pessoas.hpp"
#include "content.hpp"
#include "occurrence_spec.hpp"
#include "../gameplay/scene_targets.hpp"
#include "../gameplay/vehicle_rig.hpp"
#include "../ui/tutorial.hpp"
#include <SDL3/SDL_scancode.h>
#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace venn {
struct RestorePose;
class Audio;
class CaseControl;
class Incident;
class Journey;
class Renderer;
class Rubble;
struct Being;
struct Stance;
struct View;

// Falso: ferramenta que o caso ainda não usa; o inventário e a tecla E dizem isso.
bool toolHasFunction(std::string_view tool);

struct Pilot;

// O que falta para uma fala, uma ação ou um desfecho, como `live why` o publica.
struct Requirement {
    std::string id;
    bool met{};
    nlohmann::json expected, actual;
    std::string fix;
};

// Uma ocorrência. Sozinha, cumpre as que são só dados: vestígios, criaturas do manifesto, contrato e save. O módulo do
// projeto deriva dela para pôr em cena um elenco com regras próprias; os ganchos dele são as funções virtuais.
class Case : public Dossier, public BagSheet, public Troupe {
public:
    std::string reportTitle() const override;
    std::vector<Line> reportLines() const override;
    Notebook::Sources sources() override;
    std::string controls() const override;
    std::string stakes() const override;
    std::string bagTitle() const override;
    std::vector<Line> bagLines() const override;
    Row bagRow(std::string_view item, int held) const override;
    std::string tip() const override { return "F2 pula a rota guiada"; }
    Story& story() const { return *systems_->story; }
    std::string_view page() const { return systems_ ? systems_->story->page() : std::string_view{}; } // Folha aberta; vazio: nenhuma.
    std::filesystem::path file() const; // Do save desta ocorrência.
    Case(const Room& room, const OccurrenceSpec& spec, Playable who, std::span<const CastMember> cast = {});
    ~Case() override = default;
    // A do manifesto: a do módulo aberto, se ele pede um elenco.
    static std::unique_ptr<Case> open(const Room& room, const OccurrenceSpec& spec, Playable who);
    // Relógio do caso em horas (0 a 24), correndo a clockScale desde o início da ocorrência.
    float hours() const;
    // O mesmo relógio em segundos: quanto correu nesta partida e a hora do dia em que ela começou.
    double seconds() const { return double(state.elapsed)*clockScale; }
    double played() const { return double(state.elapsed) - clockJumps_; }
    virtual void skip(double gameSeconds);
    void sampleRain(double total, bool align = false);
    bool tracksRain() const noexcept { return rainAligned_; }
    double step() const { return step_; } // Ver Clock::step.
    double startSecond() const { return startSeconds; }
    // Moradores do elenco, mortos e criaturas, para os alvos dos blueprints.
    virtual void beings(std::vector<Being>& out) const;
    // Onde um golpe pega o elenco ou uma criatura do manifesto.
    std::optional<SceneTargets::Touch> touch(glm::vec3 from, glm::vec3 way, float reach) const;
    const Playable& who() const { return who_; }
    // Quem joga num lugar pelo id; id inexistente é erro de dados.
    static Playable playerIn(const Room& room, std::string_view id);
    virtual void arrive(Exploration&); // A partida nova: as portas que começam trancadas.
    GameState state;
    // Soma d a tudo que a ocorrência guarda em posição no mundo; o Habitat vivo é dono do SceneBeasts.
    virtual void translate(glm::vec3 d);
    Habitat* habitat() const;
    // Golpe na estrutura, na ordem em que aconteceu. Os valores padrão são os de um tiro.
    struct Impact {
        glm::vec3 point;
        uint32_t destruction = 5, centimeters = 46; // PD e raio do rombo.
        bool creature = false; // Não foi o jogador.
        glm::vec3 normal{}; // Só para a poeira; não vai para o save.
    };
    virtual bool props(const Target& /*who*/) const { return false; } // É um apoio que ainda não cedeu.
    virtual glm::vec3 giveWay(int /*force*/, float /*radius*/) { return {}; } // O apoio cede neste quadro; devolve onde.
    // O ponto está dentro de uma parede ou de um piso da casa, e não de móvel, porta ou terreno.
    bool structural(glm::vec3 contact) const;
    static constexpr size_t shotLimit = 12, breachLimit = 12; // Os mesmos de scene/incident.py.
    static constexpr size_t impactLimit = 1024; // Com os herdados do mundo, que não contam nesses limites.
    std::vector<Impact> impacts;
    std::uint32_t inherited{}; // Os primeiros de `impacts`, que a casa já trazia.
    virtual void ruptured(const Impact& impact); // A casa se abriu: a poeira, o som e o prejuízo.
    struct WallImpact { glm::vec3 point, normal; bool mineral, collapse; };
    std::vector<WallImpact> wallImpacts;
    uint64_t loadRevision{};
    // Mídia que o Incident possui; o caderno desenha fotos e toca cliques com ela.
    void attachMedia(Renderer& renderer, Audio& audio);
    // A tecla espera o jogador andar neste quadro; as outras valem na hora.
    static bool queues(SDL_Scancode key);
    // Chegam às regras na hora, até sentado, pausado ou com um painel do caso aberto.
    static bool instant(SDL_Scancode key);
    bool blocks(SDL_Scancode key) const; // Uma destas não chega às regras agora.
    // Valem até na conversa e com qualquer folha aberta.
    static bool always(SDL_Scancode key);
    void key(SDL_Scancode scancode);
    bool escape();
    // `scene`: os sistemas da cena andam no meio do quadro, depois das teclas e do relógio. Parada ou recém-carregada, não andam.
    void advance(Exploration&, View&, Audio&, Incident&, float dt, const std::function<void()>& scene);
    // Onde os corpos caídos ficam; sem ele, quem cai só muda de pose.
    void attachFallen(Fallen& fallen) { fallen_ = &fallen; }
    // Quem não se sustenta neste quadro, com o golpe que o derrubou. Uma vez por quadro, antes de Actors::animate.
    void downed(std::vector<Downed>& out);
    // O corpo do elenco parou com o quadril sobre `feet`.
    bool lay(std::string_view id, glm::vec3 feet);
    // O corpo de quem ocupa `slot` do estado está caído.
    bool lying(int slot) const { return fallen_ && fallen_->hips(bodyId(slot)).has_value(); }
    // Atualiza as marcas nos corpos do elenco; chamar antes de cada Actors::animate.
    virtual void dress() {}
    // O NPC que o caso encena não obedece aos blueprints de atuação.
    bool claims(std::string_view id) const;
    // O corpo de um NPC encenado que o caso deixa ao perfil dele nos momentos livres; nulo: nunca deixa.
    virtual std::optional<NpcPuppet> puppet(std::string_view) const { return std::nullopt; }
    // `reticle`: posição da mira na tela, de 0 a 1. Devolve o topo das legendas, em pixels.
    float draw(glm::vec2 reticle, const struct Settings& settings);
    // O que o corpo do jogador e a câmera precisam saber do caso neste quadro.
    Stance stance(const View&) const;
    bool paused() const { return (items().bagOpen() && page().empty()) || externalPause_; }
    void setExternalPause(bool paused) { externalPause_ = paused; }
    // Daqui em diante não lê nem escreve o save da ocorrência: os recibos vão à campanha e a sessão grava e carrega.
    void campaign(Journey& journey) { journey_ = &journey; }
    // Como takeLoad: na campanha, o pedido de gravar fica para a sessão.
    std::optional<Ticket> takeSave() {
        if (request_ != Request::Save) return std::nullopt;
        request_ = Request::None;
        return std::exchange(ticket_,{});
    }
    void finishSave(Exploration&, const Ticket&, const std::string& problem);
    // Efeitos que o quadro normal ainda precisa aplicar antes de capturar sem flush.
    virtual bool capturePending() const noexcept { return false; }
    // Antes de guardar o mundo: o que já aconteceu entra no estado.
    void settle(Exploration& player, Audio& audio, Incident& incident) { flush(player,audio,incident); }
    bool casts(std::string_view npc) const { return resident(npc) >= 0; } // Este NPC é um morador do elenco.
    bool stages(std::string_view body) const; // O corpo caído com este id é do elenco ou de uma criatura do manifesto.
    // Escreve em `people` (`mundo.pessoas`) como o elenco está, para o resto do mundo.
    void population(nlohmann::json& people, const View&) const;
    // Aplica ao elenco o que aconteceu aos NPCs dele fora do caso: `people` é `mundo.pessoas.gente`.
    void inherit(const nlohmann::json& people);
    void requestSave() { store({},true); }
    void requestLoad() { store({},false); }
    // A sessão atende o pedido fora de advance; bilhete vazio também é um pedido (menu/F9).
    std::optional<Ticket> takeLoad() {
        if (request_ != Request::Load) return std::nullopt;
        request_ = Request::None;
        return std::exchange(ticket_,{});
    }
    std::string load(Exploration&, View&, Incident&, const Case& previous, RestorePose* pose = nullptr);
    void finishLoad(Exploration&, View&, Audio&, const Ticket&, const std::string& problem);
    // Grava ou carrega no próximo avanço e responde ao bilhete do blueprint que pediu, se houver um.
    void store(const Ticket& ticket, bool saving) { request_ = saving ? Request::Save : Request::Load; ticket_ = ticket; }
    const std::string& feedback() const { return feedback_; }
    // Aviso de blueprint: aparece no próximo quadro do caso, depois das teclas.
    void notice(std::string_view text, float seconds);
    uint64_t saveRevision() const { return saveRevision_; }
    enum class Outcome : uint8_t { Open, Success, Partial, Failure };
    // Os de `Story`, na ordem de Outcome, sem Open.
    static constexpr std::array<std::string_view, 3> outcomeNames{"sucesso", "parcial", "fracasso"};
    static constexpr std::array<std::string_view,3> watchers{"camera","sensor","armadilha"}; // Itens que registram; o save guarda o lugar deles aqui.
    // Nas gravações, os índices abaixo deste são do elenco; as criaturas do manifesto vêm depois. Faz parte do save.
    static constexpr int castSlots = 5;
    static constexpr float cabEyes = 1.48f; // Metros do assento da cabine aos olhos.
    Outcome outcome() const;
    bool finished() const { return systems_ && !story().result().empty(); }
    int due() const; // O que o resultado paga; em aberto ou no fracasso, nada.
    virtual double fact(std::string_view name) const; // Ver partida.dado.
    bool recordPayment(int) const;            // Põe o recebido já no arquivo; falso: não deu para gravar.
    virtual const char* speech() const { return nullptr; } // A fala de `state.speaking`; nulo: ninguém fala.
    virtual float speechRemaining() const { return 0.f; }
    bool allowsInteraction(const Exploration&) const;
    bool seated() const;
    void steer(float input, float dt) { vehicle_.steer(input,dt); } // Volante e rodas, de quem está sentado.
    float steering() const { return vehicle_.steering(); }
    // O veículo da partida, com perfil de condução: o assento, a caçamba e os pontos junto dele passam a ser dele.
    void drives(class Driving* car) { car_ = car; }
    bool driven() const { return car_; }
    glm::vec3 onVehicle(glm::vec3 rest) const; // Um ponto da planta junto à vaga original, onde o veículo está agora.
    float vehicleTurn() const;                 // Quanto ele girou, em radianos de +X para +Z.
    void swing(VehiclePart::Kind door);
    bool boardCab(); // Chegada já embarcada no veículo; falso: ele não anda.
    enum class DoorVisit : uint8_t { Waiting, Knocked, Open, Received }; // Os valores de `recepcao`, da regra que recebe o jogador.
    DoorVisit visit() const;
    bool watching() const; // Uma regra corre o relógio.
    void wake(); // Devolve o relógio ao normal: algo pede o jogador.
    std::optional<People::State> condition(std::string_view) const override { return std::nullopt; }
    std::string_view shouldered() const override { return {}; }
    void change(std::string_view, Condition, Harm) override {}
    void bury(std::string_view, bool) override {}
    void bandage(std::string_view, bool) override {}
    bool carry(std::string_view) override { return false; }
    bool settle(const Target&, const View&) override { return false; }
    std::string_view elsewhere() const override { return "Na caçamba da picape: F7 para ir para casa."; }
    bool handsFree() const override;
    const People::Aid* aid() const; // O socorro começado; nulo: nenhum.
    virtual void rebuild() {} // A casa mudou de peças.
    // O elenco passa a viver na casa, agora e a cada sessão carregada. `acoustics` dura até o fim da partida.
    virtual void inhabit(const Acoustics& /*acoustics*/) {}
    virtual void reroute() {} // A geometria mudou: quem anda refaz o caminho.
    virtual void behave(const Exploration&, const View&, float /*dt*/) {} // O quadro do elenco, depois do da partida; 0: parado.
    virtual std::unique_ptr<Pilot> pilot(unsigned fps) const; // O roteiro automático de --resgate.
    // Um aparelho com o painel aberto: as teclas que ele não usa seguem para a ocorrência.
    bool operating() const;
    bool handsBusy() const; // Um aparelho, a entrevista ou a escrita no caderno ocupam as mãos.
    bool pointerOpen() const;
    bool monitorOpen() const;
    bool photoMode() const;
    bool talking() const { return systems_ && !story().talking().empty(); }
    bool topicAllowed(std::string_view npcId, const nlohmann::json& when) const override;
    void talkClosed() override;
    std::string_view shown() const { return noticeHold_ > 0.f ? std::string_view(notice_) : feedbackHold_ > 0.f ? std::string_view(feedback_) : std::string_view{}; }

protected:
    friend struct Pilot;
    friend class CaseControl;
    friend class Journey;
    friend struct CaseSnapshot;
    enum class Request : uint8_t { None, Save, Load };
    struct Sample {
        uint8_t kind{}; // Em `watchers`.
        glm::vec3 origin{}, position{};
        float elapsed{};
        int actor = -1; // A partir de castSlots, uma criatura do manifesto.
    };
    // Golpe recente em alguém: vale para o corpo que começar a cair logo depois.
    struct Blow { std::string id; ragdoll::Impulse impulse; int frames{}; };

    static constexpr float clockScale = 12.f;
    static constexpr std::size_t maximumSamples = 512;
    static constexpr std::array deviceNames{"Câmera", "Sensor", "Armadilha"};
    static constexpr float lyingReach = .3f, lyingHeight = .28f; // Meia-largura e altura de um corpo caído, em alturas dele.

    // Condição de uma ação ou conversa e o que fazer para cumpri-la. O jogo e a consulta "why" leem as mesmas.
    struct Gate { const char* id; bool met; const char* fix; };
    struct Gates {
        std::array<Gate, 6> items{};
        std::size_t count{};
        void add(Gate gate) { items[count++] = gate; }
        const Gate* blocked() const {
            for (std::size_t i = 0; i < count; ++i) if (!items[i].met) return &items[i];
            return nullptr;
        }
    };
    Gates actionGates(SDL_Scancode) const;

    // O que o módulo do projeto acrescenta ao quadro, na ordem em que `advance` os chama.
    virtual void flush(Exploration&, Audio&, Incident&) {}  // Antes de gravar: o que já aconteceu entra no arquivo.
    virtual void listen(Exploration&) {}                    // Antes das teclas: os golpes que o elenco deu.
    virtual bool use(Exploration&, View&, SDL_Scancode);    // Uma tecla já permitida; falso: segue para as regras da cena.
    virtual void live(Exploration&, const View&, Audio&, float dt, float passed); // Depois da cena.
    virtual void trapped(int /*slot*/) {}                   // Uma armadilha pegou alguém do elenco.
    virtual void judge(Exploration&, float /*dt*/) {}       // O desfecho e o pagamento.
    virtual void teach() {}                                 // As lições que dependem do elenco.
    virtual void struck(std::span<const Items::Pellet>) {}  // Um tiro do jogador.
    // O que ele acrescenta à tela e às folhas.
    virtual std::string alarm() const { return {}; }        // Perigo imediato; toma o lugar do convite.
    virtual std::string invite(const Exploration&, const View&) const;
    virtual std::string caption() const { return {}; }      // A legenda de quem fala.
    virtual void situation(std::vector<Line>& out) const;
    virtual bool threatened() const { return true; }        // Ainda há de que se proteger.
    virtual bool burdened() const { return false; }         // O jogador leva alguém.
    virtual Tutorial::Context tutorialContext(const Exploration&) const;
    virtual std::optional<glm::vec3> depositGrip() const { return std::nullopt; } // Onde a mão o alcança; vazio: o que se vê.
    // O que ele guarda no arquivo. `archive` recebe o documento já com `mundo`; `unarchive`, ainda sem conferir.
    virtual std::unique_ptr<Case> fresh(Playable who) const { return std::make_unique<Case>(room_, spec_, std::move(who)); }
    virtual void archive(nlohmann::json& /*document*/) const {}
    virtual void unarchive(nlohmann::json& /*document*/) const {}
    virtual void read(const nlohmann::json& /*document*/, int /*format*/) {} // Lança se o arquivo não serve.
    virtual void resumed(Exploration&) {} // A sessão carregada já é a partida.
    // O que ele conta ao canal local.
    virtual int interviews(int /*slot*/) const { return 0; }
    virtual int payout() { return due(); }
    virtual std::vector<std::string> evidence() const;
    virtual Gate topicGate(const nlohmann::json&) const { return {"section", true, ""}; }
    virtual std::vector<Requirement> lineRequirements(std::string_view /*npcId*/, const nlohmann::json& /*when*/) { return {}; }
    virtual std::vector<Requirement> successRequirements();
    bool allowsRecord(std::string_view kind, std::string_view id) const override;

    // Personagem mais próximo no raio, até limit; -1 quando não há.
    std::pair<int,float> figure(glm::vec3 origin, glm::vec3 direction, float limit) const;
    bool at(const View&, glm::vec3 point, float reach) const;
    bool focusedOnHouse(const Exploration&) const; // A mira está em algo da casa que responde ao E.
    void updatePrompt(const Exploration&, const View&);
    bool placingCamera() const; // câmera na mão, pronta para fixar onde mira
    void act(Exploration&, View&, SDL_Scancode);
    void ask(Exploration&, SDL_Scancode); // Oferece a tecla às regras, com Shift se ele está apertado.

    // Vazio: feito; senão, a causa, e nada mudou.
    std::string save(const Exploration&, const View&, const Rubble*);
    nlohmann::json document(const Exploration&, const View&, const Rubble*); // O que `save` grava.
    // Adota um documento lido. `amend` o vê já com `mundo`, antes de qualquer conferência.
    std::string adopt(nlohmann::json document, Exploration&, View&, Incident&, const Case& previous, RestorePose*,
                      const std::function<void(nlohmann::json&)>& amend);
    void showNotice();
    static std::string newOccurrenceId();
    void sample(Audio&);
    bool person(int slot) const { return slot >= 0 && slot < int(state.members.size()) && !state.members[size_t(slot)].creature; }
    int beast() const; // O lugar da criatura do elenco; -1: não há.
    int resident(std::string_view id) const; // O lugar deste NPC entre os moradores; -1: não é um deles.
    int slotOf(const Target& who) const;
    const Thing* castOf(int resident) const; // O NPC da planta que ele é; nulo: não há.
    size_t creatureCount() const;
    // Ocorrência sem moradores: o desfecho vem dos vestígios do manifesto.
    int received() const; // O que o jogador já recebeu.
    bool collected(std::size_t trace) const;
    bool traceAvailable(std::size_t index) const;
    std::size_t tracesCollected() const;

    Items& items() const { return *systems_->items; }
    Clinic& clinic() const { return systems_->people->clinic(); }
    bool careOpen() const; // O painel da clínica, do sistema de pessoas.
    void closeCare();
    Devices& gadgets() const { return items().gadgets(); }
    CameraSurveillance& cameras() const { return items().cameras(); }
    int loaded() const { return items().count("municao",Items::chamber); }
    int reserve() const { return items().count("municao",Items::hand); }
    bool supplied() const { return items().count("municao",Items::depot) == 0; } // O kit já saiu da caçamba.
    nlohmann::json inventory() const; // Como o save e o controle local o escrevem.
    void unequip();

    const Room& room_;
    struct TraceRain { std::size_t index; double dose = 0.; bool exposedWhenSaved = false; };
    std::vector<TraceRain> traceRain_;
    std::optional<double> lastRain_;
    std::size_t traceTotal_ = 0;
    bool hasTraceGroups_ = false, rainAligned_ = false;
    Systems* systems_ = nullptr; // Os da cena, desde `arrive`.
    const Exploration* player_ = nullptr;
    OccurrenceSpec spec_;      // manifesto da ocorrência: relógio, pagamento e pontos da casa
    std::string occurrenceId_;
    const float startSeconds;  // relógio inicial do manifesto, em segundos desde 00:00
    const int agreedPayment;   // valor combinado do manifesto, em reais
    glm::vec3 tailgate_{}; // O depósito.
    uint32_t castPoint() const; // O primeiro índice livre para os pontos do módulo, longe dos do manifesto.
    glm::vec3 loudest_{};       // De onde vem a microfonia deste quadro.
    std::vector<Sample> samples_;
    std::vector<Sample> album_;
    double clockJumps_{}; // Saltos de data não entram em Clock::played.
    bool clockOpen_{};
    int alarmMinute_{};
    double alarmAt_{}; // Segundos desde o início do primeiro dia; zero desliga.
    void drawClock(double now);
    bool embodied(std::string_view npc, const CastMember& member) const;
    Journey* journey_{};
    std::string_view bodyId(int slot) const; // O de Actors::figure.
    void blow(std::string_view id, glm::vec3 point, glm::vec3 direction, float force);
    Fallen* fallen_{};
    std::vector<Blow> blows_;
    bool rested_{true}; // Quem estiver no chão na próxima lista já estava lá: aparece assentado.
    Playable who_;         // Quem joga: define a carga, o porte e a espingarda.
    Tutorial tutorial_;          // lições contextuais, dificuldade e rota guiada
    Renderer* renderer_{};      // attachMedia preenche; o caderno desenha fotos com eles
    Audio* audio_{};
    Request request_{};
    Ticket ticket_{};
    int sampleCursor_{};
    float doorWait_{}; // Segundos até abrirem a quem bateu, para o save: quem espera é a regra.
    float feedbackHold_ = 6.f;
    std::string notice_; // Aviso de blueprint, aplicado depois das teclas do quadro.
    float noticeHold_{};
    std::vector<std::string> watchIds_; // Dos pontos de vigília do manifesto.
    bool externalPause_{};
    uint64_t saveRevision_{};
    bool aboard_{}; // Estava sentado no quadro anterior.
    VehicleRig vehicle_;
    class Driving* car_ = nullptr;
    bool spareE_{}; // Nada do caso serviu a este E: advance o oferece às regras.
    bool stopVoice_{};
    std::string feedback_;
    std::string prompt_;           // Texto de interação recalculado pela simulação.
    bool wasBuried_{}, wasAway_{}, wasNursing_{}, wasDown_{}; // Bane no quadro anterior, para as lições.
    float step_{}, skipped_{}; // Segundos do relógio no último quadro, e o que uma regra pulou depois dele.
    std::array<SDL_Scancode, 32> inputs_{};
    std::size_t inputCount_{};
};

// Caso com elenco próprio: além do translate comum, migra o estado dos seus módulos na mesma barreira de Case.
class CastCase : public Case {
public:
    using Case::Case;
    void translate(glm::vec3 d) override = 0;
};
} // namespace venn
