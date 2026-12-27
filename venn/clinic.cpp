#include "clinic.hpp"
#include "gamepad.hpp"

#include <imgui.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <initializer_list>
#include <limits>
#include <utility>

namespace venn {

namespace {

constexpr const char* kRegionNames[] = {
    "Braço esquerdo", "Braço direito", "Perna esquerda", "Perna direita", "Costelas"
};
constexpr const char* kSeverityNames[] = {"Leve", "Moderada", "Grave", "Crítica"};
constexpr const char* kBleedingNames[] = {
    "sem hemorragia", "hemorragia leve", "hemorragia moderada", "hemorragia grave"
};
constexpr float kExamSeconds = 3.5f;
constexpr float kSelfRescueSeconds = Clinic::selfRescueSeconds;
constexpr float kSymptomSeconds = 7.f;

constexpr ImVec4 kInk{.93f, .90f, .84f, 1.f};
constexpr ImVec4 kMuted{.73f, .75f, .71f, 1.f};
constexpr ImVec4 kAmber{.96f, .76f, .48f, 1.f};

bool validTreatment(int treatment)
{
    return treatment >= 0 && treatment < Clinic::treatmentCount;
}

int clampInt(int value, int lo, int hi)
{
    return std::max(lo, std::min(hi, value));
}

int toInt(double value)
{
    if (!std::isfinite(value)) return 0;
    const long long rounded = std::llround(value);
    return static_cast<int>(std::clamp(rounded,
        static_cast<long long>(std::numeric_limits<int>::min()),
        static_cast<long long>(std::numeric_limits<int>::max())));
}

const nlohmann::json* findField(const nlohmann::json& object, std::initializer_list<const char*> keys)
{
    if (!object.is_object()) return nullptr;
    for (const char* key : keys) {
        auto it = object.find(key);
        if (it != object.end() && !it->is_null()) return &*it;
    }
    return nullptr;
}

float readFloat(const nlohmann::json& object, std::initializer_list<const char*> keys, float fallback)
{
    const nlohmann::json* field = findField(object, keys);
    if (!field || !field->is_number()) return fallback;
    const double value = field->get<double>();
    return std::isfinite(value) ? static_cast<float>(value) : fallback;
}

int readInt(const nlohmann::json& object, std::initializer_list<const char*> keys, int fallback)
{
    const nlohmann::json* field = findField(object, keys);
    if (!field || !field->is_number()) return fallback;
    const double value = field->get<double>();
    return std::isfinite(value) ? toInt(value) : fallback;
}

bool readBool(const nlohmann::json& object, std::initializer_list<const char*> keys, bool fallback)
{
    const nlohmann::json* field = findField(object, keys);
    if (!field) return fallback;
    if (field->is_boolean()) return field->get<bool>();
    if (field->is_number()) return field->get<double>() != 0.0;
    return fallback;
}

template <size_t N>
void readIntArray(const nlohmann::json& object, std::initializer_list<const char*> keys,
                  std::array<int, N>& out)
{
    const nlohmann::json* field = findField(object, keys);
    if (!field || !field->is_array()) return;
    for (size_t i = 0; i < N && i < field->size(); ++i) {
        const auto& item = (*field)[i];
        if (item.is_number()) {
            const double value = item.get<double>();
            if (std::isfinite(value)) out[i] = toInt(value);
        }
    }
}

template <size_t N>
void readFloatArray(const nlohmann::json& object, std::initializer_list<const char*> keys,
                    std::array<float, N>& out)
{
    const nlohmann::json* field = findField(object, keys);
    if (!field || !field->is_array()) return;
    for (size_t i = 0; i < N && i < field->size(); ++i) {
        const auto& item = (*field)[i];
        if (item.is_number()) {
            const double value = item.get<double>();
            if (std::isfinite(value)) out[i] = static_cast<float>(value);
        }
    }
}

float moveTowards(float current, float target, float delta)
{
    if (std::abs(target - current) <= delta) return target;
    return current + (target > current ? delta : -delta);
}

bool hasInjuryMarker(const nlohmann::json& object)
{
    if (!object.is_object()) return false;
    for (const char* key : {
             "vida", "life", "sangue_perdido", "bloodLoss", "soterrado", "buried",
             "em_casa", "atHome", "repousando", "restingAtHome", "resgate_esgotado",
             "rescueExhausted", "progresso_saida", "escapeProgress", "pausa_saida",
             "rescuePause", "bandagens", "bandages", "antisseptico", "antiseptic",
             "torniquetes", "tourniquets", "ferida_ativa", "workingInjury",
             "procedimento", "procedure", "selecionada", "selected", "espera_sintoma",
             "symptomWait", "alento", "stamina"}) {
        if (object.contains(key)) return true;
    }
    for (const char* key : {"feridas", "injuries"}) {
        auto it = object.find(key);
        if (it != object.end() && it->is_array()) return true;
    }
    return false;
}

void fillInjuryJson(nlohmann::json& node, const Clinic::Injury& injury)
{
    node = nlohmann::json::object();
    node["regiao"] = static_cast<int>(injury.region);
    node["gravidade"] = static_cast<int>(injury.severity);
    node["sangramento"] = injury.bleeding;
    node["reaberto"] = injury.reopenedBleeding;
    node["infeccao"] = injury.infection;
    node["contaminacao"] = injury.contamination;
    node["recuperacao"] = injury.recovery;
    node["esforco"] = injury.strain;
    node["sequela"] = injury.permanent;
    node["tempo_torniquete"] = injury.tourniquetTime;
    node["progresso_exame"] = injury.examProgress;
    node["examinada"] = injury.examined;
    node["suja"] = injury.dirty;
    node["curativo"] = injury.dressed;
    node["torniquete"] = injury.tourniquet;
    node["curada"] = injury.healed;
    node["cicatriz"] = injury.scar;
    node["avisada"] = injury.warned;
    node["gravidade_exame"] = static_cast<int>(injury.diagnosedSeverity);
    node["sangramento_exame"] = injury.diagnosedBleeding;
    node["infeccao_exame"] = injury.diagnosedInfection;
    node["etapas_feitas"] = injury.treatmentCompleted;
    node["materiais_gastos"] = injury.materialsSpent;
    node["etapas"] = injury.treatmentStages;
    node["progresso"] = injury.treatmentProgress;
}

} // namespace

// ---------------------------------------------------------------------------
// Injury (P06Injury)
// ---------------------------------------------------------------------------

float Clinic::Injury::impairment() const
{
    return permanent + (healed ? 0.f
        : (static_cast<float>(static_cast<int>(severity)) * .26f + infection * .13f)
            * (1.f - .65f * recovery));
}

bool Clinic::Injury::arm() const
{
    return region == Region::LeftArm || region == Region::RightArm;
}

bool Clinic::Injury::leg() const
{
    return region == Region::LeftLeg || region == Region::RightLeg;
}

void Clinic::Injury::diagnose()
{
    examined = true;
    diagnosedSeverity = severity;
    diagnosedBleeding = bleeding;
    diagnosedInfection = infection > 0.f;
    examProgress = 0.f;
}

void Clinic::Injury::reopen()
{
    bleeding = reopenedBleeding;
    dressed = false;
    recovery *= .5f;
    warned = false;
    strain = 0.f;
    resetTreatment(Treatment::Bandage);
    resetTreatment(Treatment::Compression);
    resetTreatment(Treatment::Tourniquet);
    resetTreatment(Treatment::HomeCare);
}

void Clinic::Injury::resetTreatment(Treatment treatment)
{
    const int proc = static_cast<int>(treatment);
    if (!validTreatment(proc)) return;
    treatmentStages[proc] = 0;
    treatmentProgress[proc] = 0.f;
}

// ---------------------------------------------------------------------------
// CharacterHealth
// ---------------------------------------------------------------------------

const Clinic::CareTable& Clinic::usualCare()
{
    static const CareTable table = [] {
        CareTable all;
        size_t next = 0;
#define VENN_CARE(id, name, guide, stock) all[next++] = {id, name, guide, {}, stock};
#define VENN_CARE_STAGE(name, seconds) all[next - 1].stages.push_back({name, seconds});
#include "treatments.inc"
#undef VENN_CARE_STAGE
#undef VENN_CARE
        return all;
    }();
    return table;
}

Clinic::Clinic() : Clinic(usualCare())
{
    ruled_ = false;
}

Clinic::Clinic(CareTable care) : care_(std::move(care)), ruled_(true)
{
    bandages_ = care_[static_cast<size_t>(Treatment::Bandage)].stock;
    antiseptic_ = care_[static_cast<size_t>(Treatment::Clean)].stock;
    tourniquets_ = care_[static_cast<size_t>(Treatment::Tourniquet)].stock;
}

Clinic::CareTable Clinic::careOf(const nlohmann::json& treatments)
{
    CareTable table = usualCare();
    for (Care& care : table) {
        const auto own = treatments.find(care.id);
        if (own == treatments.end()) continue;
        care.name = own->value("nome", care.name);
        care.guide = own->value("guia", care.guide);
        care.stock = own->value("estoque", care.stock);
        for (size_t stage = 0; stage < care.stages.size(); ++stage) {
            if (own->contains("etapas")) care.stages[stage].name = own->at("etapas").at(stage).get<std::string>();
            if (own->contains("segundos")) care.stages[stage].seconds = own->at("segundos").at(stage).get<float>();
        }
    }
    return table;
}

Clinic::Injury* Clinic::wound(Region region, Severity severity, int bleeding, float loss)
{
    if (ruled_ && life_ <= 0.f) return nullptr;
    interrupt();
    life_ = std::max(0.f, life_ - loss);
    Injury injury;
    injury.region = region;
    injury.severity = severity;
    injury.bleeding = injury.reopenedBleeding = bleeding;
    injury.dirty = bleeding > 0;
    injury.scar = severity >= Severity::Severe;
    injuries_.push_back(injury);
    if (life_ > 0.f) return &injuries_.back();
    defeat();
    return nullptr;
}

void Clinic::heal(float life, float breath, bool close)
{
    life_ = std::clamp(life_ + life, 0.f, fullLife);
    stamina_ = std::clamp(stamina_ + breath, 0.f, 1.f);
    if (!close) return;
    interrupt();
    bloodLoss_ = 0.f;
    for (Injury& injury : injuries_) {
        injury.healed = true;
        injury.bleeding = 0;
        injury.recovery = 1.f;
        injury.tourniquetTime = injury.infection = injury.strain = injury.contamination = 0.f;
        injury.tourniquet = injury.dressed = injury.dirty = injury.warned = false;
    }
}

Clinic Clinic::fromLegacy(int wounds)
{
    Clinic clinic;
    const int count = clampInt(wounds, 0, 99);
    for (int i = 0; i < count; ++i) {
        Injury injury;
        injury.region = Region::RightArm;
        injury.severity = Severity::Moderate;
        clinic.injuries_.push_back(injury);
    }
    return clinic;
}

Clinic::Injury& Clinic::impact(Region region, bool piercing, bool harsh, bool accident)
{
    const int tier = accident ? 2 : (piercing ? 1 : 0) + (harsh ? 1 : 0);
    const int bleeding = tier;
    const float damage = tier == 0 ? 12.f : tier == 1 ? 27.f : 46.f;
    // A proteção não impede causas indiretas nem devolve vida já perdida.
    const float minimum = !accident && !harsh ? std::min(life_, 1.f) : 0.f;
    life_ = std::max(minimum, life_ - damage);
    Injury injury;
    injury.region = static_cast<Region>(clampInt(static_cast<int>(region), 0, 4));
    injury.severity = static_cast<Severity>(clampInt(tier, 0, 3));
    injury.bleeding = bleeding;
    injury.reopenedBleeding = bleeding;
    injury.dirty = true;
    injury.scar = piercing || accident;
    injuries_.push_back(injury);
    return injuries_.back();
}

void Clinic::recoverAfterDefeat()
{
    life_ = fullLife;
    bloodLoss_ = escapeProgress_ = rescuePause_ = 0.f;
    buried_ = rescueExhausted_ = restingAtHome_ = false;
    atHome_ = true;
    workingInjury_ = procedure_ = -1;
    for (int i = static_cast<int>(injuries_.size()) - 1; i >= 0; --i) {
        Injury& injury = injuries_[i];
        if (injury.permanent <= 0.f) {
            injuries_.erase(injuries_.begin() + i);
            continue;
        }
        injury.healed = true;
        injury.bleeding = 0;
        injury.recovery = 1.f;
        injury.tourniquetTime = injury.infection = injury.strain = injury.contamination = 0.f;
        injury.tourniquet = injury.dressed = injury.dirty = injury.warned = false;
        injury.diagnose();
    }
}

// ---------------------------------------------------------------------------
// P06Bane: contato, soterramento, esforço, resgate, cuidado e tick
// ---------------------------------------------------------------------------

Clinic::Region Clinic::contactRegion(glm::vec3 at, glm::vec3 feet, float yaw, float eyeHeight) const
{
    const glm::vec3 local = at - feet;
    float angle = yaw * .0174532924f;
    if (angle > 3.14159265f) angle -= 6.2831853f;
    if (angle < -3.14159265f) angle += 6.2831853f;
    const float s = std::sin(angle), c = std::cos(angle);
    // Eixos locais do atacante (frente = +Z em Unity): direita local = (c, 0, -s).
    const float x = local.x * c - local.z * s;
    const float y = local.y;
    const float scale = eyeHeight > .05f ? eyeHeight / referenceEyeHeight : 1.f;
    const float height = referenceBodyHeight * scale;
    const float radius = referenceBodyRadius * scale;
    const float level = y / height;
    const bool left = x < 0.f;
    if (level < .48f) return left ? Region::LeftLeg : Region::RightLeg;
    if (std::abs(x) >= radius * .52f) return left ? Region::LeftArm : Region::RightArm;
    return Region::Ribs;
}

Clinic::Injury* Clinic::hit(glm::vec3 at, glm::vec3 feet, float yaw, float eyeHeight,
                            bool piercing, Difficulty difficulty)
{
    if (atHome_) return nullptr;
    interrupt();
    const bool harsh = static_cast<int>(difficulty) >= 2;
    Injury& injury = impact(contactRegion(at, feet, yaw, eyeHeight), piercing, harsh, false);
    contactNotice(injury);
    if (life_ <= 0.f) {
        defeat();
        return nullptr;
    }
    // O ponteiro permanece válido até o próximo impact()/load()/recoverAfterDefeat().
    return &injuries_.back();
}

Clinic::Injury* Clinic::bury()
{
    if (atHome_ || buried_) return nullptr;
    interrupt();
    const size_t index = injuries_.size();
    impact(Region::Ribs, false, false, true);
    Injury& injury = injuries_[index];
    buried_ = true;
    escapeProgress_ = rescuePause_ = 0.f;
    rescueExhausted_ = false;
    stamina_ = std::min(stamina_, .65f);
    contactNotice(injury);
    if (life_ <= 0.f) {
        defeat();
        return nullptr;
    }
    return &injuries_.back();
}

void Clinic::exert(float seconds, float arms, float legs, float chest)
{
    if (!(seconds > 0.f)) return;
    const bool wasBuried = buried_;
    for (Injury& injury : injuries_) {
        if (injury.healed || injury.reopenedBleeding == 0 || injury.tourniquet
            || (injury.bleeding > 0 && (!wasBuried || injury.bleeding >= 3))) {
            continue;
        }
        const float effort = injury.arm() ? arms : injury.leg() ? legs : chest;
        if (effort <= 0.f) continue;
        const float threshold = injury.bleeding > 0 ? 18.f : injury.dressed ? 17.f : 9.f;
        injury.strain += seconds * effort
            * (1.f + static_cast<float>(static_cast<int>(injury.severity)) * .3f)
            * (1.f - .65f * injury.recovery) / threshold;
        if (!injury.warned && injury.strain >= .65f) {
            injury.warned = true;
            symptom(std::string(regionName(injury.region)) + ": a dor aumenta com o esforço.");
        }
        if (injury.strain < 1.f) continue;
        if (injury.bleeding > 0) {
            injury.bleeding++;
            injury.strain = 0.f;
            symptom(std::string(regionName(injury.region)) + ": o esforço piorou o sangramento.");
        } else {
            injury.reopen();
            if (wasBuried) injury.bleeding = std::min(3, injury.bleeding + 1);
            symptom(std::string(regionName(injury.region)) + ": o ferimento abriu de novo.");
        }
    }
}

float Clinic::selfRescueStrain() const
{
    const Impairment imp = impairment();
    return 1.f + .28f * imp.arms + .26f * imp.legs + .42f * imp.chest;
}

bool Clinic::selfRescue(float seconds, bool held)
{
    if (!buried_ || !(seconds > 0.f)) return false;
    if (!held) escapeProgress_ = 0.f;
    if (rescueExhausted_ || !held) {
        rescuePause_ = std::max(0.f, rescuePause_ - seconds);
        stamina_ = std::min(1.f, stamina_ + seconds * .24f);
        if (rescuePause_ <= 0.f && stamina_ >= .45f) rescueExhausted_ = false;
        return false;
    }
    const float strain = selfRescueStrain();
    escapeProgress_ += seconds / strain;
    stamina_ = std::max(0.f, stamina_ - seconds * .08f * strain);
    exert(seconds, 1.f, .65f, 1.f);
    if (escapeProgress_ >= kSelfRescueSeconds) {
        buried_ = false;
        escapeProgress_ = 0.f;
        notice_ = "Livre dos escombros.";
        return true;
    }
    if (stamina_ <= 0.f) {
        rescueExhausted_ = true;
        rescuePause_ = 2.f;
        symptom("Sem fôlego. Continue segurando E: volto a cavar quando recuperar o ar.");
    }
    return false;
}

Clinic::Tick Clinic::advance(float realSeconds, float gameSeconds, bool atHome, bool resting,
                              bool moving, bool usingArms)
{
    Tick tick{};
    symptomText_.clear();
    if (!(realSeconds > 0.f) || (ruled_ && life_ <= 0.f)) return tick;

    if (atHome) atHome_ = true;
    const bool away = atHome_ || atHome;
    if (!fieldFocused_) interrupt();
    else tickCare(realSeconds);

    float loss = 0.f;
    const bool restingNow = (away && restingAtHome_) || resting;
    const bool atRest = restingNow || !moving;
    if (away) {
        stamina_ = moveTowards(stamina_, 1.f, realSeconds * (restingNow ? .25f : .09f));
    }

    for (size_t i = 0; i < injuries_.size(); ++i) {
        Injury& injury = injuries_[i];
        if (injury.healed) continue;
        if (injury.bleeding > 0) {
            const float blood = (injury.bleeding == 1 ? .014f
                : injury.bleeding == 2 ? .042f : .085f) * gameSeconds;
            loss += blood;
            bloodLoss_ = std::min(1.f, bloodLoss_ + blood / fullLife);
        }
        if (injury.dirty || injury.infection > .4f) {
            injury.contamination += gameSeconds;
            if (injury.contamination >= 450.f) {
                injury.infection = std::min(1.f, injury.infection + gameSeconds / 2600.f);
            }
        }
        if (injury.infection > .3f) {
            loss += (injury.infection - .3f) * .025f * gameSeconds;
            if (injury.infection >= .76f) injury.permanent = std::max(injury.permanent, .28f);
        }
        if (injury.tourniquet) {
            injury.tourniquetTime += gameSeconds;
            if (injury.tourniquetTime >= 3600.f) {
                injury.permanent = std::max(injury.permanent, .36f);
                loss += .025f * gameSeconds;
            }
        }
        const bool regionAtRest = atRest && (!injury.arm() || !usingArms);
        if (regionAtRest && !buried_) {
            injury.strain = std::max(0.f, injury.strain - realSeconds * .15f);
            if (injury.strain < .4f) injury.warned = false;
        }
        if (injury.bleeding != 0 || injury.infection != 0.f || injury.tourniquet) continue;
        const float total = injury.severity == Severity::Light ? 7200.f
            : injury.severity == Severity::Moderate ? 21600.f
            : injury.severity == Severity::Severe ? 64800.f : 86400.f;
        const int homeCare = static_cast<int>(Treatment::HomeCare);
        const float limit = injury.severity >= Severity::Severe
            && injury.treatmentStages[homeCare] < stageCount(Treatment::HomeCare) ? .65f : 1.f;
        // O teto só limita o avanço da recuperação.
        if (injury.recovery < limit) {
            const float pace = (regionAtRest ? (restingNow ? 1.65f : 1.f) : .32f)
                * (injury.dressed ? 1.2f : .85f);
            injury.recovery = std::min(limit, injury.recovery + gameSeconds * pace / total);
        }
        if (injury.recovery >= 1.f) {
            injury.healed = true;
            injury.dressed = false;
            if (workingInjury_ == static_cast<int>(i) && procedure_ >= 0) interrupt();
        }
    }

    life_ -= loss;
    if (life_ <= 0.f) {
        defeat();
        tick.defeated = true;
        return tick;
    }
    if (loss == 0.f) {
        life_ = std::min(fullLife, life_ + gameSeconds * (restingNow ? .012f : .002f));
        bloodLoss_ = std::max(0.f, bloodLoss_ - gameSeconds * (restingNow ? .00015f : .000025f));
    }

    if (symptomWait_ > 0.f) {
        symptomWait_ = std::max(0.f, symptomWait_ - realSeconds);
        if (symptomWait_ > 0.f) return tick;
    }
    if (bloodLoss_ >= .32f) {
        symptom("Fraqueza e visão turva. Preciso estancar a hemorragia.");
        tick.symptom = symptomText_.c_str();
    } else {
        for (const Injury& injury : injuries_) {
            if (injury.healed || (injury.infection < .25f && injury.tourniquetTime < 1800.f)) continue;
            std::string text = regionName(injury.region);
            text += injury.tourniquet ? ": está adormecendo abaixo do torniquete."
                                      : ": a pele está quente e lateja.";
            symptom(text);
            tick.symptom = symptomText_.c_str();
            break;
        }
    }
    return tick;
}

void Clinic::defeat()
{
    if (ruled_) {
        life_ = 0.f;
        interrupt();
        defeatPending_ = true;
        return;
    }
    if (atHome_ && life_ > 0.f) return;
    interrupt();
    goHome();
    recoverAfterDefeat();
    stamina_ = 1.f;
    selected_ = 0;
    defeatPending_ = true;
    notice_ = "Acordei em casa. Dois dias se passaram.";
}

void Clinic::goHome()
{
    atHome_ = true;
}

bool Clinic::leaveProperty(bool resolved)
{
    if (atHome_ || busy() || externalBusy_) return false;
    goHome();
    notice_ = resolved ? "Saí da propriedade." : "Saí da propriedade. O caso continua em andamento.";
    return true;
}

bool Clinic::returnProperty()
{
    if (!atHome_ || busy()) return false;
    atHome_ = false;
    restingAtHome_ = false;
    notice_ = "De volta à propriedade.";
    return true;
}

void Clinic::interrupt()
{
    workingInjury_ = procedure_ = -1;
    if (buried_) escapeProgress_ = 0.f;
}

void Clinic::restoreBane()
{
    selected_ = 0;
    symptomWait_ = 0.f;
    symptomText_.clear();
    if (workingInjury_ >= 0 && workingInjury_ < static_cast<int>(injuries_.size())) {
        selected_ = workingInjury_;
    }
    ensureSelected();
}

void Clinic::select(int index)
{
    if (busy()) return;
    if (index < 0 || index >= static_cast<int>(injuries_.size())) return;
    selected_ = index;
}

bool Clinic::beginExam(int index)
{
    if (!canStartCare(index)) return false;
    startCare(index, -1);
    return true;
}

bool Clinic::beginTreatment(int index, Treatment treatment)
{
    if (!canStartCare(index)) return false;
    const int proc = static_cast<int>(treatment);
    if (!validTreatment(proc)) return false;
    Injury& injury = injuries_[index];
    if (injury.healed) {
        notice_ = "Este ferimento já cicatrizou.";
        return false;
    }
    if (treatment == Treatment::HomeCare && !atHome_) {
        notice_ = ruled_ ? "Só dá para cuidar disto em casa." : "Na caçamba da F-1000: F7 para ir para casa.";
        return false;
    }
    if (!hasMedical(treatment)) {
        notice_ = "Material esgotado.";
        return false;
    }
    if (injury.treatmentStages[proc] >= stageCount(treatment)) {
        if (treatment == Treatment::HomeCare) {
            notice_ = "O tratamento em casa deste ferimento já foi concluído.";
            return false;
        }
        injury.resetTreatment(treatment);
    }
    startCare(index, proc);
    return true;
}

bool Clinic::consumeMedical(Treatment treatment)
{
    if (!hasMedical(treatment)) return false;
    switch (treatment) {
    case Treatment::Bandage: --bandages_; return true;
    case Treatment::Tourniquet: --tourniquets_; return true;
    case Treatment::Clean: --antiseptic_; return true;
    default: return false;
    }
}

bool Clinic::key(SDL_Scancode scancode)
{
    ensureSelected();
    switch (scancode) {
    case SDL_SCANCODE_UP: select(selected_ - 1); return true;
    case SDL_SCANCODE_DOWN: select(selected_ + 1); return true;
    case SDL_SCANCODE_E: beginExam(selected_); return true;
    case SDL_SCANCODE_1: beginTreatment(selected_, Treatment::Compression); return true;
    case SDL_SCANCODE_2: beginTreatment(selected_, Treatment::Bandage); return true;
    case SDL_SCANCODE_3: beginTreatment(selected_, Treatment::Tourniquet); return true;
    case SDL_SCANCODE_4: beginTreatment(selected_, Treatment::Clean); return true;
    case SDL_SCANCODE_5: beginTreatment(selected_, Treatment::HomeCare); return true;
    case SDL_SCANCODE_ESCAPE:
        interrupt();
        closeRequest_ = true;
        return true;
    default: return false;
    }
}

// ---------------------------------------------------------------------------
// Tick interno e etapas
// ---------------------------------------------------------------------------

bool Clinic::canStartCare(int index) const
{
    return fieldFocused_ && !busy() && !externalBusy_
        && index >= 0 && index < static_cast<int>(injuries_.size());
}

void Clinic::startCare(int index, int procedure)
{
    restingAtHome_ = false;
    workingInjury_ = selected_ = index;
    procedure_ = procedure;
    startRequest_ = true;
}

bool Clinic::hasMedical(Treatment treatment) const
{
    switch (treatment) {
    case Treatment::Bandage: return bandages_ > 0;
    case Treatment::Tourniquet: return tourniquets_ > 0;
    case Treatment::Clean: return antiseptic_ > 0;
    default: return true;
    }
}

bool Clinic::completeStage(Injury& injury, Treatment treatment, int stage)
{
    const int proc = static_cast<int>(treatment);
    const int count = stageCount(treatment);
    if ((treatment == Treatment::Bandage || treatment == Treatment::Tourniquet || treatment == Treatment::Clean)
        && stage == count - 1) {
        if (!consumeMedical(treatment)) {
            notice_ = "Faltou material para a etapa. As anteriores foram mantidas.";
            return false;
        }
        injury.materialsSpent[proc]++;
    }
    switch (treatment) {
    case Treatment::Compression:
        if ((stage == 0 && injury.bleeding > 1)
            || (stage == 1 && injury.bleeding == 1 && injury.reopenedBleeding <= 1)) {
            injury.bleeding--;
        }
        break;
    case Treatment::Bandage:
        if (stage == 0 && injury.bleeding == 2) injury.bleeding = 1;
        if (stage == 1 && injury.bleeding <= 1) {
            injury.bleeding = 0;
            injury.dressed = true;
            injury.strain = 0.f;
            injury.warned = false;
        }
        break;
    case Treatment::Tourniquet:
        if (stage == 0) break;
        if (injury.region == Region::Ribs) {
            // Compressão circular no tórax não controla a hemorragia e agrava o trauma.
            injury.severity = Severity::Critical;
            injury.bleeding = std::max(2, injury.bleeding);
            injury.reopenedBleeding = std::max(injury.reopenedBleeding, injury.bleeding);
            life_ -= 14.f;
        } else if (!injury.tourniquet) {
            if (injury.bleeding < 2) {
                injury.severity = static_cast<Severity>(std::min(3, static_cast<int>(injury.severity) + 1));
            }
            injury.tourniquet = true;
            injury.tourniquetTime = 0.f;
            injury.bleeding = 0;
        }
        break;
    case Treatment::Clean:
        if (injury.bleeding >= 2) {
            // A lavagem antes da hemostasia desloca o coágulo.
            injury.bleeding = std::min(3, injury.bleeding + 1);
            injury.reopenedBleeding = std::max(injury.reopenedBleeding, injury.bleeding);
            injury.dirty = true;
        } else {
            injury.dirty = false;
            injury.contamination = 0.f;
            if (injury.infection <= .4f) injury.infection = 0.f;
        }
        break;
    case Treatment::HomeCare:
        injury.bleeding = 0;
        injury.tourniquet = false;
        injury.tourniquetTime = 0.f;
        if (stage == 0) break;
        injury.dressed = true;
        injury.dirty = false;
        injury.contamination = injury.infection = injury.strain = 0.f;
        injury.warned = false;
        break;
    }
    return true;
}

void Clinic::contactNotice(const Injury& injury)
{
    const char* sensation = injury.bleeding > 0 ? "sinto o sangue correr" : "está doendo";
    notice_ = std::string(regionName(injury.region)) + ": " + sensation + ".";
}

void Clinic::symptom(const std::string& text)
{
    notice_ = text;
    symptomText_ = text;
    symptomWait_ = kSymptomSeconds;
}

void Clinic::tickCare(float seconds)
{
    if (workingInjury_ < 0 || workingInjury_ >= static_cast<int>(injuries_.size())) return;
    Injury& injury = injuries_[workingInjury_];
    if (procedure_ < 0) {
        injury.examProgress += seconds;
        if (injury.examProgress < kExamSeconds) return;
        injury.diagnose();
        interrupt();
        notice_ = "Exame registrado.";
        return;
    }
    if (!validTreatment(procedure_)) return;
    const Treatment treatment = static_cast<Treatment>(procedure_);
    const int count = stageCount(treatment);
    float remaining = seconds;
    while (remaining > 0.f && injury.treatmentStages[procedure_] < count) {
        const int stage = injury.treatmentStages[procedure_];
        const float duration = stageSeconds(treatment, stage);
        const float step = std::min(remaining,
            std::max(0.f, duration - injury.treatmentProgress[procedure_]));
        injury.treatmentProgress[procedure_] += step;
        remaining -= step;
        if (injury.treatmentProgress[procedure_] < duration) break;
        if (!completeStage(injury, treatment, stage)) {
            interrupt();
            return;
        }
        injury.treatmentStages[procedure_]++;
        injury.treatmentCompleted[procedure_]++;
        injury.treatmentProgress[procedure_] = 0.f;
    }
    if (injury.treatmentStages[procedure_] < count) return;
    interrupt();
    notice_ = "Procedimento concluído.";
}

// ---------------------------------------------------------------------------
// Modificadores derivados e consultas
// ---------------------------------------------------------------------------

Clinic::Impairment Clinic::impairment() const
{
    float arms = 0.f, legs = 0.f, chest = 0.f;
    for (const Injury& injury : injuries_) {
        if (injury.arm()) arms += injury.impairment();
        else if (injury.leg()) legs += injury.impairment();
        else chest += injury.impairment();
    }
    return {std::min(1.35f, arms), std::min(1.35f, legs), std::min(1.35f, chest)};
}

float Clinic::speedDivisor(bool running) const
{
    const Impairment imp = impairment();
    return 1.f + imp.legs * (running ? 1.2f : .55f) + bloodLoss_ * .8f;
}

float Clinic::speedFactor(bool running) const
{
    return 1.f / speedDivisor(running);
}

float Clinic::staminaDelta(float realSeconds, bool effort) const
{
    const Impairment imp = impairment();
    const float cost = .13f * (1.f + imp.chest + bloodLoss_);
    return realSeconds * (effort ? -cost : .09f / (1.f + imp.chest));
}

float Clinic::aimShake(bool aiming) const
{
    return bloodLoss_ * 1.35f
        + (aiming ? impairment().arms * 1.35f + std::max(0.f, .25f - stamina_) : 0.f);
}

Health::State Clinic::state() const
{
    int bleeding = 0;
    for (const auto& injury : injuries_) if (!injury.healed) bleeding = std::max(bleeding, injury.bleeding);
    return {life_, stamina_, bleeding, openWounds()};
}

float Clinic::reloadDivisor() const
{
    return 1.f + impairment().arms;
}

float Clinic::breathVolume(bool breathing, bool busy, bool awayOrPanel) const
{
    if (awayOrPanel) return 0.f;
    if (breathing) return .82f;
    if (busy || stamina_ < .12f || bloodLoss_ > .3f || impairment().chest > .22f) return .39f;
    return 0.f;
}

int Clinic::blurLevel(bool fieldVisible) const
{
    if (!fieldVisible) return 0;
    const float t = std::clamp((bloodLoss_ - .26f) / (.78f - .26f), 0.f, 1.f);
    return toInt(12.0 * t);
}

MarkList Clinic::marks() const
{
    struct Spot { BodyPart part; BodySide side; float along; };
    // Três pontos por região: os ferimentos da mesma região não se cobrem.
    constexpr Spot spots[][3] = {
        {{BodyPart::LeftForearm, BodySide::Left, .35f}, {BodyPart::LeftForearm, BodySide::Left, .7f}, {BodyPart::LeftArm, BodySide::Left, .6f}},
        {{BodyPart::RightForearm, BodySide::Right, .35f}, {BodyPart::RightForearm, BodySide::Right, .7f}, {BodyPart::RightArm, BodySide::Right, .6f}},
        {{BodyPart::LeftLeg, BodySide::Left, .6f}, {BodyPart::LeftShin, BodySide::Left, .4f}, {BodyPart::LeftLeg, BodySide::Left, .3f}},
        {{BodyPart::RightLeg, BodySide::Right, .6f}, {BodyPart::RightShin, BodySide::Right, .4f}, {BodyPart::RightLeg, BodySide::Right, .3f}},
        {{BodyPart::Torso, BodySide::Right, .62f}, {BodyPart::Torso, BodySide::Left, .55f}, {BodyPart::Torso, BodySide::Front, .7f}},
    };
    constexpr BodyPart roots[] = {BodyPart::LeftArm, BodyPart::RightArm, BodyPart::LeftLeg, BodyPart::RightLeg, BodyPart::Torso};
    MarkList out;
    // Todo ferimento aparece antes do sangue e da sujeira de qualquer um: o corpo tem limite de marcas.
    for (int layer = 0; layer < 3; ++layer) for (size_t i = injuries_.size(); i-- > 0;) {
        const Injury& injury = injuries_[i];
        if (injury.healed && !injury.scar) continue;
        const int region = static_cast<int>(injury.region);
        const auto older = std::count_if(injuries_.begin(), injuries_.begin() + static_cast<std::ptrdiff_t>(i),
                                         [&](const Injury& other) { return other.region == injury.region; });
        const Spot& spot = spots[region][older % 3];
        const float size = static_cast<float>(1 + static_cast<int>(injury.severity)) / 4.f;
        if (injury.healed) {
            if (layer == 0) out.add({.kind = MarkKind::Wound, .part = spot.part, .side = spot.side, .along = spot.along,
                                     .radius = .02f + .015f * size, .amount = .3f, .age = 1.f});
            continue;
        }
        const bool bleeds = injury.bleeding > 0;
        const Hurt hurt{.part = spot.part, .side = spot.side, .along = spot.along, .size = size,
                        .amount = (.65f + .35f * size) * (1.f - .6f * injury.recovery),
                        .blood = bleeds ? std::min(1.f, .45f + .18f * static_cast<float>(injury.bleeding)) : .45f,
                        .age = bleeds ? 0.f : layer == 1 ? 1.f : std::min(1.f, .3f + injury.recovery),
                        .dressed = injury.dressed};
        if (layer == 0) out.add(lesion(hurt));
        // Estancado mas ainda sujo: fica o sangue seco até limpar.
        else if (layer == 1 && (bleeds || injury.dirty)) out.add(bleeding(hurt));
        else if (layer == 2) {
            if (injury.tourniquet) out.add({.kind = MarkKind::Dressing, .part = roots[region], .along = .15f, .radius = .02f});
            if (injury.dirty) out.add({.kind = MarkKind::Dirt, .part = spot.part, .side = spot.side, .along = spot.along,
                                       .radius = .1f, .amount = .7f});
        }
    }
    return out;
}

int Clinic::openWounds() const
{
    int count = 0;
    for (const Injury& injury : injuries_) {
        if (!injury.healed) ++count;
    }
    return count;
}

bool Clinic::takeStartRequest()
{
    const bool value = startRequest_;
    startRequest_ = false;
    return value;
}

bool Clinic::takeDefeat()
{
    const bool value = defeatPending_;
    defeatPending_ = false;
    return value;
}

bool Clinic::takeCloseRequest()
{
    const bool value = closeRequest_;
    closeRequest_ = false;
    return value;
}

void Clinic::setStamina(float value)
{
    stamina_ = std::clamp(value, 0.f, 1.f);
}

void Clinic::setRestingAtHome(bool resting)
{
    restingAtHome_ = resting;
}

void Clinic::ensureSelected()
{
    if (injuries_.empty()) {
        selected_ = 0;
        return;
    }
    selected_ = clampInt(selected_, 0, static_cast<int>(injuries_.size()) - 1);
}

// ---------------------------------------------------------------------------
// Textos públicos
// ---------------------------------------------------------------------------

const char* Clinic::regionName(Region region)
{
    return kRegionNames[clampInt(static_cast<int>(region), 0, 4)];
}

const char* Clinic::severityName(Severity severity)
{
    return kSeverityNames[clampInt(static_cast<int>(severity), 0, 3)];
}

const char* Clinic::bleedingName(int bleeding)
{
    return kBleedingNames[clampInt(bleeding, 0, 3)];
}

// ---------------------------------------------------------------------------
// Painel ImGui (P06ClinicPanel de VennInterface.cs)
// ---------------------------------------------------------------------------

void Clinic::draw()
{
    if (!ImGui::GetCurrentContext()) return;
    ensureSelected();

    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const ImVec2 work = viewport->WorkSize;
    const float edge = std::clamp(work.x * .025f, 6.f, 24.f);
    ImGui::SetNextWindowPos({viewport->WorkPos.x + edge, viewport->WorkPos.y + edge});
    ImGui::SetNextWindowSize({std::max(1.f, work.x - 2.f * edge),
                              std::max(1.f, work.y - 2.f * edge)});
    ImGui::PushStyleColor(ImGuiCol_WindowBg, {.082f, .102f, .101f, .98f});
    ImGui::PushStyleColor(ImGuiCol_Text, kInk);
    ImGui::PushStyleColor(ImGuiCol_Button, {.17f, .24f, .24f, 1.f});
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, {.25f, .34f, .33f, 1.f});
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, {.38f, .29f, .20f, 1.f});
    ImGui::PushStyleColor(ImGuiCol_Header, {.32f, .25f, .17f, 1.f});
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, {.25f, .34f, .33f, 1.f});
    constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings
        | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoNavInputs;
    if (!ImGui::Begin("Primeiros socorros###venn_clinic", nullptr, flags)) {
        ImGui::End();
        ImGui::PopStyleColor(7);
        return;
    }

    ImGui::TextColored(kAmber, "EQUIPAMENTO   /   ESTADO FÍSICO");
    ImGui::Spacing();
    const float footer = ImGui::GetTextLineHeightWithSpacing() * 2.f;
    const float contentHeight = std::max(160.f, ImGui::GetContentRegionAvail().y - footer);
    if (ImGui::BeginTable("clinic_columns", 2,
            ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_NoSavedSettings)) {
        ImGui::TableSetupColumn("Ferimentos", ImGuiTableColumnFlags_WidthStretch, .42f);
        ImGui::TableSetupColumn("Procedimentos", ImGuiTableColumnFlags_WidthStretch, .58f);
        ImGui::TableNextRow();

        ImGui::TableNextColumn();
        {
            ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
            ImGui::TextUnformatted("REGIÃO / FERIMENTO");
            ImGui::PopStyleColor();
            const float detailsHeight = ImGui::GetTextLineHeightWithSpacing() * 4.5f;
            const float listHeight = std::max(80.f, contentHeight - detailsHeight);
            if (ImGui::BeginChild("##clinic_injuries", {0.f, listHeight}, ImGuiChildFlags_Borders)) {
                if (injuries_.empty()) {
                    ImGui::TextDisabled("Não sinto ferimentos.");
                } else {
                    for (int i = 0; i < static_cast<int>(injuries_.size()); ++i) {
                        const Injury& injury = injuries_[i];
                        char label[160];
                        std::snprintf(label, sizeof(label), "%d. %s", i + 1,
                                      regionName(injury.region));
                        ImGui::PushID(i);
                        const bool selected = selected_ == i;
                        if (ImGui::Selectable(label, selected, ImGuiSelectableFlags_None,
                                ImVec2(ImGui::GetContentRegionAvail().x, 0.f))) {
                            select(i);
                        }
                        ImGui::PopID();
                    }
                }
            }
            ImGui::EndChild();
            if (!injuries_.empty()) {
                ensureSelected();
                const Injury& selected = injuries_[selected_];
                const char* symptom = selected.healed
                    ? (selected.permanent > 0.f ? "Limitação persistente."
                        : selected.scar ? "Restou uma cicatriz." : "Cicatrizado.")
                    : selected.bleeding > 0 ? "Sangue na ferida."
                    : selected.dressed ? "Curativo colocado." : "Dor no local.";
                ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
                ImGui::TextWrapped("%s", symptom);
                ImGui::PopStyleColor();
                if (selected.examined) {
                    ImGui::TextWrapped("Último exame: %s · %s.",
                                       severityName(selected.diagnosedSeverity),
                                       bleedingName(selected.diagnosedBleeding));
                    if (selected.diagnosedInfection) {
                        ImGui::TextWrapped("Sinais de infecção comum no exame.");
                    }
                } else {
                    ImGui::TextDisabled("Exame pendente.");
                }
                ImGui::TextDisabled("%s", padHint("↑ / ↓  Selecionar", "D-pad  Selecionar"));
            }
        }

        ImGui::TableNextColumn();
        {
            char stock[192];
            std::snprintf(stock, sizeof(stock),
                          "Bandagens ×%d     Antisséptico ×%d     Torniquetes ×%d",
                          bandages_, antiseptic_, tourniquets_);
            ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
            ImGui::TextUnformatted(stock);
            ImGui::PopStyleColor();
            ImGui::Spacing();

            if (ImGui::Button(padHint("E · Examinar (opcional)", "{X} · Examinar (opcional)"))) beginExam(selected_);
            for (int i = 0; i < treatmentCount; ++i) {
                const Treatment treatment = static_cast<Treatment>(i);
                char label[128];
                std::snprintf(label, sizeof(label), "%d · %s", i + 1, care(treatment).name.c_str());
                if (ImGui::Button(label)) beginTreatment(selected_, treatment);
                ImGui::PushStyleColor(ImGuiCol_Text, kInk);
                ImGui::PushTextWrapPos(ImGui::GetCursorPos().x + ImGui::GetContentRegionAvail().x);
                ImGui::TextUnformatted(care(treatment).guide.c_str());
                ImGui::PopTextWrapPos();
                ImGui::PopStyleColor();
                ImGui::Separator();
            }

            if (workingInjury_ >= 0 && workingInjury_ < static_cast<int>(injuries_.size())) {
                const Injury& active = injuries_[workingInjury_];
                const char* label = "Examinando";
                float elapsed = active.examProgress;
                float duration = kExamSeconds;
                if (procedure_ >= 0 && validTreatment(procedure_)) {
                    const Treatment treatment = static_cast<Treatment>(procedure_);
                    const int count = stageCount(treatment);
                    const int stage = clampInt(active.treatmentStages[procedure_], 0, std::max(0, count - 1));
                    label = care(treatment).stages[static_cast<size_t>(stage)].name.c_str();
                    elapsed = active.treatmentProgress[procedure_];
                    duration = std::max(.01f, stageSeconds(treatment, stage));
                }
                ImGui::TextColored(kInk, "%s · %s", label, padHint("Esc para interromper", "{B} para interromper"));
                const float width = std::min(420.f, std::max(80.f, ImGui::GetContentRegionAvail().x));
                const float ratio = std::clamp(elapsed / std::max(.01f, duration), 0.f, 1.f);
                ImGui::ProgressBar(ratio, {width, 6.f}, "");
            } else if (externalBusy_) {
                ImGui::TextWrapped("Libere as mãos antes de começar.");
            } else {
                ImGui::TextWrapped("As etapas concluídas permanecem após interrupção ou salvamento.");
            }
        }
        ImGui::EndTable();
    }
    ImGui::TextDisabled("%s", padHint("Cima/Baixo Selecionar · E Examinar · 1 a 5 Procedimentos · Esc Interromper · F5 Salvar",
                                      "D-pad Selecionar · {X} Examinar · Cursor Procedimentos · {B} Interromper"));
    ImGui::End();
    ImGui::PopStyleColor(7);
}

