#include "consequences.hpp"
#include "creature.hpp"

#include <glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace venn {
namespace {
constexpr int kResidents = 4;
constexpr const char* kResidentIds[kResidents] = {"Mara", "Daren", "Lia", "Nilo"};
constexpr const char* kAllowedFurniture[] = {"Sofa", "DoubleBed", "SingleBed", "JuniorBed"};
constexpr const char* kDestroyedNotice = "Esta fonte foi destruída e está ilegível";
constexpr const char* kDistrust = "Eu vi o que você fez. Ainda vou ajudar, mas não me peça para confiar em você.";

bool allowedFurniture(const std::string& id) {
    for (const char* item : kAllowedFurniture) if (id == item) return true;
    return false;
}
bool baneCaused(Cause cause) { return cause == Cause::Shot || cause == Cause::PlayerCollapse; }
bool hasSupport(const ResidentState& r) { return !r.supportId.empty(); }
const char* resultLabel(P06Result result) {
    switch (result) {
    case P06Result::Success: return "SUCESSO";
    case P06Result::Partial: return "SUCESSO PARCIAL";
    case P06Result::Failure: return "FRACASSO";
    default: return "EM CURSO";
    }
}
void addUnique(std::vector<std::string>& list, const std::string& value) {
    if (!value.empty() && std::find(list.begin(), list.end(), value) == list.end()) list.push_back(value);
}
bool contains(const std::vector<std::string>& list, const std::string& value) {
    return std::find(list.begin(), list.end(), value) != list.end();
}
int residentIndexByName(const std::string& id) {
    for (int i = 0; i < kResidents; ++i) if (id == kResidentIds[i]) return i;
    return -1;
}
int idx(int value, int low, int high, int fallback) {
    return value >= low && value <= high ? value : fallback;
}
double number(const nlohmann::json& object, const char* key, double fallback) {
    if (!object.is_object() || !object.contains(key)) return fallback;
    const auto& v = object[key];
    return v.is_number() ? v.get<double>() : fallback;
}
bool boolean(const nlohmann::json& object, const char* key, bool fallback = false) {
    if (!object.is_object() || !object.contains(key)) return fallback;
    const auto& v = object[key];
    return v.is_boolean() ? v.get<bool>() : fallback;
}
std::string text(const nlohmann::json& object, const char* key, const std::string& fallback = {}) {
    if (!object.is_object() || !object.contains(key)) return fallback;
    const auto& v = object[key];
    return v.is_string() ? v.get<std::string>() : fallback;
}
glm::vec3 vector3(const nlohmann::json& object, const char* key, const glm::vec3& fallback = {}) {
    if (!object.is_object() || !object.contains(key)) return fallback;
    const auto& v = object[key];
    if (!v.is_array() || v.size() != 3 || !v[0].is_number() || !v[1].is_number() || !v[2].is_number()) return fallback;
    const float x = v[0].get<float>(), y = v[1].get<float>(), z = v[2].get<float>();
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return fallback;
    return {x, y, z};
}
std::vector<std::string> strings(const nlohmann::json& object, const char* key) {
    std::vector<std::string> out;
    if (!object.is_object() || !object.contains(key) || !object[key].is_array()) return out;
    for (const auto& entry : object[key]) if (entry.is_string()) out.push_back(entry.get<std::string>());
    return out;
}
nlohmann::json vecJson(const glm::vec3& v) { return nlohmann::json::array({v.x, v.y, v.z}); }
} // namespace

void Consequences::setPlayerPose(const glm::vec3& feet, float yaw) { playerFeet_ = feet; playerYaw_ = yaw; }
void Consequences::setGroundSampler(GroundSampler sampler) { groundSampler_ = std::move(sampler); }
void Consequences::setMedicalConsumer(MedicalConsumer consumer) { medicalConsumer_ = std::move(consumer); }
void Consequences::setTruck(bool enabled, bool playerAtSeat, const glm::vec3& seat, const glm::vec3& exit, float yaw) {
    truck_ = {enabled, playerAtSeat, seat, exit, yaw};
}
bool Consequences::validResident(int resident) const { return resident >= 0 && resident < kResidents; }
Physical Consequences::physical(int i) const { return resident(i).physical; }
ResidentState& Consequences::slot(int resident) { return residents_[validResident(resident) ? resident : 0]; }
const ResidentState& Consequences::resident(int i) const { return residents_[validResident(i) ? i : 0]; }
Actor& Consequences::actor(int resident) const {
    static Actor fallback{};
    if (!game_ || resident < 0 || resident >= ActorCount) return fallback;
    return game_->actors[resident];
}
bool Consequences::canDie(Cause cause) const {
    const Difficulty d = game_ ? game_->difficulty : Difficulty::Normal;
    return cause != Cause::Creature || int(d) >= int(Difficulty::Hard);
}

void Consequences::attach(GameState& game) {
    game_ = &game;
    mirror(game);
}

void Consequences::setFurniture(const FurnitureSpot& spot) {
    if (spot.id.empty()) return;
    for (auto& f : furniture_) if (f.id == spot.id) { f = spot; return; }
    furniture_.push_back(spot);
}
void Consequences::clearFurniture() { furniture_.clear(); }
void Consequences::setResidentSleeping(int resident, bool sleeping) {
    if (!validResident(resident)) return;
    ResidentState& r = residents_[resident];
    r.sleeping = sleeping && canWalk(resident);
}
void Consequences::setPayee(int resident) { payee_ = validResident(resident) ? resident : -1; }
void Consequences::setReserveAccess(const ReserveAccess& access) { reserve_ = access; }
void Consequences::setHabitabilityInput(const HabitabilityInput& input) { habitability_ = input; habitabilityInputSet_ = true; }
void Consequences::markHabitabilityDirty() { habitabilityDirty_ = true; }

bool Consequences::hostCritical() const { return link_ == P06Link::Linked && hostAge_ >= kP06Day; }
bool Consequences::hostRecovered() const { return link_ == P06Link::Recovered; }
P06Link Consequences::link() const { return link_; }
P06Result Consequences::result() const { return result_; }
P06PaymentRoute Consequences::paymentRoute() const { return paymentRoute_; }

bool Consequences::canWalk(int i) const {
    if (!validResident(i)) return false;
    const ResidentState& r = residents_[i];
    return !r.buried && i != carried_ && r.supportId.empty() &&
           (r.physical == Physical::Healthy || r.physical == Physical::Injured) &&
           !(i == Daren && hostCritical());
}
bool Consequences::residentSheltered(int i) const {
    return validResident(i) && residents_[i].supportId == kP06TruckSupport;
}
bool Consequences::passengerAvailable() const {
    if (!truck_.enabled || !truck_.playerAtSeat) return false;
    for (const auto& r : residents_) if (r.supportId == kP06TruckSupport) return false;
    return true;
}
bool Consequences::carrying() const { return carried_ >= 0; }
int Consequences::carried() const { return carried_; }
bool Consequences::caseBusy() const { return fieldHeld_; }
bool Consequences::routineInterrupted(int i) const {
    if (!validResident(i)) return false;
    const ResidentState& r = residents_[i];
    return uninhabitable_ || r.evacuating || r.shock > 0.f || r.grieving || r.physical == Physical::Injured ||
           (i == Daren && link_ == P06Link::Recovering);
}
bool Consequences::reserveLost() const {
    if (reserveDestroyed_ || !reserve_.exists || reserve_.destroyed || reserve_.floorMissing) return true;
    if (!(game_ && (game_->damaged || game_->breached))) return false;
    if (!reserve_.payeeFound) return false;
    return !reserve_.reachableFromFront && !reserve_.reachableFromRear;
}
bool Consequences::creatureBuried() const { return burialRemaining_ > 0.f; }
bool Consequences::escaped() const { return escaped_; }
bool Consequences::killed() const { return killed_; }
bool Consequences::uninhabitable() const { return uninhabitable_; }
bool Consequences::baneDeath() const { return baneDeath_; }
bool Consequences::workKnown() const { return workKnown_; }
float Consequences::cleaningRemaining() const { return cleaningRemaining_; }
bool Consequences::consumeCleaningCompleted() { const bool value = cleaningCompleted_; cleaningCompleted_ = false; return value; }
float Consequences::burialRemaining() const { return burialRemaining_; }
const glm::vec3& Consequences::burialAnchor() const { return burialAnchor_; }
float Consequences::fieldProgress() const { return fieldProgress_; }
int Consequences::fieldVictim() const { return fieldVictim_; }
P06FieldAction Consequences::fieldAction() const { return fieldAction_; }
float Consequences::hostAge() const { return hostAge_; }
float Consequences::hostRemaining() const { return hostRemaining_; }
float Consequences::defeatElapsed() const { return defeatElapsed_; }
int Consequences::paidPercent() const { return paidPercent_; }
int Consequences::paidAmount() const { return kP06AgreedPayment * paidPercent_ / 100; }
const std::vector<std::string>& Consequences::destroyedSources() const { return destroyedSources_; }
const std::vector<std::string>& Consequences::evidence() const { return evidence_; }
const std::vector<std::string>& Consequences::notes() const { return notes_; }
bool Consequences::isSourceDestroyed(const std::string& sourceId) const { return contains(destroyedSources_, sourceId); }
const std::string& Consequences::notice() const { return notice_; }
void Consequences::clearNotice() { notice_.clear(); }

