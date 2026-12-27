#pragma once

#include "clinic.hpp"
#include "consequences.hpp"
#include "devices.hpp"
#include "devices_camera.hpp"
#include "dossier.hpp"
#include "exploration.hpp"
#include "fallen.hpp"
#include "habitat.hpp"
#include "nodes/caso.hpp"
#include "nodes/itens.hpp"
#include "nodes/pessoas.hpp"
#include "occurrence.hpp"
#include "occurrence_spec.hpp"
#include "scene_targets.hpp"
#include "tutorial.hpp"
#include <SDL3/SDL_scancode.h>
#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace venn {
class Audio;
class CaseControl;
class Incident;
class Renderer;
class Rubble;
struct Being;
struct Stance;
struct View;
namespace dialogue { struct Line; struct Topic; }

// Falso: ferramenta que o caso ainda não usa; o inventário e a tecla E dizem isso.
bool toolHasFunction(std::string_view tool);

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
    explicit Case(const Room& room, const OccurrenceSpec& spec, Playable who);
    bool vennCast() const { return spec_.venn(); }
    // Relógio do caso em horas (0 a 24), correndo a clockScale desde o início da ocorrência.
    float hours() const;
    // O mesmo relógio em segundos: quanto correu nesta partida e a hora do dia em que ela começou.
    double seconds() const { return double(state.elapsed)*clockScale; }
    void skip(double gameSeconds);
    double step() const { return step_; } // Ver Clock::step.
    double startSecond() const { return startSeconds; }
    // Moradores do elenco, mortos e criaturas, para os alvos dos blueprints.
    void beings(std::vector<Being>& out) const;
    // Onde um golpe pega o elenco ou uma criatura do manifesto.
    std::optional<SceneTargets::Touch> touch(glm::vec3 from, glm::vec3 way, float reach) const;
    const Playable& who() const { return who_; }
    // Quem joga num lugar pelo id; id inexistente é erro de dados.
    static Playable playerIn(const Room& room, std::string_view id);
    void arrive(Exploration&); // A partida nova: as portas que começam trancadas.
    GameState state;
    Habitat creatures; // As do manifesto; a do elenco vive em `state`.
    // Golpe na estrutura, na ordem em que aconteceu. Os valores padrão são os de um tiro.
    struct Impact {
        glm::vec3 point;
        uint32_t destruction = 5, centimeters = 46; // PD e raio do rombo.
        bool creature = false; // Não foi o jogador.
        glm::vec3 normal{}; // Só para a poeira; não vai para o save.
    };
    bool props(const Target& who) const; // É o apoio que ainda não cedeu.
    glm::vec3 giveWay(int force, float radius); // O apoio cede neste quadro; devolve onde.
    // O ponto está dentro de uma parede ou de um piso da casa, e não de móvel, porta ou terreno.
    bool structural(glm::vec3 contact) const;
    static constexpr size_t shotLimit = 12, breachLimit = 12; // Os mesmos de scene/incident.py.
    std::vector<Impact> impacts;
    void ruptured(const Impact& impact); // A casa se abriu: a poeira, o som e o prejuízo.
    // O golpe de uma criatura do manifesto rompeu a casa.
    void breached(const Impact& impact, const View& view);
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
    void release(SDL_Scancode scancode);
    bool escape();
    // `scene`: os sistemas da cena andam no meio do quadro, depois das teclas e do relógio. Parada ou recém-carregada, não andam.
    void advance(Exploration&, View&, Audio&, Incident&, float dt, const std::function<void()>& scene);
    // `passed`: segundos decorridos neste quadro, já com a pressa da vigília.
    void advanceCreatures(Exploration&, const View&, const Acoustics&, float passed);
    // NPCs dos blueprints como as criaturas os deixaram.
    std::span<const PlacedActor> people(Exploration&);
    // Onde os corpos caídos ficam; sem ele, quem cai só muda de pose.
    void attachFallen(Fallen& fallen) { fallen_ = &fallen; }
    // Quem não se sustenta neste quadro, com o golpe que o derrubou. Uma vez por quadro, antes de Actors::animate.
    std::span<const Downed> downed(Exploration&);
    // O corpo `id` de downed() parou com o quadril sobre `feet`.
    void lay(Exploration&, std::string_view id, glm::vec3 feet);
    // O corpo de quem ocupa `slot` do estado está caído.
    bool lying(int slot) const { return fallen_ && fallen_->hips(bodyId(slot)).has_value(); }
    // Atualiza as marcas nos corpos do elenco; chamar antes de cada Actors::animate.
    void dress();
    // O NPC que é do elenco ou morreu: não obedece mais aos blueprints.
    bool claims(std::string_view id) const;
    // `reticle`: posição da mira na tela, de 0 a 1. Devolve o topo das legendas, em pixels.
    float draw(glm::vec2 reticle = glm::vec2(.5f), float subtitleScale = 1.f);
    // O que o corpo do jogador e a câmera precisam saber do caso neste quadro.
    Stance stance(const View&) const;
    bool paused() const { return (items().bagOpen() && page().empty()) || externalPause_; }
    void setExternalPause(bool paused) { externalPause_ = paused; }
    void requestSave() { store({},true); }
    void requestLoad() { store({},false); }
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
    static constexpr std::array residentIds{"mara", "daren", "lia", "nilo", "parasite"};
    static constexpr float cabEyes = 1.48f; // Metros do assento da cabine aos olhos.
    Outcome outcome() const;
    bool finished() const { return systems_ && !story().result().empty(); }
    double fact(std::string_view name) const; // Ver partida.dado.
    bool recordPayment(int) const;            // Põe o recebido já no arquivo; falso: não deu para gravar.
    const char* speech() const { return state.speaking >= 0 ? subtitle_.c_str() : nullptr; }
    float speechRemaining() const { return talkRemaining_; }
    bool allowsInteraction(const Exploration&) const;
    bool seated() const;
    enum class DoorVisit : uint8_t { Waiting, Knocked, Open, Received }; // Os valores de `recepcao`, da regra que recebe o jogador.
    DoorVisit visit() const;
    bool watching() const; // Uma regra corre o relógio.
    void wake(); // Devolve o relógio ao normal: algo pede o jogador.
    std::optional<People::State> condition(std::string_view id) const override;
    std::string_view shouldered() const override;
    void change(std::string_view id, Condition, Harm) override;
    void bury(std::string_view id, bool buried) override;
    void bandage(std::string_view id, bool dressed) override;
    bool carry(std::string_view id) override;
    bool settle(const Target& place, const View& view) override;
    std::string_view elsewhere() const override { return "Na caçamba da F-1000: F7 para ir para casa."; }
    bool handsFree() const override;
    const People::Aid* aid() const; // O socorro começado; nulo: nenhum.
    void rebuild();
    // Um aparelho com o painel aberto: as teclas que ele não usa seguem para a ocorrência.
    bool operating() const;
    bool handsBusy() const; // Um aparelho, a entrevista ou a escrita no caderno ocupam as mãos.
    bool pointerOpen() const;
    bool monitorOpen() const;
    bool photoMode() const;
    bool openInterview(int resident);
    std::string_view shown() const { return noticeHold_ > 0.f ? std::string_view(notice_) : feedbackHold_ > 0.f ? std::string_view(feedback_) : std::string_view{}; }

