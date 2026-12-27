#pragma once

#include "occurrence.hpp"
#include "systems.hpp"
#include <SDL3/SDL_scancode.h>
#include <glm/vec3.hpp>
#include <nlohmann/json.hpp>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace venn {

// Clínica de Bane (P06): ferimentos, estoque, procedimentos e cuidados em casa.
// Não depende de Case/View; o integrador chama advance/exert/selfRescue por quadro
// e trata os ganchos de início de cuidado, derrota, saída/retorno e avisos.
class Clinic final : public Health {
public:
    enum class Region : uint8_t { LeftArm, RightArm, LeftLeg, RightLeg, Ribs };
    enum class Severity : uint8_t { Light, Moderate, Severe, Critical };
    enum class Treatment : uint8_t { Compression, Bandage, Tourniquet, Clean, HomeCare };

    static constexpr int treatmentCount = 5;
    // O que o autor pode mudar num procedimento. O efeito e o número de etapas são de cada um.
    struct Care {
        struct Stage { std::string name; float seconds{}; };
        std::string id, name, guide;
        std::vector<Stage> stages;
        int stock{}; // Unidades do material dele ao começar; sem efeito em quem não gasta material.
    };
    using CareTable = std::array<Care, treatmentCount>;
    static constexpr float fullLife = 100.f;
    static constexpr float defeatGameSeconds = 2.f * 24.f * 3600.f;
    static constexpr float selfRescueSeconds = 30.f;

    // Dimensões do CharacterController de Unity (Casa.unity) e altura do olho em pé.
    // P06ContactRegion original usa motor.height/radius; em C++ eles são derivados
    // de eyeHeight para aceitar a altura do olho como parâmetro.
    static constexpr float referenceEyeHeight = 1.78f;
    static constexpr float referenceBodyHeight = 2.04f;
    static constexpr float referenceBodyRadius = .31f;

    struct Injury {
        Region region{};
        Severity severity{};
        int bleeding{}, reopenedBleeding{};
        float infection{}, contamination{}, recovery{}, strain{}, permanent{};
        float tourniquetTime{}, examProgress{};
        bool examined{}, dirty{}, dressed{}, tourniquet{}, healed{}, scar{}, warned{};
        Severity diagnosedSeverity{};
        std::array<int, treatmentCount> treatmentCompleted{}, materialsSpent{};
        int diagnosedBleeding{};
        bool diagnosedInfection{};
        std::array<int, treatmentCount> treatmentStages{};
        std::array<float, treatmentCount> treatmentProgress{};

        float impairment() const;
        bool arm() const;
        bool leg() const;
        void diagnose();
        void reopen();
        void resetTreatment(Treatment treatment);
    };

    struct Impairment { float arms{}, legs{}, chest{}; };
    struct Tick { bool defeated{}; const char* symptom{}; };

    Clinic();
    static const CareTable& usualCare(); // Os procedimentos de fábrica, de treatments.inc.
    // Os mesmos com o que `studio.treatments`, já validado, troca neles.
    static CareTable careOf(const nlohmann::json& treatments);
    // Partida conduzida por blueprints: a vida que acaba só avisa, e quem decide o que vem depois é o jogo.
    explicit Clinic(CareTable care);
    static Clinic fromLegacy(int wounds);

    // CharacterHealth
    Injury& impact(Region region, bool piercing, bool harsh, bool accident = false);
    void recoverAfterDefeat();
    // Abre uma ferida e tira vida. O ponteiro vale até a próxima mudança; nulo: a vida acabou.
    Injury* wound(Region region, Severity severity, int bleeding, float loss);
    // Soma vida e fôlego; `close` cicatriza as feridas abertas e repõe o sangue.
    void heal(float life, float breath, bool close);
    // Região do corpo mais perto de um ponto do mundo; `yaw` em graus.
    Region contactRegion(glm::vec3 at, glm::vec3 feet, float yaw, float eyeHeight) const;

    // P06Bane (regras; apresentação/som/teleporte ficam com Case)
    // hit/bury devolvem a nova lesão (válida até a próxima mutação do vetor) ou nullptr
    // quando a clínica está fora do campo ou quando o impacto derrota Bane.
    // advance: realSeconds rege exame/etapas/esforço/sintomas; gameSeconds rege sangue,
    // infecção, torniquete e recuperação. atHome espelha s.p06Bane.atHome; moving=false
    // equivale a stride<.08/seated/InCabin; usingArms cobre arma/carga/drag.
    Injury* hit(glm::vec3 at, glm::vec3 feet, float yaw, float eyeHeight, bool piercing, Difficulty difficulty);
    Injury* bury();
    void exert(float seconds, float arms, float legs, float chest);
    bool selfRescue(float seconds, bool held);
    Tick advance(float realSeconds, float gameSeconds, bool atHome, bool resting,
                 bool moving = false, bool usingArms = false);
    void defeat();
    void goHome();
    bool leaveProperty(bool resolved);
    bool returnProperty();
    void interrupt();
    void restoreBane();
    void select(int index);
    bool beginExam(int index);
    bool beginTreatment(int index, Treatment treatment);
    bool consumeMedical(Treatment treatment);
    bool key(SDL_Scancode scancode);
    void draw();