const char* Consequences::sourceKind(const std::string& sourceId) {
    if (sourceId == "Comunicado de interdição") return "documento trabalhista";
    if (sourceId == "Bilhete de Mara") return "objeto pessoal";
    if (sourceId == "Caderno de Lia") return "fotografia entre as páginas";
    return nullptr;
}
void Consequences::recordWork(const std::string& source) {
    workKnown_ = true;
    addUnique(evidence_, kP06WorkEvidence);
    addUnique(evidence_, "Endereço confirmado · " + source + " · Rua do Curtume, 118");
}
bool Consequences::readSource(const std::string& sourceId, const std::string& displayName, bool destroyed) {
    const char* kind = sourceKind(sourceId);
    if (!kind) return false;
    if (destroyed || isSourceDestroyed(sourceId)) { notice_ = kDestroyedNotice; return false; }
    recordWork((displayName.empty() ? sourceId : displayName) + " · " + kind);
    return true;
}
void Consequences::markSiteImpact() {
    habitabilityDirty_ = true;
    cleaningRemaining_ = kP06Day;
}
void Consequences::applyDamageSource(const std::string& sourceId, int breach) {
    if (sourceKind(sourceId) && !isSourceDestroyed(sourceId)) destroyedSources_.push_back(sourceId);
    if (sourceId == kP06ReserveSite && breach >= 4) reserveDestroyed_ = true;
    markSiteImpact();
}
void Consequences::collapseArea(const std::vector<std::string>& sourceIds, const std::vector<int>& inside, Cause cause) {
    markSiteImpact();
    for (const auto& id : sourceIds) {
        if (sourceKind(id) && !isSourceDestroyed(id)) destroyedSources_.push_back(id);
        if (id == kP06ReserveSite) reserveDestroyed_ = true;
    }
    for (int victim : inside) if (validResident(victim)) trauma(victim, cause);
    if (game_) mirror(*game_);
}

const FurnitureSpot* Consequences::findFurniture(const std::string& id) const {
    for (const auto& f : furniture_) if (f.id == id) return &f;
    return nullptr;
}
bool Consequences::usableFurniture(const std::string& id) const {
    const FurnitureSpot* f = findFurniture(id);
    return f && f->usable;
}
bool Consequences::supportOccupied(const std::string& supportId) const {
    if (supportId.empty()) return false;
    for (const auto& r : residents_) if (r.supportId == supportId) return true;
    for (const auto& f : furniture_) if (f.id == supportId && f.sleeping) return true;
    return false;
}
glm::vec3 Consequences::groundAt(const glm::vec3& desired, const glm::vec3& fallback) const {
    if (groundSampler_) {
        const auto sampled = groundSampler_(desired);
        if (sampled) return *sampled;
    }
    return fallback;
}
void Consequences::placeResident(int i, const glm::vec3& feet, float yaw) {
    if (!validResident(i)) return;
    if (game_) {
        game_->actors[i].feet = feet;
        game_->actors[i].yaw = yaw;
    }
}
void Consequences::placeSupported(int i) {
    if (!validResident(i)) return;
    ResidentState& r = residents_[i];
    if (r.buried) return;
    if (i == carried_) {
        const float cy = std::cos(playerYaw_), sy = std::sin(playerYaw_);
        const glm::vec3 forward{sy, 0.f, cy};
        const glm::vec3 right{cy, 0.f, -sy};
        placeResident(i, playerFeet_ + right * .04f + glm::vec3(0.f, 1.39f, 0.f) + forward * .02f, playerYaw_ + 1.5707963f);
        return;
    }
    if (r.supportId == kP06TruckSupport && truck_.enabled) {
        placeResident(i, truck_.seat, truck_.yaw);
        return;
    }
    if (r.supportId.empty()) return;
    if (r.supportId == kP06TruckSupport) {
        r.supportId.clear();
        placeResident(i, groundAt(actor(i).feet, actor(i).feet), actor(i).yaw);
        return;
    }
    const FurnitureSpot* spot = findFurniture(r.supportId);
    if (spot && spot->usable && allowedFurniture(r.supportId)) {
        placeResident(i, spot->seat, spot->yaw + (r.supportId == "Sofa" ? 1.5707963f : 0.f));
    } else {
        r.supportId.clear();
        placeResident(i, groundAt(actor(i).feet, actor(i).feet), actor(i).yaw);
    }
}
void Consequences::placeSupportedActors() { for (int i = 0; i < kResidents; ++i) placeSupported(i); }

void Consequences::dismountSupport(int i) { if (validResident(i)) residents_[i].supportId.clear(); }

bool Consequences::inspectBody(int victim) {
    if (!validResident(victim) || residents_[victim].physical != Physical::Dead) return false;
    notice_ = "Sem sinais de vida";
    return true;
}

