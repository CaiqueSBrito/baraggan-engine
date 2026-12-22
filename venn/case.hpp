#pragma once

#include "devices.hpp"
#include "devices_camera.hpp"
#include "inventory.hpp"
#include "occurrence.hpp"
#include "occurrence_spec.hpp"
#include <SDL3/SDL_scancode.h>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace venn {
class Audio;
class Exploration;
class Incident;
class Renderer;
class Rubble;
struct Room;
struct View;
namespace dialogue { struct Line; struct Topic; }

// Ferramentas que o caso ainda não usa; o painel e a mensagem da retirada de escombro leem esta função.
bool toolHasFunction(Tool tool);

class Case {
public:
    explicit Case(const Room& room, const OccurrenceSpec& spec);
    bool vennCast() const { return spec_.venn(); }
    GameState state;
    std::vector<glm::vec3> impacts;
    struct WallImpact { glm::vec3 point, normal; bool mineral, collapse; };
    std::vector<WallImpact> wallImpacts;
    uint64_t loadRevision{};
    void key(SDL_Scancode scancode);
    void release(SDL_Scancode scancode);
    bool escape();
    void advance(Exploration&, View&, Audio&, Incident&, float dt);
    void draw();
bool paused() const { return notebook_ || inventoryOpen_; }
    bool finished() const { return outcome_ != Outcome::Open; }
    const char* speech() const { return state.speaking >= 0 ? subtitle_.c_str() : nullptr; }
    float speechRemaining() const { return talkRemaining_; }
    bool allowsInteraction(const Exploration&) const;
    bool seated() const { return inCab_; }
    void rebuild();
    void captureDevices(Renderer&, View&);
    bool pointerOpen() const;
    bool monitorOpen() const;
    bool photoMode() const;
    bool openInterview(int resident);
bool inventoryOpen() const { return inventoryOpen_; }
Refusal withdrawItem(Tool tool); // caçamba -> mão; exige estar junto à caçamba
Refusal storeItem(Tool tool);    // mão -> caçamba; exige estar junto à caçamba
Refusal equipItem(Tool tool);    // equipa a unidade da mão ou o equipamento à parte
void stowTool();                 // guarda a ferramenta equipada; a unidade fica na mão

private:
    friend struct Pilot;
    friend struct CaseSnapshot;
    template<class Archive, class Player>
    static void explorationSnapshot(Archive&, Player&);
    enum class Outcome : uint8_t { Open, Success, Partial, Failure };
    enum class DeviceKind : uint8_t { Camera, Sensor, Trap };
    enum class Evidence : uint8_t { Denial, Appetite, Fever, Television, Party, Clock, Laundry, Bed,
                                   Seal, Trail, Work, DarenRecovered, Body, Count };
    enum class DoorVisit : uint8_t { Waiting, Knocked, Open, Received };
    enum class Request : uint8_t { None, Save, Load };
    enum class Section : uint8_t { Report, Matters, People, Routine, Evidence, Photo, After, Count };
    static constexpr std::array sectionNames{"Relato", "Assuntos", "Pessoas", "Rotina",
                                             "Provas", "Foto", "Depois"};
    struct Device {
        DeviceKind kind{};
        glm::vec3 position{}, forward{};
        float nextSample{};
        bool spent{};
    };
    struct Sample {
        DeviceKind kind{};
        glm::vec3 origin{}, position{};
        float elapsed{};
        int actor = -1;
    };
    struct Link { Evidence first{}, second{}; };
    struct Trauma { float deadline{}, treatment{}; bool buried{}, stabilized{}; };

