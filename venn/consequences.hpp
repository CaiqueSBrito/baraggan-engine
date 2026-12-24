#pragma once

#include "occurrence.hpp"

#include <glm/vec3.hpp>
#include <nlohmann/json.hpp>

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace venn {
struct Room;
struct View;

// Vínculo do hospedeiro (Daren) com a criatura.
enum class P06Link : std::uint8_t { Linked, Recovering, Recovered, HostLost };
// Desfecho da ocorrência P06.
enum class P06Result : std::uint8_t { Open, Success, Partial, Failure };
// Rota de pagamento escolhida pelo desfecho.
enum class P06PaymentRoute : std::uint8_t { None, Mara, Reserve, Bank, Invalid };
// Ação de campo em andamento sobre uma vítima.
enum class P06FieldAction : std::uint8_t { None, Treat, Rescue };
// Etapa de socorro: bandagem (compressão) e depois limpeza.
enum class P06Treatment : std::uint8_t { Bandage, Clean };

// Constantes de P06 portadas do C# (VennP06*.cs).
inline constexpr float kP06Day = 86400.0f;
inline constexpr float kP06CriticalTime = 3600.0f;
inline constexpr float kP06ShockTime = 1800.0f;
inline constexpr float kP06BurialTime = 30.0f;
inline constexpr float kP06RescueTime = 30.0f;
inline constexpr float kP06TreatStageTime = 3.0f;
inline constexpr float kP06DustTime = 6.0f * 3600.0f; // A poeira some sozinha.
inline constexpr float kP06DefeatTime = 2.0f * kP06Day;
inline constexpr int kP06AgreedPayment = 750;
inline constexpr int kP06DiscountPercent = 90;
inline constexpr const char* kP06TruckSupport = "p04-passenger-seat";
inline constexpr const char* kP06ReserveSite = "BedsideTable";
inline constexpr const char* kP06WorkEvidence = "Obra · Rua do Curtume, 118";

// Estado clínico e social de um residente. Posição fica em GameState::actors.
struct ResidentState {
    std::string id;
    std::string supportId;  // vazio = sem apoio; kP06TruckSupport ou id de móvel
    Physical physical = Physical::Healthy;
    Cause cause = Cause::None;
    Cause deathCause = Cause::None;
    float deathAt = 0.0f;
    float remaining = 0.0f;
    float shock = 0.0f;
    int treatmentStage = 0;
    float dust = 0.0f; // Poeira de desabamento no corpo, de 0 a 1.
    bool buried = false;
    bool grieving = false;
    bool distrust = false;
    bool sleeping = false;
    bool evacuating = false;
    bool blood = false;
    Cause bloodCause = Cause::None;
    float bloodYaw = 0.0f;
    glm::vec3 bloodPosition{};
    std::vector<std::string> witnessedBy;
    std::vector<std::string> knownBodies;
    std::vector<std::string> witnessedCriticalImpact;
};

// Móvel que pode servir de apoio (cama, sofá). Fornecido pelo Case a cada quadro.
struct FurnitureSpot {
    std::string id;
    glm::vec3 seat{};
    float yaw = 0.0f;
    bool usable = false;
    bool sleeping = false;
};

// Acesso de um residente à casa, calculado pelo Case a partir da geometria.
struct ResidentAccess {
    bool outside = false;
    bool escape = false;
    bool hygiene = false;
    bool food = false;
    bool rest = false;
    bool living = false;
};

struct HabitabilityInput {
    bool diningTableUsable = false;
    bool sofaUsable = false;
    std::array<ResidentAccess, 4> residents{};
};

// Estado da reserva (BedsideTable) fornecido pelo Case.
struct ReserveAccess {
    bool exists = false;
    bool destroyed = false;
    bool floorMissing = false;
    bool payeeFound = false;
    bool reachableFromFront = false;
    bool reachableFromRear = false;
};

struct Outcome {
    P06Result result = P06Result::Open;
    P06PaymentRoute route = P06PaymentRoute::None;
    int paidPercent = 0;
    int agreedPayment = kP06AgreedPayment;
    int paid = 0;
    int due = 0;
    int living = 0;
    bool baneDeath = false;
    bool escaped = false;
    bool killed = false;
    bool buried = false;
    bool uninhabitable = false;
    std::string classification;
    std::string reason;
};

struct TalkResult {
    std::string text;
    bool needsDarenReply = false;
    bool recordedWork = false;
    bool deliveredPayment = false;
};

// Mecânicas P06 de consequências: ferimentos, socorro, transporte, habitabilidade,
// morte, enterro da criatura, desfecho e pagamento. Um único objeto por ocorrência.
class Consequences {
public:
    static constexpr int kResidentCount = 4;
    // Devolve o ponto ajustado ao chão, ou vazio para usar o valor de fallback.
    using GroundSampler = std::function<std::optional<glm::vec3>(const glm::vec3&)>;
    // Consome um item de socorro; devolve false se faltar material.
    using MedicalConsumer = std::function<bool(P06Treatment)>;

    Consequences() = default;
    Consequences(const Consequences&) = delete;
    Consequences& operator=(const Consequences&) = delete;

    // Configuração feita pelo Case. attach deve ser chamado antes de qualquer outro método.
    void attach(GameState& game);
    void setPlayerPose(const glm::vec3& feet, float yaw);
    void setGroundSampler(GroundSampler sampler);
    void setMedicalConsumer(MedicalConsumer consumer);
    void setTruck(bool enabled, bool playerAtSeat, const glm::vec3& seat, const glm::vec3& exit, float yaw);
    void setFurniture(const FurnitureSpot& spot);
    void clearFurniture();
    void setResidentSleeping(int resident, bool sleeping);
    void setPayee(int resident);
    void setReserveAccess(const ReserveAccess& access);
    void setHabitabilityInput(const HabitabilityInput& input);
    void markHabitabilityDirty();

    // Quadro e eventos.
    void advance(GameState& game, const Room& room, const View& view, float real, float gameSeconds);
    void hit(const Hit& impact, GameState& game);
    void advanceDefeat();

    // Ações do jogador e diálogo.
    bool beginRescue(int resident, bool held, float dt);
    bool inspectBody(int resident);
    bool carry(int resident);
    // Acomoda o carregado no banco do passageiro, se acessível; senão no móvel indicado; senão no chão.
    bool setDown(const std::string& targetId);
    // Põe o carregado no chão, mesmo com banco ou móvel ao alcance.
    bool setDownOnGround();
    bool canCollectPayment() const;
    bool collectPayment();
    TalkResult talk(int speaker);
    bool readSource(const std::string& sourceId, const std::string& displayName, bool destroyed);
    static const char* sourceKind(const std::string& sourceId);

    // Dano, criatura e desfecho.
    // Chamar em todo impacto sobre um site da P06 (VennDestruction.cs: dirty + limpeza).
    void markSiteImpact();
    // Regra de P06DamageSources sem colapso: registra a fonte e, se for a reserva com breach>=4,
    // marca a reserva destruída. Também marca habitabilidade e limpeza como o C# faz no impacto.
    void applyDamageSource(const std::string& sourceId, int breach);
    // Colapso de área: registra fontes e reserva e aplica trauma aos residentes dentro.
    void collapseArea(const std::vector<std::string>& sourceIds, const std::vector<int>& residentsInside, Cause cause);
    // O pó de um desabamento próximo pousa no morador; não limpa quem já está pior.
    void dusted(int resident, float amount);
    bool buryCreature(const glm::vec3& anchor);
    bool takeBurialEmerged();
    void linkedCreatureDeath();
    bool takeCreatureKill();
    void creatureKilled();
    void creatureEscaped();
    Outcome evaluateOutcome(bool restoring = false);

    // Consultas.
    const ResidentState& resident(int i) const;
    // O que se vê no corpo: ferimentos pela causa, curativo pelo socorro e poeira.
    MarkList marks(int resident) const;
    Physical physical(int i) const;
    bool canWalk(int i) const;
    bool residentSheltered(int i) const;
    bool passengerAvailable() const;
    bool carrying() const;
    int carried() const;
    bool caseBusy() const;
    bool routineInterrupted(int i) const;
    P06Link link() const;
    P06Result result() const;
    P06PaymentRoute paymentRoute() const;
    bool hostCritical() const;
    bool hostRecovered() const;
    bool reserveLost() const;
    bool creatureBuried() const;
    bool escaped() const;
    bool killed() const;
    bool uninhabitable() const;
    bool baneDeath() const;
    bool workKnown() const;
    float cleaningRemaining() const;
    bool consumeCleaningCompleted();
    float burialRemaining() const;
    const glm::vec3& burialAnchor() const;
    float fieldProgress() const;
    int fieldVictim() const;
    P06FieldAction fieldAction() const;
    float hostAge() const;
    float hostRemaining() const;
    float defeatElapsed() const;
    int paidPercent() const;
    int paidAmount() const;
    const std::vector<std::string>& destroyedSources() const;
    const std::vector<std::string>& evidence() const;
    const std::vector<std::string>& notes() const;
    bool isSourceDestroyed(const std::string& sourceId) const;
    bool canAskWork(int speaker) const;
    const std::string& notice() const;
    void clearNotice();
    // Texto do prompt de interação; vazio quando não há ação.
    std::string casePrompt(int victim, bool hasBandage, bool hasAntiseptic, bool atReserve) const;
    // Texto de situação/pagamento equivalente a P06ReportStatus.
    std::string reportStatus() const;
    // Espelha o estado na GameState (physical, support, carried, critical, rescued).
    void mirror(GameState& game) const;
    // Grava/lê a seção "consequencias" do JSON raiz.
    void save(nlohmann::json& root) const;
    void load(const nlohmann::json& root);

private:
    struct Truck {
        bool enabled = false;
        bool playerAtSeat = false;
        glm::vec3 seat{};
        glm::vec3 exit{};
        float yaw = 0.0f;
    };

    void interrupt();
    float hold(int resident, P06FieldAction action, float dt);
    bool rescueStep(int resident, float dt);
    bool treatStep(int resident, float dt);
    void trauma(int resident, Cause cause);
    void die(int resident, Cause cause, bool expired, float elapsedBehind);
    void learnDeath(int observer, int victim, bool witnessed, bool sawBane);
    void discoverBodies();
    void tickResidents(float gameSeconds);
    void advanceResidentConditions(float seconds);
    void dismountSupport(int resident);
    void tickHostCondition(float seconds);
    void releaseHost();
    void tickBurial(float real);
    void tickCleaning(float seconds);
    void placeResident(int resident, const glm::vec3& feet, float yaw);
    void placeSupported(int resident);
    void placeSupportedActors();
    glm::vec3 groundAt(const glm::vec3& desired, const glm::vec3& fallback) const;
    bool setDownCarried(bool force, const std::string& targetId);
    bool supportOccupied(const std::string& supportId) const;
    const FurnitureSpot* findFurniture(const std::string& id) const;
    bool usableFurniture(const std::string& id) const;
    void evaluateHabitability();
    bool damagedHouseHabitable() const;
    void evaluateOutcomeInternal(bool restoring);
    bool deliverPayment(P06PaymentRoute route);
    void recordWork(const std::string& source);
    void syncCreature(const GameState& game);
    bool validResident(int resident) const;
    bool sightClear(const glm::vec3& from, const glm::vec3& to) const;
    bool seesBody(int observer, int victim, bool instant) const;
    bool canWitness(int resident) const;
    bool canDie(Cause cause) const;
    ResidentState& slot(int resident);
    float clock() const; // Segundos do relógio da ocorrência, os mesmos de ResidentState::deathAt.
    Actor& actor(int resident) const;

    GameState* game_ = nullptr;
    const Room* room_ = nullptr;
    const View* view_ = nullptr;
    glm::vec3 playerFeet_{};
    float playerYaw_ = 0.0f;
    GroundSampler groundSampler_;
    MedicalConsumer medicalConsumer_;
    Truck truck_;
    std::vector<FurnitureSpot> furniture_;
    std::array<ResidentState, kResidentCount> residents_{{{"Mara"}, {"Daren"}, {"Lia"}, {"Nilo"}}};
    int payee_ = -1;
    ReserveAccess reserve_{};
    HabitabilityInput habitability_{};
    bool habitabilityInputSet_ = false;
    bool examinedHabitability_ = false;
    bool habitabilityDirty_ = true;
    bool tickingResidents_ = false;
    float discoveryTimer_ = 0.0f;
    P06Link link_ = P06Link::Linked;
    float hostAge_ = 0.0f;
    float hostRemaining_ = 0.0f;
    P06Result result_ = P06Result::Open;
    P06PaymentRoute paymentRoute_ = P06PaymentRoute::None;
    int paidPercent_ = 0;
    bool killed_ = false;
    bool escaped_ = false;
    bool uninhabitable_ = false;
    bool baneDeath_ = false;
    bool workKnown_ = false;
    bool reserveDestroyed_ = false;
    std::vector<std::string> destroyedSources_;
    std::vector<std::string> evidence_;
    std::vector<std::string> notes_;
    int carried_ = -1;
    int fieldVictim_ = -1;
    P06FieldAction fieldAction_ = P06FieldAction::None;
    float fieldProgress_ = 0.0f;
    bool fieldHeld_ = false;
    float burialRemaining_ = 0.0f;
    glm::vec3 burialAnchor_{};
    bool burialEmerged_ = false;
    bool creatureKillPending_ = false;
    float cleaningRemaining_ = 0.0f;
    bool cleaningCompleted_ = false;
    float defeatElapsed_ = 0.0f;
    std::string notice_;
};
}  // namespace venn