private:
    friend struct Pilot;
    friend class CaseControl;
    friend struct CaseSnapshot;
    enum class Evidence : uint8_t { Denial, Appetite, Fever, Television, Party, Clock, Laundry, Bed,
                                   Seal, Trail, Work, DarenRecovered, Body, Meal, Count };
    enum class Request : uint8_t { None, Save, Load };
    enum class Section : uint8_t { Report, Matters, People, Routine, Evidence, Photo, After, Count };
    static constexpr std::array sectionNames{"Relato", "Assuntos", "Pessoas", "Rotina",
                                             "Provas", "Foto", "Depois"};
    struct Sample {
        uint8_t kind{}; // Em `watchers`.
        glm::vec3 origin{}, position{};
        float elapsed{};
        int actor = -1; // A partir de ActorCount, uma das `creatures`.
    };
    // NPC de blueprint ferido por uma criatura.
    struct Victim {
        std::string id;
        float wound{}, pain{}; // 1 mata; segundos de dor na pose.
        PlacedActor body;      // Onde ficou depois de morrer.
        MarkList marks;        // O que o corpo mostra; refeitas em people().
    };
    // Golpe recente em alguém: vale para o corpo que começar a cair logo depois.
    struct Blow { std::string id; ragdoll::Impulse impulse; int frames{}; };

    static constexpr float clockScale = 12.f;
    static constexpr std::size_t maximumSamples = 512;
    static constexpr std::array speakers{"Mara", "Daren", "Lia", "Nilo", "Parasita"};
    // Presenças para as criaturas: o jogador, os moradores e os NPCs pela ordem na planta.
    static constexpr int playerPresence = 0, residentPresence = 1, npcPresence = 100;
    // Pontos da casa vindos da montagem da Unity; usados pelo caso e pela integração.
    static constexpr glm::vec3 cabSeat{1.25f,0.f,-5.19f}, cabStep{2.95f,0.f,-4.15f};
    // Lado do passageiro da F-1000: chão junto à porta, janela mirada e topo do banco.
    static constexpr glm::vec3 passengerStep{2.95f,0.f,-7.f}, passengerWindow{1.25f,1.2f,-5.96f},
                               passengerSeat{1.02f,.80f,-5.96f};
    // Borda da caçamba da F-1000 no referencial da casa (XZ) e topo dela: contato de quem retira o kit.
    static constexpr float rimMinX = -1.605f, rimMaxX = .50f, rimMinZ = -6.43f, rimMaxZ = -4.72f, rimTop = 1.15f;
    static constexpr glm::vec3 sofa{.65f,1.10f,.89f}; // Ponto de alcance acima do assento para não bloquear a linha de visão.
    static constexpr glm::vec3 money{1.4f, 1.0f, 1.7f}; // Reserva junto à mesa de cabeceira.
    static constexpr std::array deviceNames{"Câmera", "Sensor", "Armadilha"};
    static constexpr std::array evidenceTitles{"A denúncia", "Apetite e perda de peso", "Febre no sofá",
        "A televisão", "A festa", "Relógio caído", "Manchas na lavanderia", "Rastro junto à cama",
        "Fechadura e fresta", "Rastro recente", "Registro da obra", "Depois da queda", "Corpo do VIG-001",
        "Vasilha vazia"};
    static constexpr std::array evidenceNotes{
        "A família ouve passos de madrugada, apesar das portas fechadas. Desapareceu comida.",
        "Daren passou a repetir a janta, perdeu peso e ficou sem força para subir a escada.",
        "Na noite de febre, Daren dormiu no sofá. As primeiras marcas apareceram junto ao sofá.",
        "Daren não vê mais TV com Nilo. Mesmo no volume baixo, pede para desligar; o motivo não é conhecido.",
        "O apito derrubou Daren. Sua gola se ergueu de dentro para fora e baixou quando o som cessou.",
        "A caixa do relógio da sala está intacta. O estado do objeto, por si só, não explica a queda.",
        "O teto da lavanderia, sob o quarto do casal, tem manchas junto à passagem de tubulação.",
        "Piso do quarto do casal: há grãos escuros junto à cama, na direção da parede sobre a lavanderia.",
        "Sem dano na fechadura. A abertura sob a porta é estreita demais para uma pessoa.",
        "Vestígios recentes acompanham o percurso observado. Não identificam por si sós o hospedeiro.",
        "O registro de Daren aponta a obra na Rua do Curtume, 118, de tapume azul.",
        "Daren sentiu algo tocar sua nuca ao retirar um revestimento úmido na obra da Rua do Curtume, 118.",
        "Membranas imóveis. O corpo do VIG-001 continua no local onde morreu, separado do hospedeiro.",
        "Restam arroz e um risco de molho no fundo. A tampa está solta na bancada, ao lado da pia."};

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
    Gates interviewGates(int resident) const;
    Gates actionGates(SDL_Scancode) const;
    Gate topicGate(const dialogue::Topic&) const;
    static std::span<const char* const> interviewTerms(std::string_view title);
    static const dialogue::Topic* topic(std::string_view id);

    // Personagem mais próximo no raio, até limit; -1 quando não há.
    std::pair<int,float> figure(glm::vec3 origin, glm::vec3 direction, float limit) const;
    bool at(const View&, glm::vec3 point, float reach) const;
    int nearbyResident(const View&, float reach, bool aliveOnly = true) const;
    int casualtyAimed(const View&) const;
    bool atPassengerDoor(const View&) const; // a pé, ao lado do banco do passageiro da F-1000
    int shelteredResident() const;           // ocupante do banco do passageiro, ou -1
    bool focusedOnHouse(const Exploration&) const; // A mira está em algo da casa que responde ao E.
    void updatePrompt(const Exploration&, const View&);
    bool placingCamera() const; // câmera na mão, pronta para fixar onde mira
    void act(Exploration&, View&, SDL_Scancode);
    void ask(Exploration&, SDL_Scancode); // Oferece a tecla às regras, com Shift se ele está apertado.

    // Vazio: feito; senão, a causa, e nada mudou.
    std::string save(const Exploration&, const View&, const Rubble*);
    std::string load(Exploration&, View&, Incident&);
    void showNotice();
    static std::string newOccurrenceId();
    void talk(const dialogue::Line&, Evidence = Evidence::Count);
    void addEvidence(Evidence);
    void stopTalking();
    void closeInterview();
    void selectInterviewSection(int section);
    void sayLine(const dialogue::Line&, const char* title);
    Evidence interviewEvidence(const dialogue::Line&) const;
    bool interviewAfterUnlocked() const;
    bool interviewHasSection(int resident, const char* section) const;
    int interviewSectionCount(int resident) const;
    static const char* interviewSectionName(int section);
    int interviewTopicCount(int resident, int section) const;
    const dialogue::Topic* interviewTopicAt(int resident, int section, int index) const;
    bool interviewTopicVisible(int resident, const dialogue::Topic&) const;
    bool interviewTermsMatch(const char* title) const;
    void sample(Audio&);
    int resident(std::string_view id) const; // O lugar deste NPC entre os moradores; -1: não é um deles.
    int slotOf(const Target& who) const;
    const Thing* castOf(int resident) const; // O NPC da planta que ele é; nulo: não há.
    bool sees(const View&, const Creature&, float reach) const;
    // Fere e avisa conforme o que as criaturas fizeram; true se o jogador precisa reagir.
    bool heedCreatures(const Exploration&, const View&, std::span<const PlacedActor> persons);
    // O golpe com PD segue até a parede ou o piso adiante.
    void batter(const Exploration&, const Creature&, const CreatureEvent&);
    void saveCreatures(nlohmann::json&) const;
    void loadCreatures(const nlohmann::json&);
    // Quem uma criatura percebeu; vazio quando é um som sem dono.
    std::string presenceName(int presence) const;
    void advanceSound(const Exploration&, const View&, Audio&, float);
    void struck(std::span<const Items::Pellet> pellets);
    void collapse(Audio&);
    // Integração dos módulos de gameplay.
    void wireModules();                // vínculos do ctor: consequências, clínica e rota do tutorial
    void feedConsequences(const Exploration&, const View&); // pose, caminhonete, móveis, reserva e habitabilidade
    void consumeHits(Exploration&); // hits do behavior: Bane para a clínica
    void settlePayment();              // espelha o pagamento do módulo no recibo do save
    Tutorial::Context tutorialContext(const Exploration&) const;
    void advanceRoute();                // progresso da rota guiada da primeira noite
    // Ocorrência sem moradores: o desfecho vem dos vestígios do manifesto.
    int received() const; // O que o jogador já recebeu, em reais.
    bool collected(std::size_t trace) const;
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
    Systems* systems_ = nullptr; // Os da cena, desde `arrive`.
    const Exploration* player_ = nullptr;
    OccurrenceSpec spec_;      // manifesto da ocorrência: relógio, pagamento e pontos da casa
    std::string occurrenceId_;
    const float startSeconds;  // relógio inicial do manifesto, em segundos desde 00:00
    const int agreedPayment;   // valor combinado do manifesto, em reais
    glm::vec3 tailgate_{}, bed_{}, pipe_{}, weakWall_{};
    glm::vec3 collapsePoint_{}, trapHold_{};
    int frontDoor_ = -1;
    int backDoor_ = -1;
    uint32_t supportPoint() const;
    uint32_t benchPoint() const; // O índice do apoio entre os pontos do manifesto.
    int weakBody_ = -1;
    std::vector<glm::vec3> speakers_; // caixas tocando neste quadro
    glm::vec3 loudest_{};             // a que mais alcança a criatura
    std::vector<Sample> samples_;
    std::vector<Sample> album_;
    std::vector<Victim> victims_;
    std::vector<Noise> noises_;         // Começaram neste quadro.
    std::vector<Inhabitant> crowd_;     // Reaproveitado a cada quadro.
    std::vector<PlacedActor> people_;
    std::string_view bodyId(int slot) const; // O de Actors::figure.
    void blow(std::string_view id, glm::vec3 point, glm::vec3 direction, float force);
    Fallen* fallen_{};
    std::vector<Downed> downed_;
    std::vector<Blow> blows_;
    bool rested_{true}; // Quem estiver no chão na próxima lista já estava lá: aparece assentado.
    std::array<MarkList, ActorCount> castMarks_; // O que `state.actors[i].marks` mostra.
    std::array<uint8_t, Parasite> interviews_{};
    Playable who_;         // Quem joga: define a carga, o porte e a espingarda.
    Consequences consequences_; // ferimentos, socorro, transporte, desfecho e pagamento
    Tutorial tutorial_;          // lições contextuais, dificuldade e rota guiada
    Renderer* renderer_{};      // attachMedia preenche; o caderno desenha fotos com eles
    Audio* audio_{};
    uint32_t evidence_{};
    Request request_{};
    Ticket ticket_{};
    int parasiteHits_{}, received_{}; // `received_`: só do elenco; sem ele, os recibos estão em `Story`.
    int sampleCursor_{};
    float talkRemaining_{}, vulnerable_{};
    float doorWait_{}; // Segundos até abrirem a quem bateu, para o save: quem espera é a regra.
    float collapseGrace_{}; // Acima de zero, o apoio estalou e vai cair; quem conta a espera é a regra.
    std::optional<Impact> falling_; // O golpe do apoio que cede neste quadro.
    float soundBeat_{}, trapped_{};
    float feedbackHold_ = 6.f;
    std::string notice_; // Aviso de blueprint, aplicado depois das teclas do quadro.
    float noticeHold_{};
    std::vector<std::string> watchIds_; // Dos pontos de vigília do manifesto.
    bool externalPause_{};
    uint64_t saveRevision_{};
    bool weakWarned_{}, structureFailed_{};
    bool aboard_{}; // Estava sentado no quadro anterior.
    bool routePending_ = true; // rota guiada da primeira noite ainda não concluída
    int routeStep_{};
    bool holdingE_{}; // E segurado; release() solta e interrompe o socorro.
    bool spareE_{}; // Nada do caso serviu a este E: advance o oferece às regras.
    bool interview_{}, stopVoice_{};
    uint8_t interviewResident_{}, interviewSection_{};
    int interviewFocus_{-1};
    std::string subtitle_, feedback_, interviewAnswer_;
    std::string prompt_;           // Texto de interação recalculado pela simulação (estático ou vindo das consequências).
    std::array<Physical, Parasite> physicalWas_{}; // Estado físico no quadro anterior, para transições do tutorial.
    bool wasBuried_{}, wasAway_{}, wasNursing_{}, wasDown_{}; // Bane no quadro anterior, para as lições.
    float step_{}, skipped_{}; // Segundos do relógio no último quadro, e o que uma regra pulou depois dele.
    std::array<SDL_Scancode, 32> inputs_{};
    std::size_t inputCount_{};
};
} // namespace venn