// ---------------------------------------------------------------------------
// Persistência
// ---------------------------------------------------------------------------

void Clinic::parseInjury(const nlohmann::json& node, Injury& injury) const
{
    injury.region = static_cast<Region>(
        clampInt(readInt(node, {"regiao", "region"}, 0), 0, 4));
    injury.severity = static_cast<Severity>(
        clampInt(readInt(node, {"gravidade", "severity"}, 0), 0, 3));
    injury.bleeding = std::max(0, readInt(node, {"sangramento", "bleeding"}, 0));
    injury.reopenedBleeding = std::max(0, readInt(node, {"reaberto", "reopenedBleeding"}, 0));
    injury.infection = std::max(0.f, readFloat(node, {"infeccao", "infection"}, 0.f));
    injury.contamination = std::max(0.f, readFloat(node, {"contaminacao", "contamination"}, 0.f));
    injury.recovery = std::clamp(readFloat(node, {"recuperacao", "recovery"}, 0.f), 0.f, 1.f);
    injury.strain = std::max(0.f, readFloat(node, {"esforco", "strain"}, 0.f));
    injury.permanent = std::max(0.f, readFloat(node, {"sequela", "permanent"}, 0.f));
    injury.tourniquetTime = std::max(0.f, readFloat(node, {"tempo_torniquete", "tourniquetTime"}, 0.f));
    injury.examProgress = std::max(0.f, readFloat(node, {"progresso_exame", "examProgress"}, 0.f));
    injury.examined = readBool(node, {"examinada", "examined"}, false);
    injury.dirty = readBool(node, {"suja", "dirty"}, false);
    injury.dressed = readBool(node, {"curativo", "dressed"}, false);
    injury.tourniquet = readBool(node, {"torniquete", "tourniquet"}, false);
    injury.healed = readBool(node, {"curada", "healed"}, false);
    injury.scar = readBool(node, {"cicatriz", "scar"}, false);
    injury.warned = readBool(node, {"avisada", "warned"}, false);
    injury.diagnosedSeverity = static_cast<Severity>(
        clampInt(readInt(node, {"gravidade_exame", "diagnosedSeverity"},
                         static_cast<int>(injury.severity)), 0, 3));
    injury.diagnosedBleeding = std::max(0, readInt(node, {"sangramento_exame", "diagnosedBleeding"},
                                                    injury.bleeding));
    injury.diagnosedInfection = readBool(node, {"infeccao_exame", "diagnosedInfection"},
                                         injury.infection > 0.f);
    readIntArray(node, {"etapas_feitas", "treatmentCompleted"}, injury.treatmentCompleted);
    readIntArray(node, {"materiais_gastos", "materialsSpent"}, injury.materialsSpent);
    readIntArray(node, {"etapas", "treatmentStages"}, injury.treatmentStages);
    readFloatArray(node, {"progresso", "treatmentProgress"}, injury.treatmentProgress);
    for (int i = 0; i < treatmentCount; ++i) {
        const int count = stageCount(static_cast<Treatment>(i));
        injury.treatmentCompleted[i] = std::max(0, injury.treatmentCompleted[i]);
        injury.materialsSpent[i] = std::max(0, injury.materialsSpent[i]);
        injury.treatmentStages[i] = clampInt(injury.treatmentStages[i], 0, count);
        injury.treatmentProgress[i] = std::max(0.f, injury.treatmentProgress[i]);
        if (injury.treatmentStages[i] >= count) {
            injury.treatmentProgress[i] = 0.f;
        } else {
            injury.treatmentProgress[i] = std::min(injury.treatmentProgress[i],
                stageSeconds(static_cast<Treatment>(i), injury.treatmentStages[i]));
        }
    }
}