bool Consequences::canWitness(int i) const {
    if (!validResident(i)) return false;
    const ResidentState& r = residents_[i];
    return r.physical != Physical::Dead && !r.buried && !r.sleeping && i != carried_ &&
           !(r.physical == Physical::Critical && r.remaining <= 0.f && canDie(r.cause));
}
bool Consequences::sightClear(const glm::vec3& from, const glm::vec3& to) const {
    if (room_ && view_) return visible(*room_, *view_, from, to);
    return true;
}
bool Consequences::seesBody(int observer, int victim, bool instant) const {
    if (!game_ || !validResident(observer) || !validResident(victim)) return false;
    const ResidentState& rv = residents_[victim];
    if (rv.buried && !instant) return false;
    const glm::vec3 origin = game_->actors[observer].feet + glm::vec3(0.f, 1.3f, 0.f);
    const glm::vec3 point = game_->actors[victim].feet + glm::vec3(0.f, instant ? .54f : .22f, 0.f);
    const glm::vec3 line = point - origin;
    const float distance = glm::length(line);
    if (distance > 7.f || distance < .02f) return false;
    if (distance > 1.3f) {
        const float yaw = game_->actors[observer].yaw;
        const glm::vec3 forward{std::sin(yaw), 0.f, std::cos(yaw)};
        if (glm::dot(forward, line) < .16f * distance) return false;
    }
    return sightClear(origin, point);
}
void Consequences::learnDeath(int observer, int victim, bool witnessed, bool sawBane) {
    if (!validResident(observer) || !validResident(victim) || observer == victim) return;
    ResidentState& o = residents_[observer];
    ResidentState& v = residents_[victim];
    if (contains(o.knownBodies, v.id)) return;
    o.knownBodies.push_back(v.id);
    o.grieving = true;
    o.shock = kP06ShockTime;
    if (witnessed) {
        v.witnessedBy.push_back(o.id);
        if (sawBane) o.distrust = true;
    }
    o.sleeping = false;
}
void Consequences::discoverBodies() {
    for (int victim = 0; victim < kResidents; ++victim) {
        const ResidentState& dead = residents_[victim];
        if (dead.physical != Physical::Dead) continue;
        for (int observer = 0; observer < kResidents; ++observer) {
            if (observer == victim || !canWitness(observer)) continue;
            if (contains(residents_[observer].knownBodies, dead.id)) continue;
            if (seesBody(observer, victim, false)) learnDeath(observer, victim, false, false);
        }
    }
}
void Consequences::trauma(int victim, Cause cause) {
    if (!game_ || !validResident(victim)) return;
    ResidentState& r = residents_[victim];
    if (r.physical == Physical::Dead) return;
    const bool shot = cause == Cause::Shot;
    const bool collapse = cause == Cause::PlayerCollapse || cause == Cause::Accident;
    if (r.buried && !collapse) return;
    if (collapse && fieldVictim_ == victim) interrupt();
    const bool wasCritical = r.physical == Physical::Critical;
    bool keepCause = wasCritical && canDie(r.cause) && (!baneCaused(cause) || baneCaused(r.cause));
    if (r.buried && (keepCause || !canDie(cause))) return;
    if (!r.blood) {
        r.blood = true;
        r.bloodCause = cause;
        r.bloodYaw = actor(victim).yaw;
        r.bloodPosition = groundAt(actor(victim).feet, actor(victim).feet);
    }
    cleaningRemaining_ = kP06Day;
    if (!collapse && ((shot && (r.physical == Physical::Critical || r.physical == Physical::Stabilized)) ||
                      (cause == Cause::Creature && r.physical == Physical::Critical && canDie(cause)))) {
        die(victim, cause, false, 0.f);
        return;
    }
    if (!collapse && r.physical == Physical::Critical) return;
    if (r.physical == Physical::Healthy && !collapse) {
        r.physical = Physical::Injured;
        r.remaining = 3.f * kP06Day;
        r.treatmentStage = 0;
    } else {
        if (!wasCritical || (r.remaining <= 0.f && !canDie(r.cause) && canDie(cause))) r.remaining = kP06CriticalTime;
        r.physical = Physical::Critical;
        r.treatmentStage = 0;
        if (keepCause) cause = r.cause;
        else {
            r.witnessedCriticalImpact.clear();
            if (baneCaused(cause)) {
                for (int observer = 0; observer < kResidents; ++observer) {
                    if (observer == victim || !canWitness(observer)) continue;
                    if (seesBody(observer, victim, true)) r.witnessedCriticalImpact.push_back(residents_[observer].id);
                }
            }
        }
    }
    r.cause = cause;
    if (collapse) {
        r.dust = 1.f;
        r.buried = true;
        r.supportId.clear();
        if (carried_ == victim) carried_ = -1;
    }
    r.sleeping = false;
    habitabilityDirty_ = true;
}
void Consequences::die(int victim, Cause cause, bool expired, float elapsedBehind) {
    if (!validResident(victim)) return;
    ResidentState& r = residents_[victim];
    if (r.physical == Physical::Dead) return;
    r.physical = Physical::Dead;
    r.deathCause = cause;
    r.deathAt = clock() - std::max(0.f, elapsedBehind);
    r.remaining = 0.f; // O curativo fica no corpo.
    if (baneCaused(cause)) baneDeath_ = true;
    if (carried_ == victim) setDownCarried(true, "");
    if (fieldVictim_ == victim) interrupt();
    r.sleeping = false;
    r.evacuating = false;
    habitabilityDirty_ = true;
    for (int observer = 0; observer < kResidents; ++observer) {
        if (observer == victim || !canWitness(observer)) continue;
        if ((!expired || !r.buried) && seesBody(observer, victim, true)) {
            const bool sawBane = baneCaused(cause) &&
                (!expired || contains(r.witnessedCriticalImpact, residents_[observer].id));
            learnDeath(observer, victim, true, sawBane);
        }
    }
    if (victim == Daren && link_ == P06Link::Linked) {
        link_ = P06Link::HostLost;
        if (!creatureBuried()) linkedCreatureDeath();
    }
    evaluateOutcomeInternal(false);
}
float Consequences::clock() const { return game_ ? 20.5f * 3600.f + game_->elapsed * 12.f : 0.f; }
void Consequences::dusted(int i, float amount) {
    if (validResident(i)) residents_[i].dust = std::max(residents_[i].dust, amount);
}
MarkList Consequences::marks(int i) const {
    const ResidentState& r = resident(i);
    // O ferimento principal e o segundo, que só aparece nos casos graves.
    const auto place = [](Cause cause, bool second) -> Hurt {
        switch (cause) {
        case Cause::Creature:
            if (second) return {.part = BodyPart::Torso, .along = .72f};
            return {.part = BodyPart::RightForearm, .side = BodySide::Right, .along = .55f};
        case Cause::Shot:
            if (second) return {.part = BodyPart::LeftArm, .along = .5f};
            return {.part = BodyPart::Torso, .along = .55f};
        default:
            if (second) return {.part = BodyPart::LeftLeg, .along = .4f};
            return {.part = BodyPart::Head, .along = .74f};
        }
    };
    MarkList out;
    const bool dead = r.physical == Physical::Dead;
    // Quem morre da própria ferida crítica não ganha outra.
    if (dead && r.deathCause != Cause::None && r.deathCause != r.cause) {
        Hurt fresh = place(r.deathCause, false);
        fresh.size = .9f;
        fresh.age = std::clamp((clock() - r.deathAt) / 3600.f, 0.f, 1.f);
        out.add(lesion(fresh));
        out.add(bleeding(fresh));
    }
    if (r.physical != Physical::Healthy && (!dead || r.cause != Cause::None)) {
        const bool light = r.physical == Physical::Injured, dressed = r.treatmentStage > 0;
        // Cicatriza no último dia.
        const float left = light ? std::clamp(r.remaining / kP06Day, 0.f, 1.f) : 1.f;
        const float age = light ? std::clamp((3.f * kP06Day - r.remaining) / 7200.f, 0.f, 1.f)
                        : r.physical == Physical::Critical ? std::clamp(1.f - r.remaining / kP06CriticalTime, 0.f, 1.f) : 1.f;
        for (const bool second : {false, true}) {
            if (second && light) break;
            Hurt hurt = place(r.cause, second);
            hurt.size = light ? .5f : .9f;
            hurt.amount = left;
            hurt.blood = left * (r.treatmentStage > 1 ? .5f : 1.f);
            hurt.age = dressed ? 1.f : age;
            hurt.dressed = dressed;
            out.add(lesion(hurt));
            out.add(bleeding(hurt));
        }
    }
    if (r.dust > 0.f) {
        const auto cover = [&](BodyPart part, BodySide side, float along, float radius) {
            out.add({.kind = MarkKind::Dirt, .part = part, .side = side, .along = along, .radius = radius, .amount = r.dust});
        };
        cover(BodyPart::Head, BodySide::Front, .55f, .12f);
        cover(BodyPart::Torso, BodySide::Front, .65f, .26f);
        cover(BodyPart::Torso, BodySide::Back, .6f, .26f);
        cover(BodyPart::LeftLeg, BodySide::Front, .5f, .14f);
    }
    return out;
}
void Consequences::hit(const Hit& impact, GameState& game) {
    game_ = &game;
    if (!validResident(impact.victim)) return;
    trauma(impact.victim, impact.cause);
    mirror(game);
}