    float startSeconds{};
    static constexpr float clockScale = 12.f;
    float criticalSeconds{};
    int agreedPayment{};
    static constexpr float cargoRange = 2.2f; // alcance da caçamba em metros: J, prompt e painel
    static constexpr std::size_t maximumSamples = 512;
    static constexpr std::array speakers{"Mara", "Daren", "Lia", "Nilo", "Parasita"};
    static constexpr std::array deviceNames{"Câmera", "Sensor", "Armadilha"};
    // Carga da VIG-001 que o inventário começa com: caçamba, mão, armadilhas e martelo.
    static constexpr Loadout startingLoadout{{3, 2, 1, 1, 1, 1, 0}, {0, 0, 0, 0, 0, 0, 1}, 1, true};
    static constexpr std::array evidenceTitles{"A denúncia", "Apetite e perda de peso", "Febre no sofá",
        "A televisão", "A festa", "Relógio caído", "Manchas na lavanderia", "Rastro junto à cama",
        "Fechadura e fresta", "Rastro recente", "Registro da obra", "Depois da queda", "Corpo do VIG-001"};
    static constexpr std::array evidenceNotes{
        "A família ouve passos de madrugada, apesar das portas fechadas. Desapareceu comida.",
        "Daren passou a repetir a janta, perdeu peso e ficou sem força para subir a escada.",
        "Na noite de febre, Daren dormiu no sofá. As primeiras marcas apareceram junto ao sofá.",
        "Daren deixou de assistir à televisão com Nilo; o motivo não é conhecido.",
        "O apito derrubou Daren. Sua gola se ergueu de dentro para fora e baixou quando o som cessou.",
        "A caixa do relógio da sala está intacta. O estado do objeto, por si só, não explica a queda.",
        "O teto da lavanderia, sob o quarto do casal, tem manchas junto à passagem de tubulação.",
        "Há vestígios junto à cama do casal, na direção da parede sobre a lavanderia.",
        "Sem dano na fechadura. A abertura sob a porta é estreita demais para uma pessoa.",
        "Vestígios recentes acompanham o percurso observado. Não identificam por si sós o hospedeiro.",
        "O registro de Daren aponta a obra na Rua do Curtume, 118, de tapume azul.",
        "Daren sentiu algo tocar sua nuca ao retirar um revestimento úmido na obra da Rua do Curtume, 118.",
        "O VIG-001 está sem reação. Seu corpo continua no local onde morreu, separado do hospedeiro."};
    static constexpr const char* controls =
        "N Caderno · Tab Inventário · F2 Ajuda · F5 Salvar · F9 Carregar\n"
        "I Bater / conversar / receber · O Coletar vestígio · J Retirar kit na caçamba\n"
        "0 Espingarda · P Instalar / recolher câmera ou sensor\n"
        "L Trancar / destrancar porta mirada · Y Vedar fresta / armar armadilha na parede · B Disjuntor · Q Microfonia\n"
        "K Pedir evacuação · M Monitor de câmeras · Segure E para socorrer\n"
        "R Recarregar · Z Firmar mira · Enter Disparar\n"
        "X Vigília até o horário escolhido · V Velocidade · [ / ] Ajustar horário\n"
        "E Entrar / sair da cabine · E Interagir · E apoia a caixa onde mirar · E retira escombro em repouso · T Painel do amplificador · H Equipar martelo · F Lanterna · segure G para arrastar\n"
        "Caderno: PgUp/PgDn Páginas · Cima/Baixo Cartões · Esq./Dir. Registros · Enter Ligar · Backspace Desfazer · H Arquivar";

    struct RayHit { float distance; glm::vec3 normal{}; int body = -1; };
    RayHit solidHit(const Exploration&, glm::vec3 origin, glm::vec3 direction, float limit) const;
    bool at(const View&, glm::vec3 point, float reach) const;
    bool nearCargo(const View&) const; // junto à caçamba: mesma distância do J
    int nearbyResident(const View&, float reach) const;
    int casualtyAimed(const View&) const;
    void updatePrompt(const Exploration&, const View&);
    void drawInventory(); // painel do inventário; lê cargoReach_ e chama as funções do caso
    void updateCameraPlacement(const Exploration&, const View&);
    void act(Exploration&, View&, Audio&, SDL_Scancode);
    void placeTrap(const Exploration&, const View&);