void Clinic::save(nlohmann::json& json) const
{
    if (!json.is_object()) json = nlohmann::json::object();
    json["vida"] = life_;
    json["sangue_perdido"] = bloodLoss_;
    json["soterrado"] = buried_;
    json["em_casa"] = atHome_;
    json["repousando"] = restingAtHome_;
    json["resgate_esgotado"] = rescueExhausted_;
    json["progresso_saida"] = escapeProgress_;
    json["pausa_saida"] = rescuePause_;
    json["bandagens"] = bandages_;
    json["antisseptico"] = antiseptic_;
    json["torniquetes"] = tourniquets_;
    json["ferida_ativa"] = workingInjury_;
    json["procedimento"] = procedure_;
    json["selecionada"] = selected_;
    json["espera_sintoma"] = symptomWait_;
    json["alento"] = stamina_;
    nlohmann::json list = nlohmann::json::array();
    for (const Injury& injury : injuries_) {
        nlohmann::json item;
        fillInjuryJson(item, injury);
        list.push_back(std::move(item));
    }
    json["feridas"] = std::move(list);
}

void Clinic::load(const nlohmann::json& json)
{
    const Clinic defaults(care_);
    float life = defaults.life_;
    float bloodLoss = defaults.bloodLoss_;
    bool buried = defaults.buried_;
    bool atHome = defaults.atHome_;
    bool restingAtHome = defaults.restingAtHome_;
    bool rescueExhausted = defaults.rescueExhausted_;
    float escapeProgress = defaults.escapeProgress_;
    float rescuePause = defaults.rescuePause_;
    int bandages = defaults.bandages_;
    int antiseptic = defaults.antiseptic_;
    int tourniquets = defaults.tourniquets_;
    int workingInjury = -1;
    int procedure = -1;
    int selected = 0;
    float symptomWait = 0.f;
    float stamina = 1.f;
    std::vector<Injury> injuries;

    const nlohmann::json* legacyNode = &json;
    bool parsed = false;
    if (json.is_object()) {
        const nlohmann::json* node = nullptr;
        for (const char* key : {"clinica", "clinic"}) {
            auto it = json.find(key);
            if (it == json.end() || !it->is_object()) continue;
            if (hasInjuryMarker(*it)) node = &*it;
            else legacyNode = &*it;
            break;
        }
        if (!node && legacyNode == &json && hasInjuryMarker(json)) node = &json;
        if (node) {
            life = std::clamp(readFloat(*node, {"vida", "life"}, defaults.life_), 0.f, fullLife);
            bloodLoss = std::clamp(readFloat(*node, {"sangue_perdido", "bloodLoss"}, 0.f), 0.f, 1.f);
            buried = readBool(*node, {"soterrado", "buried"}, false);
            atHome = readBool(*node, {"em_casa", "atHome"}, false);
            restingAtHome = readBool(*node, {"repousando", "restingAtHome"}, false);
            rescueExhausted = readBool(*node, {"resgate_esgotado", "rescueExhausted"}, false);
            escapeProgress = std::clamp(readFloat(*node, {"progresso_saida", "escapeProgress"}, 0.f),
                                        0.f, kSelfRescueSeconds);
            rescuePause = std::clamp(readFloat(*node, {"pausa_saida", "rescuePause"}, 0.f), 0.f, 2.f);
            bandages = std::max(0, readInt(*node, {"bandagens", "bandages"}, defaults.bandages_));
            antiseptic = std::max(0, readInt(*node, {"antisseptico", "antiseptic"}, defaults.antiseptic_));
            tourniquets = std::max(0, readInt(*node, {"torniquetes", "tourniquets"}, defaults.tourniquets_));
            workingInjury = readInt(*node, {"ferida_ativa", "workingInjury"}, -1);
            procedure = readInt(*node, {"procedimento", "procedure"}, -1);
            selected = readInt(*node, {"selecionada", "selected"}, 0);
            symptomWait = std::clamp(readFloat(*node, {"espera_sintoma", "symptomWait"}, 0.f),
                                     0.f, kSymptomSeconds);
            stamina = std::clamp(readFloat(*node, {"alento", "stamina"}, 1.f), 0.f, 1.f);
            for (const char* key : {"feridas", "injuries"}) {
                auto it = node->find(key);
                if (it == node->end() || !it->is_array()) continue;
                for (const auto& item : *it) {
                    if (!item.is_object()) continue;
                    Injury injury;
                    parseInjury(item, injury);
                    injuries.push_back(injury);
                }
                break;
            }
            if (workingInjury < -1) workingInjury = -1;
            if (workingInjury >= static_cast<int>(injuries.size())) workingInjury = -1;
            if (!validTreatment(procedure)) procedure = -1;
            if (workingInjury < 0) procedure = -1;
            selected = injuries.empty() ? 0
                : clampInt(selected, 0, static_cast<int>(injuries.size()) - 1);
            parsed = true;
        }
    }

    if (!parsed) {
        int wounds = 0;
        if (json.is_number_integer()) {
            wounds = clampInt(toInt(json.get<double>()), 0, 99);
        } else if (legacyNode && legacyNode->is_object()) {
            wounds = clampInt(readInt(*legacyNode, {"wounds", "feridas", "ferimentos"}, 0), 0, 99);
        }
        *this = fromLegacy(wounds);
        notice_.clear();
        symptomText_.clear();
        startRequest_ = defeatPending_ = closeRequest_ = false;
        return;
    }

    life_ = life;
    bloodLoss_ = bloodLoss;
    injuries_ = std::move(injuries);
    buried_ = buried;
    atHome_ = atHome;
    restingAtHome_ = restingAtHome;
    rescueExhausted_ = rescueExhausted;
    escapeProgress_ = escapeProgress;
    rescuePause_ = rescuePause;
    bandages_ = bandages;
    antiseptic_ = antiseptic;
    tourniquets_ = tourniquets;
    workingInjury_ = workingInjury;
    procedure_ = procedure;
    selected_ = selected;
    symptomWait_ = symptomWait;
    stamina_ = stamina;
    notice_.clear();
    symptomText_.clear();
    startRequest_ = defeatPending_ = closeRequest_ = false;
    ensureSelected();
}

} // namespace venn