void Consequences::tickResidents(float gameSeconds) {
    float left = std::max(0.f, gameSeconds);
    while (left > 0.f) {
        float step = left;
        for (const auto& r : residents_) {
            if (r.physical == Physical::Critical && canDie(r.cause)) step = std::min(step, std::max(0.f, r.remaining));
        }
        advanceResidentConditions(step);
        left -= step;
        bool died = false;
        for (int i = 0; i < kResidents; ++i) {
            if (residents_[i].physical == Physical::Critical && residents_[i].remaining <= 0.f && canDie(residents_[i].cause)) {
                die(i, residents_[i].cause, true, left);
                died = true;
            }
        }
        if (step <= 0.f && !died) break;
    }
}
void Consequences::advanceResidentConditions(float seconds) {
    const float gameSeconds = std::max(0.f, seconds);
    for (int i = 0; i < kResidents; ++i) {
        ResidentState& r = residents_[i];
        r.shock = std::max(0.f, r.shock - gameSeconds);
        if (!r.buried && r.physical != Physical::Dead) r.dust = std::max(0.f, r.dust - gameSeconds / kP06DustTime);
        if (r.physical == Physical::Healthy || r.physical == Physical::Dead) continue;
        r.remaining -= gameSeconds;
        if (r.remaining > 0.f) continue;
        if (r.physical == Physical::Critical) { r.remaining = 0.f; continue; }
        if (r.physical == Physical::Stabilized) {
            r.physical = Physical::Injured;
            r.remaining += 3.f * kP06Day;
        }
        if (r.remaining <= 0.f) { r.remaining = 0.f; r.physical = Physical::Healthy; }
        if (!r.supportId.empty()) {
            if (r.supportId == kP06TruckSupport && truck_.enabled) {
                const float yaw = actor(i).yaw;
                placeResident(i, groundAt(truck_.exit, truck_.exit), yaw);
            } else if (r.supportId != kP06TruckSupport) {
                const float yaw = actor(i).yaw;
                const glm::vec3 right{std::cos(yaw), 0.f, -std::sin(yaw)};
                placeResident(i, groundAt(actor(i).feet + right * .65f, actor(i).feet), yaw);
            }
            r.supportId.clear();
        }
        if (!canWalk(i)) r.sleeping = false;
        habitabilityDirty_ = true;
    }
}
void Consequences::tickHostCondition(float seconds) {
    const float gameSeconds = std::max(0.f, seconds);
    if (link_ == P06Link::Linked) {
        const bool wasCritical = hostCritical();
        hostAge_ = std::min(kP06Day, hostAge_ + gameSeconds);
        if (!wasCritical && hostCritical()) residents_[Daren].sleeping = false;
    } else if (link_ == P06Link::Recovering) {
        hostRemaining_ = std::max(0.f, hostRemaining_ - gameSeconds);
        if (hostRemaining_ <= 0.f) link_ = P06Link::Recovered;
    }
}
void Consequences::releaseHost() {
    if (link_ != P06Link::Linked) return;
    link_ = P06Link::Recovering;
    hostRemaining_ = kP06Day;
    residents_[Daren].sleeping = false;
}
void Consequences::tickBurial(float real) {
    if (burialRemaining_ <= 0.f) return;
    burialRemaining_ = std::max(0.f, burialRemaining_ - std::max(0.f, real));
    if (burialRemaining_ > 0.f) return;
    if (game_) {
        game_->actors[Parasite].feet = burialAnchor_;
        game_->actors[Parasite].speed = 0.f;
        game_->actors[Parasite].visible = true;
    }
    if (link_ == P06Link::HostLost) linkedCreatureDeath();
    else burialEmerged_ = true;
}
void Consequences::tickCleaning(float seconds) {
    if (uninhabitable_ || cleaningRemaining_ <= 0.f) return;
    bool present = false;
    for (int i = 0; i < kResidents; ++i) {
        const ResidentState& r = residents_[i];
        if (!canWalk(i) || r.evacuating || r.shock > 0.f) continue;
        if (habitabilityInputSet_ && habitability_.residents[i].outside) continue;
        present = true;
        break;
    }
    if (!present) return;
    cleaningRemaining_ = std::max(0.f, cleaningRemaining_ - std::max(0.f, seconds));
    if (cleaningRemaining_ > 0.f) return;
    for (auto& r : residents_) r.blood = false;
    cleaningCompleted_ = true;
}

float Consequences::hold(int victim, P06FieldAction action, float dt) {
    if (fieldAction_ != action || fieldVictim_ != victim) {
        interrupt();
        fieldAction_ = action;
        fieldVictim_ = victim;
    }
    fieldHeld_ = true;
    fieldProgress_ += std::max(0.f, dt);
    return fieldProgress_;
}
void Consequences::interrupt() {
    fieldHeld_ = false;
    fieldAction_ = P06FieldAction::None;
    fieldVictim_ = -1;
    fieldProgress_ = 0.f;
}
bool Consequences::beginRescue(int victim, bool held, float dt) {
    if (!validResident(victim) || carried_ >= 0) return false;
    if (residents_[victim].physical == Physical::Dead) {
        if (fieldVictim_ == victim) interrupt();
        return false;
    }
    if (!held) {
        if (fieldVictim_ == victim) interrupt();
        return false;
    }
    if (residents_[victim].buried) return rescueStep(victim, dt);
    if (residents_[victim].physical == Physical::Critical) return treatStep(victim, dt);
    if (fieldVictim_ == victim) interrupt();
    return false;
}
bool Consequences::rescueStep(int victim, float dt) {
    ResidentState& r = residents_[victim];
    if (!r.buried || r.physical == Physical::Dead || carried_ >= 0) return false;
    if (hold(victim, P06FieldAction::Rescue, dt) < kP06RescueTime) return true;
    r.buried = false;
    if (!canWalk(victim)) r.sleeping = false;
    const glm::vec3 forward{std::sin(playerYaw_), 0.f, std::cos(playerYaw_)};
    const glm::vec3 ground = groundAt(playerFeet_ + forward * .5f, playerFeet_);
    placeResident(victim, ground, playerYaw_);
    interrupt();
    notice_ = "Vítima retirada · ainda precisa de socorro";
    if (game_) mirror(*game_);
    return true;
}
bool Consequences::treatStep(int victim, float dt) {
    ResidentState& r = residents_[victim];
    if (r.buried || r.physical != Physical::Critical || carried_ >= 0) return false;
    if (hold(victim, P06FieldAction::Treat, dt) < kP06TreatStageTime) return true;
    const P06Treatment procedure = r.treatmentStage == 0 ? P06Treatment::Bandage : P06Treatment::Clean;
    if (!medicalConsumer_ || !medicalConsumer_(procedure)) {
        notice_ = r.treatmentStage == 0 ? "Falta uma bandagem" : "Falta antisséptico";
        interrupt();
        return true;
    }
    fieldProgress_ = 0.f;
    if (++r.treatmentStage < 2) {
        notice_ = "Compressão concluída · mantenha para limpar e estabilizar";
        return true;
    }
    r.dust = 0.f; // A limpeza do socorro tira o pó.
    r.physical = Physical::Stabilized;
    r.remaining = 4.f * kP06Day;
    if (!canWalk(victim)) r.sleeping = false;
    interrupt();
    notice_ = "Vítima estabilizada";
    habitabilityDirty_ = true;
    if (game_) mirror(*game_);
    return true;
}

