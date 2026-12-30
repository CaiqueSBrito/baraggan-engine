#pragma once

#include "occurrence.hpp"
#include "../blueprint/systems.hpp"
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
// e trata os ganchos de início de cuidado, derrota e avisos.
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

    static const CareTable& usualCare(); // Os procedimentos de fábrica, de treatments.inc.
    // Os mesmos com o que `studio.treatments`, já validado, troca neles.
    static CareTable careOf(const nlohmann::json& treatments);
    // `elsewhere`: a resposta a quem pede em campo o que só se faz em casa. A vida que acaba só avisa: o que vem depois é do jogo.
    explicit Clinic(CareTable care, std::string elsewhere = "Só dá para cuidar disto em casa.");

    // CharacterHealth
    // Abre uma ferida e tira vida. O ponteiro vale até a próxima mudança; nulo: a vida acabou.
    Injury* wound(Region region, Severity severity, int bleeding, float loss);
    // Soma vida e fôlego; `close` repõe o sangue e fecha as feridas: só fica a que deixou sequela.
    void heal(float life, float breath, bool close);
    // Região do corpo mais perto de um ponto do mundo; `yaw` em graus.
    Region contactRegion(glm::vec3 at, glm::vec3 feet, float yaw, float eyeHeight) const;

    // P06Bane (regras; apresentação/som/teleporte ficam com Case)
    // advance: realSeconds rege exame/etapas/esforço/sintomas; gameSeconds rege sangue,
    // infecção, torniquete e recuperação. atHome espelha s.p06Bane.atHome; moving=false
    // equivale a stride<.08/seated/InCabin; usingArms cobre arma/carga/drag.
    void bury(float seconds); // Preso até somar este tempo cavando.
    void unbury();
    void dig(float seconds) { escapeSeconds_ = seconds; } // De quem já estava preso ao carregar.
    float digging() const { return escapeSeconds_; }
    void exert(float seconds, float arms, float legs, float chest);
    bool selfRescue(float seconds, bool held);
    Tick advance(float realSeconds, float gameSeconds, bool atHome, bool resting,
                 bool moving = false, bool usingArms = false);
    void interrupt();
    void restoreBane();
    void select(int index);
    bool beginExam(int index);
    bool beginTreatment(int index, Treatment treatment);
    bool consumeMedical(Treatment treatment);
    int* supply(std::string_view item) override;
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
    std::string elsewhere_;
    float escapeSeconds_ = selfRescueSeconds;
    float life_ = fullLife;
    float bloodLoss_ = 0.f;
    std::vector<Injury> injuries_;
    bool buried_ = false, atHome_ = false, restingAtHome_ = false, rescueExhausted_ = false;
    float escapeProgress_ = 0.f, rescuePause_ = 0.f;
    int bandages_ = 0, antiseptic_ = 0, tourniquets_ = 0; // Do estoque de `care_`.
    int workingInjury_ = -1, procedure_ = -1;
    int selected_ = 0;
    int revealed_ = -1; // O ferimento que a rolagem da lista já alcançou.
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