    void save(const Exploration&, const View&, const Rubble*);
    void load(Exploration&, View&, Incident&);
    static std::string newOccurrenceId();
    bool recordPayment(int) const;
    void collectPayment(bool transfer);
    void talk(const dialogue::Line&, Evidence = Evidence::Count);
    void settleRecorder(); // a unidade do inventário acompanha o gravador: em mãos, na caçamba ou apoiado no cenário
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
    void sample(const View&);
    std::string_view amplifierNear(const View&, float reach) const; // a caixa na mira ou, sem mira, a que está ao alcance
    void advanceSound(const Exploration&, const View&, Audio&, float);
    void advanceHealth(const View&, float);
    void advanceReception(Exploration&, const View&, float);
    void strike(const Exploration&, const View&, Audio&);
    void advanceStructure(Exploration&, const View&, Audio&, float);
    void finishOutcome();

    const Room& room_;
    OccurrenceSpec spec_;
    std::vector<uint8_t> traceCollected_;
    std::string occurrenceId_;
    glm::vec3 tailgate_{}, breaker_{}, bed_{}, pipe_{}, weakWall_{};
    glm::vec3 collapsePoint_{}, trapHold_{};
    int frontDoor_ = -1;
    int backDoor_ = -1;
    int weakBody_ = -1;
    std::vector<uint8_t> locked_, sealed_;
    std::vector<Device> devices_;
    Devices electronics_;
    std::vector<glm::vec3> speakers_; // caixas tocando neste quadro
    glm::vec3 loudest_{};             // a que mais alcança a criatura
    CameraSurveillance cameras_;
    std::vector<Sample> samples_;
    std::vector<Link> links_;
    std::vector<Sample> album_;
    std::array<Trauma, Parasite> trauma_{};
    std::array<uint8_t, Parasite> interviews_{};
    Inventory inventory_;  // ferramentas da caçamba e da mão; o save grava pelo id textual
    uint32_t evidence_{};
    Outcome outcome_{};
    DoorVisit visit_{};
    Request request_{};
    int loaded_{}, reserve_{}, medical_ = 1, parasiteHits_{}, payout_{}, received_{}, speed_{}, aid_ = -1;
    int watchTarget_ = 2 * 3600, sampleCursor_{}, selectedEvidence_ = -1;
    int focusedEvidence_ = -1;
    uint8_t notebookPage_{};
    float talkRemaining_{}, doorWait_{}, vulnerable_{}, breath_ = 1.f;
    float reloading_{}, recoveredAt_{}, collapseGrace_{}, burial_{}, alertTime_{}, soundBeat_{}, trapped_{};
    float feedbackHold_ = 6.f;
    bool notebook_{}, help_ = true, supplied_{}, watch_{}, braced_{};
bool inventoryOpen_{}, cargoReach_{}; // painel Inventário (Tab); cargoReach_: junto à caçamba, atualizado a cada quadro
    bool breakerOn_ = true, playerFatal_{}, weakWarned_{}, structureFailed_{};
    bool inCab_ = true;
    bool holdingE_{}; // E segurado; release() solta e interrompe o socorro.
    bool rubbleRequest_{}; // E sem outro uso pede a retirada de escombro; advance a executa.
    bool paymentAutoAttempted_{}; // Uma nova tentativa após falha só parte de I ou de F9.
    bool interview_{}, stopVoice_{};
    uint8_t interviewResident_{}, interviewSection_{};
    int interviewFocus_{-1};
    std::string subtitle_, feedback_, interviewAnswer_;
    const char* prompt_ = nullptr; // Texto estático recalculado pela simulação.
    std::array<SDL_Scancode, 32> inputs_{};
    std::size_t inputCount_{};
};
} // namespace venn