bool Consequences::carry(int victim) {
    if (!validResident(victim) || carried_ >= 0) return false;
    ResidentState& r = residents_[victim];
    if (r.buried) return false;
    if (r.physical == Physical::Dead && r.supportId != kP06TruckSupport) return false;
    if (r.physical == Physical::Healthy && r.supportId.empty() && !(victim == Daren && hostCritical())) return false;
    interrupt();
    r.supportId.clear();
    carried_ = victim;
    r.sleeping = false;
    placeSupported(victim);
    if (game_) mirror(*game_);
    return true;
}
bool Consequences::setDownCarried(bool force, const std::string& targetId) {
    if (carried_ < 0) return false;
    const int victim = carried_;
    carried_ = -1;
    ResidentState& r = residents_[victim];
    if (!force && r.physical != Physical::Dead && passengerAvailable()) {
        r.supportId = kP06TruckSupport;
    } else if (!force && allowedFurniture(targetId) && usableFurniture(targetId) && !supportOccupied(targetId)) {
        r.supportId = targetId;
    } else {
        r.supportId.clear();
        const glm::vec3 forward{std::sin(playerYaw_), 0.f, std::cos(playerYaw_)};
        const glm::vec3 right{forward.z, 0.f, -forward.x}, knee{0.f, .35f, 0.f};
        // À frente; com obstáculo, ao lado ou atrás. Sem espaço nenhum, aos pés do jogador.
        glm::vec3 spot = playerFeet_;
        for (const glm::vec3& side : {forward, right, -right, -forward}) {
            const glm::vec3 candidate = playerFeet_ + side * .72f;
            if (!sightClear(playerFeet_ + knee, candidate + knee)) continue;
            spot = candidate;
            break;
        }
        placeResident(victim, groundAt(spot, playerFeet_), playerYaw_);
    }
    placeSupported(victim);
    return true;
}
bool Consequences::setDown(const std::string& targetId) {
    const bool done = setDownCarried(false, targetId);
    if (done && game_) mirror(*game_);
    return done;
}
bool Consequences::setDownOnGround() {
    const bool done = setDownCarried(true, "");
    if (done && game_) mirror(*game_);
    return done;
}
bool Consequences::canCollectPayment() const {
    return paidPercent_ == 0 && paymentRoute_ == P06PaymentRoute::Reserve;
}
bool Consequences::collectPayment() {
    if (paidPercent_ != 0 || paymentRoute_ != P06PaymentRoute::Reserve) return false;
    evaluateOutcomeInternal(false);
    if (paymentRoute_ == P06PaymentRoute::Bank) { if (game_) mirror(*game_); return paidPercent_ > 0; }
    if (!deliverPayment(P06PaymentRoute::Reserve)) return false;
    notice_ = "Valor reservado recolhido · R$ " + std::to_string(paidAmount());
    if (game_) mirror(*game_);
    return true;
}

bool Consequences::canAskWork(int speaker) const {
    if (!validResident(speaker)) return false;
    if (result_ == P06Result::Open || residents_[speaker].physical == Physical::Dead) return false;
    if (speaker == Daren) return hostRecovered();
    return residents_[Daren].physical == Physical::Dead && residents_[speaker].shock <= 0.f;
}
TalkResult Consequences::talk(int speaker) {
    TalkResult out;
    if (!validResident(speaker) || residents_[speaker].physical == Physical::Dead) return out;
    ResidentState& r = residents_[speaker];
    if (r.shock > 0.f) { out.text = "Agora não. Eu preciso ficar aqui."; return out; }
    if (speaker == Daren && link_ == P06Link::Linked) {
        out.text = hostCritical() ? "Daren não consegue responder." : "";
        return out;
    }
    if (speaker == Daren && link_ == P06Link::Recovering) {
        out.text = "Consigo falar, mas preciso descansar antes de lembrar os detalhes.";
        return out;
    }
    if (speaker == payee_ && deliverPayment(P06PaymentRoute::Mara)) {
        out.text = "O combinado. Aqui estão R$ " + std::to_string(paidAmount()) + ".";
        out.deliveredPayment = true;
        if (game_) mirror(*game_);
        return out;
    }
    if (canAskWork(speaker)) {
        const std::string source = kResidentIds[speaker];
        const std::string evidence = "Endereço confirmado · " + source + " · Rua do Curtume, 118";
        const bool already = contains(evidence_, evidence);
        if (!already || !r.distrust) {
            recordWork(source);
            out.recordedWork = true;
            if (speaker == Daren && killed_) out.needsDarenReply = true;
            const std::string clue = speaker == Daren
                ? "A obra fica na Rua do Curtume, 118. Foi lá que tudo começou."
                : "A obra em que Daren trabalhava fica na Rua do Curtume, 118.";
            out.text = r.distrust ? std::string(kDistrust) + "\n" + clue : clue;
            if (game_) mirror(*game_);
            return out;
        }
    }
    if (r.distrust) { out.text = kDistrust; return out; }
    if (speaker == payee_ && paymentRoute_ == P06PaymentRoute::Mara) {
        out.text = "O valor combinado já foi entregue.";
        return out;
    }
    if (r.physical == Physical::Injured)
        out.text = "Eu consigo andar, mas preciso de ajuda para chegar a um lugar seguro.";
    return out;
}
std::string Consequences::casePrompt(int victim, bool hasBandage, bool hasAntiseptic, bool atReserve) const {
    if (carried_ >= 0) {
        const bool canShelter = passengerAvailable() && validResident(carried_) &&
            residents_[carried_].physical != Physical::Dead;
        return std::string(canShelter ? "Shift+G · Acomodar na F-1000" : "Shift+G · Acomodar em cama ou sofá") +
            " · G · Pôr no chão · Tempo ×1";
    }
    if (validResident(victim) && victim != carried_) {
        const ResidentState& r = residents_[victim];
        if (residentSheltered(victim)) return "E · Retirar ocupante da F-1000";
        if (r.physical == Physical::Dead) return "E · Examinar corpo";
        if (r.buried) return "Segurar E · Retirar dos escombros (" +
            std::to_string(int(std::floor(fieldProgress_))) + "/30 s)";
        if (r.physical == Physical::Critical) {
            const bool missing = (r.treatmentStage == 0 && !hasBandage) ||
                                 (r.treatmentStage == 1 && !hasAntiseptic);
            return missing ? "Material de socorro em falta · Shift+E · Carregar"
                           : "Segurar E · Socorrer · Shift+E · Carregar";
        }
        if (victim == Daren && hostCritical()) return "Shift+E · Carregar";
        if (hasSupport(r) || r.physical == Physical::Injured || r.physical == Physical::Stabilized)
            return "E · Falar · Shift+E · Carregar";
    }
    if (atReserve) return "E · Retirar o valor reservado";
    return {};
}
std::string Consequences::reportStatus() const {
    std::string label = result_ == P06Result::Open && creatureBuried() ? "SOTERRADO SEM CONFIRMAÇÃO" : resultLabel(result_);
    if (paidPercent_ > 0) {
        return label + " · PAGO R$ " + std::to_string(paidAmount()) + " (" + std::to_string(paidPercent_) + "%)";
    }
    switch (paymentRoute_) {
    case P06PaymentRoute::Invalid: return label + " · SEM PAGAMENTO";
    case P06PaymentRoute::Mara: return label + " · RECEBER DE MARA";
    case P06PaymentRoute::Reserve: return label + " · RECOLHER A RESERVA";
    default: return label;
    }
}

bool Consequences::damagedHouseHabitable() const {
    if (!habitability_.diningTableUsable) return false;
    for (int i = 0; i < kResidents; ++i) {
        const ResidentState& r = residents_[i];
        if (r.physical == Physical::Dead || r.buried) continue;
        const ResidentAccess& a = habitability_.residents[i];
        const bool rest = a.rest || (habitability_.sofaUsable && a.living);
        if (!a.escape || !a.hygiene || !a.food || !rest) return false;
    }
    return true;
}
void Consequences::evaluateHabitability() {
    examinedHabitability_ = true;
    habitabilityDirty_ = false;
    const bool damaged = game_ && (game_->damaged || game_->breached);
    const bool habitable = !damaged || damagedHouseHabitable();
    const bool wasUninhabitable = uninhabitable_;
    uninhabitable_ = !habitable;
    if (habitable) {
        if (!wasUninhabitable) return;
        for (int i = 0; i < kResidents; ++i) residents_[i].evacuating = false;
        return;
    }
    for (int i = 0; i < kResidents; ++i) {
        if (!canWalk(i) || (habitabilityInputSet_ && habitability_.residents[i].outside)) continue;
        residents_[i].evacuating = true;
        residents_[i].sleeping = false;
    }
}