    // Modificadores derivados (espelham VennPlayer/VennHunt/VennP06BanePresentation)
    Impairment impairment() const;
    float speedDivisor(bool running) const;
    float speedFactor(bool running) const;
    float staminaDelta(float realSeconds, bool effort) const;
    float aimShake(bool aiming) const override;
    float reloadDivisor() const override;
    float selfRescueStrain() const;
    float breathVolume(bool breathing, bool busy, bool awayOrPanel) const;
    int blurLevel(bool fieldVisible = true) const;

    // Estado clínico e da interface
    float life() const { return life_; }
    float bloodLoss() const { return bloodLoss_; }
    const std::vector<Injury>& injuries() const { return injuries_; }
    bool buried() const { return buried_; }
    bool atHome() const { return atHome_; }
    bool restingAtHome() const { return restingAtHome_; }
    bool rescueExhausted() const { return rescueExhausted_; }
    float escapeProgress() const { return escapeProgress_; }
    float rescuePause() const { return rescuePause_; }
    int bandages() const { return bandages_; }
    int antiseptic() const { return antiseptic_; }
    int tourniquets() const { return tourniquets_; }
    int workingInjury() const { return workingInjury_; }
    int procedure() const { return procedure_; }
    int selected() const { return selected_; }
    float stamina() const { return stamina_; }
    bool busy() const { return buried_ || workingInjury_ >= 0; }
    bool canBeAttacked(bool inCabin = false) const { return !atHome_ && !inCabin && !buried_; }
    bool canUseShotgun() const { return !atHome_ && !busy() && !externalBusy_; }
    int openWounds() const;
    State state() const override;
    // O que se vê dos ferimentos no corpo, do mais novo ao mais velho.
    MarkList marks() const;

    // Avisos e ganchos de um disparo
    const std::string& notice() const { return notice_; }
    void clearNotice() { notice_.clear(); }
    bool takeStartRequest();
    bool takeDefeat();
    bool takeCloseRequest();

    // Contexto fornecido por Case
    void setStamina(float value);
    void setExternalBusy(bool busy) { externalBusy_ = busy; }
    bool externalBusy() const { return externalBusy_; }
    void setFieldFocused(bool focused) { fieldFocused_ = focused; }
    void setRestingAtHome(bool resting);
    void setAtHome(bool home) { atHome_ = home; }

    // Persistência (chaves em português; load aceita o nó da clínica, o save inteiro
    // com "clinica", ou um save antigo com "wounds"/"feridas" inteiro)
    void save(nlohmann::json& json) const;
    void load(const nlohmann::json& json);

    static const char* regionName(Region region);
    static const char* severityName(Severity severity);
    static const char* bleedingName(int bleeding);
    const Care& care(Treatment treatment) const { return care_[static_cast<size_t>(treatment)]; }

private:
    int stageCount(Treatment treatment) const { return static_cast<int>(care(treatment).stages.size()); }
    float stageSeconds(Treatment treatment, int stage) const { return care(treatment).stages[static_cast<size_t>(stage)].seconds; }
    void parseInjury(const nlohmann::json& node, Injury& injury) const;
    void tickCare(float seconds);
    void startCare(int index, int procedure);
    bool canStartCare(int index) const;
    bool hasMedical(Treatment treatment) const;
    bool completeStage(Injury& injury, Treatment treatment, int stage);
    void contactNotice(const Injury& injury);
    void symptom(const std::string& text);
    void ensureSelected();

    CareTable care_;
    bool ruled_ = false; // Conduzida por blueprints.
    float life_ = fullLife;
    float bloodLoss_ = 0.f;
    std::vector<Injury> injuries_;
    bool buried_ = false, atHome_ = false, restingAtHome_ = false, rescueExhausted_ = false;
    float escapeProgress_ = 0.f, rescuePause_ = 0.f;
    int bandages_ = 0, antiseptic_ = 0, tourniquets_ = 0; // Do estoque de `care_`.
    int workingInjury_ = -1, procedure_ = -1;
    int selected_ = 0;
    float symptomWait_ = 0.f;
    std::string symptomText_;
    float stamina_ = 1.f;
    bool fieldFocused_ = true;
    bool externalBusy_ = false;
    bool startRequest_ = false;
    bool defeatPending_ = false;
    bool closeRequest_ = false;
    std::string notice_;
};

} // namespace venn