bool Consequences::deliverPayment(P06PaymentRoute route) {
    const bool validRoute = route == P06PaymentRoute::Mara || route == P06PaymentRoute::Reserve || route == P06PaymentRoute::Bank;
    if (!validRoute || paidPercent_ != 0 || paymentRoute_ != route || baneDeath_ ||
        (result_ != P06Result::Success && result_ != P06Result::Partial)) return false;
    const bool damaged = game_ && game_->damaged;
    paidPercent_ = damaged ? kP06DiscountPercent : 100;
    const std::string note = "Contrato Venn · R$ " + std::to_string(paidAmount()) + " (" +
        std::to_string(paidPercent_) + "%)" + (route == P06PaymentRoute::Bank ? " · crédito em conta" : " · recebido");
    addUnique(notes_, note);
    return true;
}
void Consequences::evaluateOutcomeInternal(bool restoring) {
    const bool hostDead = residents_[Daren].physical == Physical::Dead;
    if (!restoring && hostDead && link_ == P06Link::HostLost && !killed_ && !escaped_) {
        linkedCreatureDeath();
        return;
    }
    int living = 0;
    for (const auto& r : residents_) {
        if (r.physical != Physical::Dead) ++living;
        else if (baneCaused(r.deathCause)) baneDeath_ = true;
    }
    result_ = (escaped_ || hostDead) ? P06Result::Failure
            : !killed_ ? P06Result::Open
            : living == kResidents ? P06Result::Success
            : living > 1 ? P06Result::Partial
            : P06Result::Failure;
    if (paidPercent_ > 0) return;
    if (result_ == P06Result::Failure || baneDeath_) { paymentRoute_ = P06PaymentRoute::Invalid; return; }
    if (result_ == P06Result::Open) { paymentRoute_ = P06PaymentRoute::None; return; }
    if (payee_ >= 0 && payee_ < kResidents && residents_[payee_].physical != Physical::Dead) {
        paymentRoute_ = P06PaymentRoute::Mara;
        return;
    }
    paymentRoute_ = reserveLost() ? P06PaymentRoute::Bank : P06PaymentRoute::Reserve;
    if (!restoring && !tickingResidents_ && paymentRoute_ == P06PaymentRoute::Bank && deliverPayment(P06PaymentRoute::Bank)) {
        notice_ = "Contrato depositado · R$ " + std::to_string(paidAmount());
    }
}
Outcome Consequences::evaluateOutcome(bool restoring) {
    evaluateOutcomeInternal(restoring);
    if (game_) mirror(*game_);
    Outcome out;
    out.result = result_;
    out.route = paymentRoute_;
    out.paidPercent = paidPercent_;
    out.agreedPayment = kP06AgreedPayment;
    out.paid = paidPercent_ > 0 ? paidAmount() : 0;
    const bool payable = (result_ == P06Result::Success || result_ == P06Result::Partial) && !baneDeath_;
    out.due = payable ? kP06AgreedPayment * ((game_ && game_->damaged) ? kP06DiscountPercent : 100) / 100 : 0;
    int living = 0;
    for (const auto& r : residents_) if (r.physical != Physical::Dead) ++living;
    out.living = living;
    out.baneDeath = baneDeath_;
    out.escaped = escaped_;
    out.killed = killed_;
    out.buried = creatureBuried();
    out.uninhabitable = uninhabitable_;
    out.classification = result_ == P06Result::Open && creatureBuried() ? "SOTERRADO SEM CONFIRMAÇÃO" : resultLabel(result_);
    if (paidPercent_ > 0) out.reason = "Pagamento já registrado; não será duplicado.";
    else if (result_ == P06Result::Open) out.reason = "Criatura ainda não confirmada como abatida.";
    else if (escaped_) out.reason = "A criatura escapou da propriedade.";
    else if (residents_[Daren].physical == Physical::Dead) out.reason = "Daren morreu; o vínculo com a criatura foi perdido.";
    else if (baneDeath_) out.reason = "Houve morte causada por Bane.";
    else if (result_ == P06Result::Failure) out.reason = "Restaram menos de dois moradores vivos.";
    else if (paymentRoute_ == P06PaymentRoute::Invalid) out.reason = "Contrato sem pagamento.";
    else if (paymentRoute_ == P06PaymentRoute::Mara) out.reason = "Pagamento deve ser recebido de Mara.";
    else if (paymentRoute_ == P06PaymentRoute::Reserve) out.reason = "Valor reservado disponível para recolhimento.";
    else if (paymentRoute_ == P06PaymentRoute::Bank) out.reason = "Reserva inacessível; valor transferido para conta.";
    else if (result_ == P06Result::Success) out.reason = "Os quatro moradores sobreviveram e a criatura foi abatida.";
    else if (result_ == P06Result::Partial) out.reason = "Daren sobreviveu, mas houve perdas entre os moradores.";
    return out;
}

bool Consequences::buryCreature(const glm::vec3& anchor) {
    if (killed_ || escaped_ || burialRemaining_ > 0.f) return false;
    if (game_ && !game_->actors[Parasite].alive) return false;
    burialAnchor_ = anchor;
    burialRemaining_ = kP06BurialTime;
    burialEmerged_ = false;
    if (game_) {
        game_->actors[Parasite].feet = anchor;
        game_->actors[Parasite].speed = 0.f;
        game_->actors[Parasite].visible = true;
    }
    return true;
}
bool Consequences::takeBurialEmerged() { const bool v = burialEmerged_; burialEmerged_ = false; return v; }
void Consequences::linkedCreatureDeath() {
    if (killed_ || escaped_) return;
    burialRemaining_ = 0.f;
    burialEmerged_ = false;
    killed_ = true;
    releaseHost();
    creatureKillPending_ = true;
    if (game_) {
        game_->actors[Parasite].alive = false;
        game_->actors[Parasite].speed = 0.f;
        game_->actors[Parasite].visible = true;
    }
    evaluateOutcomeInternal(false);
    if (game_) mirror(*game_);
}
bool Consequences::takeCreatureKill() { const bool v = creatureKillPending_; creatureKillPending_ = false; return v; }
void Consequences::creatureKilled() {
    if (killed_ || escaped_) return;
    killed_ = true;
    releaseHost();
    if (game_) { game_->actors[Parasite].alive = false; game_->actors[Parasite].speed = 0.f; }
    evaluateOutcomeInternal(false);
    if (game_) mirror(*game_);
}
void Consequences::creatureEscaped() {
    if (escaped_) return;
    escaped_ = true;
    releaseHost();
    evaluateOutcomeInternal(false);
    if (game_) mirror(*game_);
}
void Consequences::syncCreature(const GameState& game) {
    if (game.creatureFled && !escaped_) {
        escaped_ = true;
        releaseHost();
        evaluateOutcomeInternal(false);
        return;
    }
    if (!game.actors[Parasite].alive && !killed_ && !escaped_) {
        killed_ = true;
        releaseHost();
        evaluateOutcomeInternal(false);
    }
}

void Consequences::advanceDefeat() {
    interrupt();
    defeatElapsed_ += kP06DefeatTime;
    if (carried_ >= 0) setDownCarried(true, "");
    if (link_ == P06Link::Linked) tickHostCondition(kP06DefeatTime);
    if (game_) mirror(*game_);
}
void Consequences::advance(GameState& game, const Room& room, const View& view, float real, float gameSeconds) {
    game_ = &game;
    room_ = &room;
    view_ = &view;
    const float realSeconds = std::max(0.f, real);
    const float seconds = std::max(0.f, gameSeconds);
    syncCreature(game);
    tickHostCondition(seconds);
    tickingResidents_ = true;
    tickResidents(seconds);
    tickingResidents_ = false;
    if (habitabilityDirty_ || !examinedHabitability_) {
        evaluateHabitability();
        if (paymentRoute_ == P06PaymentRoute::Reserve || paymentRoute_ == P06PaymentRoute::Bank)
            evaluateOutcomeInternal(false);
    } else if (paymentRoute_ == P06PaymentRoute::Bank && paidPercent_ == 0) {
        evaluateOutcomeInternal(false);
    }
    discoveryTimer_ -= realSeconds;
    if (discoveryTimer_ <= 0.f) {
        discoveryTimer_ = .35f;
        discoverBodies();
    }
    tickBurial(realSeconds);
    tickCleaning(seconds);
    placeSupportedActors();
    mirror(game);
}

void Consequences::mirror(GameState& game) const {
    for (int i = 0; i < kResidents; ++i) {
        const ResidentState& r = residents_[i];
        game.physical[i] = r.physical;
        game.support[i] = r.supportId == kP06TruckSupport ? 0 : (r.supportId.empty() ? -1 : 1);
        game.actors[i].alive = r.physical != Physical::Dead;
        if (r.sleeping) game.actors[i].speed = 0.f;
    }
    game.carried = carried_;
    game.critical = hostCritical();
    game.rescued = hostRecovered();
}

void Consequences::save(nlohmann::json& root) const {
    nlohmann::json j;
    j["vinculo"] = int(link_);
    j["resultado"] = int(result_);
    j["rota_pagamento"] = int(paymentRoute_);
    j["pago"] = paidPercent_;
    j["valor_acordado"] = kP06AgreedPayment;
    j["escapou"] = escaped_;
    j["abatida"] = killed_;
    j["inabitavel"] = uninhabitable_;
    j["obra_conhecida"] = workKnown_;
    j["reserva_destruida"] = reserveDestroyed_;
    j["morte_bane"] = baneDeath_;
    j["hospedeiro_idade"] = hostAge_;
    j["hospedeiro_restante"] = hostRemaining_;
    j["enterro_restante"] = burialRemaining_;
    j["enterro_ancora"] = vecJson(burialAnchor_);
    j["emergiu"] = burialEmerged_;
    j["morte_pendente"] = creatureKillPending_;
    j["limpeza_restante"] = cleaningRemaining_;
    j["limpeza_concluida"] = cleaningCompleted_;
    j["derrota"] = defeatElapsed_;
    j["carregado"] = validResident(carried_) ? std::string(kResidentIds[carried_]) : std::string();
    j["fonte_campo"] = fieldVictim_;
    j["acao_campo"] = int(fieldAction_);
    j["progresso_campo"] = fieldProgress_;
    j["pagador"] = payee_;
    j["fontes_destruidas"] = destroyedSources_;
    j["evidencias"] = evidence_;
    j["notas"] = notes_;
    j["evacuando"] = nlohmann::json::array();
    j["moradores"] = nlohmann::json::array();
    for (int i = 0; i < kResidents; ++i) {
        const ResidentState& r = residents_[i];
        j["evacuando"].push_back(r.evacuating);
        nlohmann::json item;
        item["id"] = r.id;
        item["suporte"] = r.supportId;
        item["fisico"] = int(r.physical);
        item["causa"] = int(r.cause);
        item["causa_morte"] = int(r.deathCause);
        item["causa_sangue"] = int(r.bloodCause);
        item["restante"] = r.remaining;
        item["choque"] = r.shock;
        item["morte_em"] = r.deathAt;
        item["sangue"] = r.blood;
        item["sangue_giro"] = r.bloodYaw;
        item["sangue_pos"] = vecJson(r.bloodPosition);
        item["soterrado"] = r.buried;
        item["luto"] = r.grieving;
        item["desconfianca"] = r.distrust;
        item["dormindo"] = r.sleeping;
        item["etapa"] = r.treatmentStage;
        item["poeira"] = r.dust;
        item["viram"] = r.witnessedBy;
        item["conhecem"] = r.knownBodies;
        item["viram_impacto"] = r.witnessedCriticalImpact;
        j["moradores"].push_back(std::move(item));
    }
    root["consequencias"] = std::move(j);
}

void Consequences::load(const nlohmann::json& root) {
    // Preserva configuração e vínculos com a cena; só o estado da ocorrência é substituído.
    Truck truck = truck_;
    GroundSampler sampler = groundSampler_;
    MedicalConsumer consumer = medicalConsumer_;
    std::vector<FurnitureSpot> furniture = furniture_;
    glm::vec3 feet = playerFeet_;
    float yaw = playerYaw_;
    GameState* game = game_;
    const Room* room = room_;
    const View* view = view_;

    truck_ = truck; groundSampler_ = std::move(sampler); medicalConsumer_ = std::move(consumer);
    furniture_ = std::move(furniture); playerFeet_ = feet; playerYaw_ = yaw; game_ = game; room_ = room; view_ = view;
    link_ = P06Link::Linked; hostAge_ = 0.f; hostRemaining_ = 0.f; result_ = P06Result::Open;
    paymentRoute_ = P06PaymentRoute::None; paidPercent_ = 0; killed_ = escaped_ = uninhabitable_ = baneDeath_ = false;
    workKnown_ = false; reserveDestroyed_ = false; destroyedSources_.clear(); evidence_.clear(); notes_.clear();
    carried_ = -1; fieldVictim_ = -1; fieldAction_ = P06FieldAction::None; fieldProgress_ = 0.f; fieldHeld_ = false;
    burialRemaining_ = 0.f; burialAnchor_ = {}; burialEmerged_ = false; creatureKillPending_ = false;
    cleaningRemaining_ = 0.f; cleaningCompleted_ = false; defeatElapsed_ = 0.f; notice_.clear();
    payee_ = -1; reserve_ = {}; habitability_ = {}; habitabilityInputSet_ = false;
    examinedHabitability_ = false; habitabilityDirty_ = true; tickingResidents_ = false; discoveryTimer_ = 0.f;
    for (int i = 0; i < kResidents; ++i) {
        const std::string id = kResidentIds[i];
        residents_[i] = ResidentState{};
        residents_[i].id = id;
    }

    const nlohmann::json* source = nullptr;
    if (root.is_object() && root.contains("consequencias") && root["consequencias"].is_object()) {
        source = &root["consequencias"];
    } else if (root.is_object() && (root.contains("vinculo") || root.contains("moradores"))) {
        source = &root;
    }
    if (!source) {
        // Saves v2/v3: Trauma antigo por residente (prazo/tratamento/soterrado/estabilizado).
        double elapsed = 0.0;
        if (root.is_object() && root.contains("estado") && root["estado"].is_object())
            elapsed = number(root["estado"], "tempo", 0.0);
        const nlohmann::json* legacy = nullptr;
        for (const char* key : {"ferimentos", "trauma", "Trauma"}) {
            if (root.is_object() && root.contains(key) && root[key].is_array()) { legacy = &root[key]; break; }
        }
        if (legacy) {
            for (int i = 0; i < kResidents && i < int(legacy->size()); ++i) {
                const auto& t = (*legacy)[i];
                if (!t.is_object()) continue;
                const double deadline = std::max(number(t, "prazo", number(t, "deadline", 0.0)),
                                                 number(t, "prazo", 0.0));
                const bool buried = boolean(t, "soterrado", boolean(t, "buried"));
                const bool stabilized = boolean(t, "estabilizado", boolean(t, "stabilized"));
                ResidentState& r = residents_[i];
                if (buried || stabilized || deadline > 0.0) {
                    r.buried = buried;
                    r.physical = buried ? Physical::Critical : stabilized ? Physical::Stabilized : Physical::Critical;
                    r.cause = buried ? Cause::Accident : Cause::Creature;
                    if (buried) r.remaining = float(std::clamp((deadline - elapsed) * 12.0, 0.0, double(kP06CriticalTime)));
                    else if (stabilized) r.remaining = 4.f * kP06Day;
                    else r.remaining = float(std::clamp((deadline - elapsed) * 12.0, 0.0, double(kP06CriticalTime)));
                    r.treatmentStage = stabilized ? 2 : 0;
                    habitabilityDirty_ = true;
                }
            }
        }
        bool legacyBane = false;
        if (root.is_object()) {
            legacyBane = boolean(root, "morte_causada_por_bane", false);
            const nlohmann::json* actors = nullptr;
            if (root.contains("estado") && root["estado"].is_object() && root["estado"].contains("moradores"))
                actors = &root["estado"]["moradores"];
            if (actors && actors->is_array()) {
                for (int i = 0; i < kResidents && i < int(actors->size()); ++i) {
                    const auto& a = (*actors)[i];
                    if (!a.is_object()) continue;
                    const bool aliveField = boolean(a, "vivo", true);
                    if (!aliveField && residents_[i].physical != Physical::Dead) {
                        residents_[i].physical = Physical::Dead;
                        residents_[i].deathCause = Cause::None;
                        residents_[i].remaining = 0.f;
                    }
                    if (a.contains("dor") && a["dor"].is_number() && residents_[i].physical == Physical::Healthy &&
                        a["dor"].get<double>() > .2) {
                        residents_[i].physical = Physical::Injured;
                        residents_[i].cause = Cause::Creature;
                        residents_[i].remaining = std::max(residents_[i].remaining, 3.f * kP06Day);
                    }
                }
            }
        }
        baneDeath_ = legacyBane;
    } else {
        const auto& j = *source;
        link_ = static_cast<P06Link>(idx(int(number(j, "vinculo", 0.0)), 0, 3, 0));
        result_ = static_cast<P06Result>(idx(int(number(j, "resultado", 0.0)), 0, 3, 0));
        paymentRoute_ = static_cast<P06PaymentRoute>(idx(int(number(j, "rota_pagamento", 0.0)), 0, 4, 0));
        paidPercent_ = std::clamp(int(number(j, "pago", number(j, "pago_percentual", 0.0))), 0, 100);
        escaped_ = boolean(j, "escapou");
        killed_ = boolean(j, "abatida");
        uninhabitable_ = boolean(j, "inabitavel");
        workKnown_ = boolean(j, "obra_conhecida");
        reserveDestroyed_ = boolean(j, "reserva_destruida");
        baneDeath_ = boolean(j, "morte_bane");
        hostAge_ = std::clamp(float(number(j, "hospedeiro_idade", number(j, "idade", 0.0))), 0.f, kP06Day);
        hostRemaining_ = std::max(0.f, float(number(j, "hospedeiro_restante", 0.0)));
        burialRemaining_ = std::clamp(float(number(j, "enterro_restante", 0.0)), 0.f, kP06BurialTime);
        burialAnchor_ = vector3(j, "enterro_ancora");
        burialEmerged_ = boolean(j, "emergiu");
        creatureKillPending_ = boolean(j, "morte_pendente");
        cleaningRemaining_ = std::clamp(float(number(j, "limpeza_restante", 0.0)), 0.f, kP06Day);
        cleaningCompleted_ = false;
        defeatElapsed_ = std::max(0.f, float(number(j, "derrota", 0.0)));
        payee_ = int(number(j, "pagador", -1.0));
        if (payee_ < 0 || payee_ >= kResidents) payee_ = -1;
        destroyedSources_ = strings(j, "fontes_destruidas");
        evidence_ = strings(j, "evidencias");
        notes_ = strings(j, "notas");
        if (j.contains("carregado")) {
            if (j["carregado"].is_string()) {
                carried_ = residentIndexByName(j["carregado"].get<std::string>());
                if (carried_ < 0) carried_ = -1;
            } else if (j["carregado"].is_number()) {
                const int value = int(number(j, "carregado", -1.0));
                carried_ = validResident(value) ? value : -1;
            }
        }
        if (j.contains("fonte_campo")) {
            if (j["fonte_campo"].is_string()) fieldVictim_ = residentIndexByName(j["fonte_campo"].get<std::string>());
            else if (j["fonte_campo"].is_number()) fieldVictim_ = int(number(j, "fonte_campo", -1.0));
            if (!validResident(fieldVictim_)) fieldVictim_ = -1;
        }
        fieldAction_ = static_cast<P06FieldAction>(idx(int(number(j, "acao_campo", 0.0)), 0, 2, 0));
        fieldProgress_ = std::max(0.f, float(number(j, "progresso_campo", 0.0)));
        if (!validResident(fieldVictim_) || fieldAction_ == P06FieldAction::None) {
            fieldVictim_ = -1; fieldAction_ = P06FieldAction::None; fieldProgress_ = 0.f;
        }
        fieldHeld_ = false;
        const auto list = j.contains("moradores") && j["moradores"].is_array() ? &j["moradores"] : nullptr;
        if (list) {
            for (int i = 0; i < kResidents && i < int(list->size()); ++i) {
                const auto& item = (*list)[i];
                if (!item.is_object()) continue;
                ResidentState& r = residents_[i];
                const std::string id = text(item, "id");
                if (residentIndexByName(id) == i) r.id = id;
                r.supportId = text(item, "suporte");
                if (r.supportId == "ground") r.supportId.clear();
                r.physical = static_cast<Physical>(idx(int(number(item, "fisico", 0.0)), 0, 4, 0));
                r.cause = static_cast<Cause>(idx(int(number(item, "causa", 0.0)), 0, 4, 0));
                r.deathCause = static_cast<Cause>(idx(int(number(item, "causa_morte", 0.0)), 0, 4, 0));
                r.bloodCause = static_cast<Cause>(idx(int(number(item, "causa_sangue", 0.0)), 0, 4, 0));
                r.remaining = std::max(0.f, float(number(item, "restante", 0.0)));
                r.shock = std::max(0.f, float(number(item, "choque", 0.0)));
                r.deathAt = std::max(0.f, float(number(item, "morte_em", 0.0)));
                r.blood = boolean(item, "sangue");
                r.bloodYaw = float(number(item, "sangue_giro", 0.0));
                r.bloodPosition = vector3(item, "sangue_pos");
                r.buried = boolean(item, "soterrado");
                r.grieving = boolean(item, "luto");
                r.distrust = boolean(item, "desconfianca");
                r.sleeping = boolean(item, "dormindo");
                r.treatmentStage = std::clamp(int(number(item, "etapa", 0.0)), 0, 2);
                r.dust = std::clamp(float(number(item, "poeira", 0.0)), 0.f, 1.f);
                r.witnessedBy = strings(item, "viram");
                r.knownBodies = strings(item, "conhecem");
                r.witnessedCriticalImpact = strings(item, "viram_impacto");
            }
        }
        if (j.contains("evacuando") && j["evacuando"].is_array()) {
            const auto& ev = j["evacuando"];
            for (int i = 0; i < kResidents && i < int(ev.size()); ++i)
                if (ev[i].is_boolean()) residents_[i].evacuating = ev[i].get<bool>();
        } else if (list) {
            for (int i = 0; i < kResidents && i < int(list->size()); ++i)
                if ((*list)[i].is_object()) residents_[i].evacuating = boolean((*list)[i], "evacuando");
        }
        if (validResident(carried_) && (residents_[carried_].buried || residents_[carried_].physical == Physical::Dead))
            carried_ = -1;
        if (carried_ >= 0) residents_[carried_].supportId.clear();
    }
    // Recalcula o desfecho sem reproduzir abate, som ou pagamento no carregamento.
    evaluateOutcomeInternal(true);
    if (game_) mirror(*game_);
}
} // namespace venn
