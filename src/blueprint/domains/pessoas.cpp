#include "all.hpp"
#include "../../gameplay/snapshot.hpp"
#include "../../actors/actors.hpp"
#include "../../audio/audio.hpp"
#include "../../animation/avatar.hpp"
#include "../../gameplay/clinic.hpp"
#include "../../gameplay/exploration.hpp"
#include "../../intelligence/intelligence.hpp"
#include "../../actors/fallen.hpp"
#include "../../world/navigation.hpp"
#include "../nodes/itens.hpp"
#include "../nodes/pessoas.hpp"
#include "../nodes/som.hpp"
#include "../nodes/tela.hpp"
#include "../../gameplay/occurrence.hpp"
#include "../../gameplay/player_actions.hpp"
#include "../../gameplay/scene_targets.hpp"
#include "../../render/view.hpp"

#include <glm/geometric.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/trigonometric.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace venn {
namespace {
using glm::vec2;
using glm::vec3;
using Json = nlohmann::json;
constexpr vec3 up{0, 1, 0};
constexpr float quarter = std::numbers::pi_v<float> * .5f;

constexpr float reach = 3.2f;       // Metros até onde o jogador põe quem carrega.
constexpr float knee = .35f;        // Altura em que se procura chão livre.
constexpr float shotPush = 40;      // N·s no peito de quem um tiro derruba.
constexpr float drying = 7200;      // Segundos do relógio até o sangue secar.
constexpr float sightReach = 12, sightAngle = 160; // O que um NPC enxerga, em metros e graus.
constexpr float sweepTime = .25f;   // Cada NPC olha em volta uma vez neste tempo, em segundos.
constexpr float forgetting = 10;    // Segundos sem perceber alguém para percebê-lo de novo.
constexpr float faintest = .05f;    // O ruído mais fraco que um NPC nota.
constexpr float strideTime = .45f;  // Entre dois passos do jogador que fazem ruído.
constexpr float sidestep = 1.1f;    // m/s de quem dá passagem.
constexpr float hurried = 2.6f;     // m/s a partir dos quais o jogador se cansa e faz barulho.
constexpr float longestStep = 300;  // Segundos do relógio por passo da saúde, quando o tempo salta.
constexpr std::string_view healthPanel = "saude", homeFlag = "em_casa", spaceName = "espaco", sightId = "visao", hearingId = "audicao";

vec3 heading(float yaw) { return {std::sin(yaw), 0, std::cos(yaw)}; }
vec3 level(vec3 way) { return {way.x, 0, way.z}; }

// Onde o corpo está: de pé por conta própria, na queda, no ombro do jogador, deitado ou sentado onde o puseram.
enum class Rest : std::uint8_t { Own, Fallen, Carried, Lying, Seated };
constexpr std::string_view restNames[] = {"solto", "caido", "ombro", "deitado", "sentado"};

struct Person {
    std::string id, support; // `support`: o móvel em que está.
    Condition condition{};
    Harm harm{};
    Rest rest{};
    bool buried{}, dressed{}, dusty{};
    float down{};     // Segundos desde que caiu; negativo: já estava assim quando a partida abriu, e aparece sem o tombo.
    vec3 at{};        // Deitado ou sentado: onde o quadril pousa.
    float yaw{};
    vec3 stand{};     // Fora do chão por conta própria: onde fica de pé ao levantar.
    double since{};   // Hora do relógio em que chegou a este estado.
    vec3 push{};
    MarkList marks;   // O que o desenho lê neste quadro.
};

bool able(Condition condition) { return condition == Condition::Healthy || condition == Condition::Injured; }

// O ferimento principal de cada causa e o segundo, que só aparece nos casos graves.
Hurt hurtOf(Harm harm, bool second) {
    switch (harm) {
    case Harm::Creature:
        if (second) return {.part = BodyPart::Torso, .along = .72f};
        return {.part = BodyPart::RightForearm, .side = BodySide::Right, .along = .55f};
    case Harm::Shot:
        if (second) return {.part = BodyPart::LeftArm, .along = .5f};
        return {.part = BodyPart::Torso, .along = .55f};
    default:
        if (second) return {.part = BodyPart::LeftLeg, .along = .4f};
        return {.part = BodyPart::Head, .along = .74f};
    }
}

class SceneCrowd final : public People, public Domain {
public:
    SceneCrowd(Systems& systems, Exploration& player, Audio& audio, View& view)
        : systems_(systems), player_(player), audio_(audio), view_(view),
          care_(Clinic::careOf(player.house().treatments ? *player.house().treatments : Json::object())), clinic_(care_) {
        listen();
        const auto& things = player_.house().things;
        for (std::size_t i = 0; i < things.size(); ++i) if (things[i].kind == Target::Kind::Npc) npcs_.push_back(int(i));
        if (seeing_ || (player_.blueprintMachine() && player_.blueprintMachine()->hasIntelligence()))
            sightPositions_.reserve(npcs_.size());
        for (Actor& one : cast_.actors) one.visible = false;
    }

    Clinic& clinic() override { return clinic_; }
    void share(Troupe& troupe) override {
        troupe_ = &troupe;
        clinic_ = healthy();
    }

    // People: os nós.

    std::optional<State> state(const Target& who) const override {
        const Thing* npc = person(who);
        if (!npc) return std::nullopt;
        if (troupe_) if (const auto played = troupe_->condition(npc->id)) return played;
        const Person* now = find(npc->id);
        if (!now) return State{};
        return State{now->condition, now->harm, now->rest == Rest::Own && able(now->condition), now->buried, now->dressed};
    }

    void change(const Target& who, Condition condition, Harm harm) override {
        if (played(who)) return troupe_->change(person(who)->id, condition, harm);
        Person& one = touch(*person(who));
        const Condition before = one.condition;
        if (condition == Condition::Healthy) {
            one.harm = Harm::None;
            one.dusty = one.buried;
        } else if (harm != Harm::None) one.harm = harm;
        if (condition == before) return settle();
        // Quem já o tinha visto volta a notar: agora é outra coisa que se vê.
        std::erase_if(memories_, [&](const Memory& seen) { return same(seen.about, who); });
        one.dressed = condition == Condition::Stable ||
                      ((condition == Condition::Injured || condition == Condition::Dead) && (one.dressed || before == Condition::Stable));
        one.condition = condition;
        one.since = systems_.clock->now();
        if (one.rest == Rest::Own) {
            if (!able(condition)) fall(one, harm == Harm::Shot);
        } else if (one.rest == Rest::Carried) {
            if (condition == Condition::Dead) lay(one, player_.feet() + level(view_.forward));
        } else if (able(condition) && !one.buried) one.rest = Rest::Own;
        systems_.signals.push({.event = changed_, .out = {Value{.target = who}, Value{.text = nameOf(condition)}, Value{.text = nameOf(one.harm)}},
                               .about = who});
        settle();
    }

    void bandage(const Target& who, bool dressed) override {
        if (played(who)) return troupe_->bandage(person(who)->id, dressed);
        if (dressed || find(person(who)->id)) touch(*person(who)).dressed = dressed;
        settle();
    }

    void tend(const Target& who, ActionId key, float seconds, float reach, const Ticket& ticket) override {
        if (aiding_.serial) player_.resume(std::exchange(aiding_, ticket), 1);
        if (!same(aid_.who, who) || (aid_.total > 0 && aid_.total != seconds)) aid_ = {.who = who};
        aid_.total = seconds;
        aid_.held = true;
        aidKey_ = key;
        aidReach_ = reach;
        aiding_ = ticket;
    }
    const Aid* aid() const override { return aid_.who ? &aid_ : nullptr; }

    void bury(const Target& who, bool buried) override {
        if (played(who)) return troupe_->bury(person(who)->id, buried);
        Person& one = touch(*person(who));
        if (one.buried != buried) {
            one.buried = buried;
            one.dusty = true;
            one.support.clear();
            if (buried) fall(one, false);
            else if (able(one.condition)) one.rest = Rest::Own;
        }
        settle();
    }

    bool carry(const Target& who) override {
        const Thing& npc = *person(who);
        if (played(who)) return !carried() && player_.who().can(Gear::Person) && troupe_->carry(npc.id);
        const Person* now = find(npc.id);
        if (load() || (now && now->buried) || !player_.who().can(Gear::Person)) return false;
        Person& one = touch(npc);
        one.support.clear();
        one.rest = Rest::Carried;
        player_.put(one.id, player_.feet());
        return true;
    }

    bool settle(const Target& place) override {
        if (troupe_ && !troupe_->shouldered().empty()) return troupe_->settle(place, view_);
        Person* one = load();
        const auto at = systems_.targets->at(place);
        if (!one || !at) return false;
        const vec3 me = player_.feet();
        // Quem o jogo não sabe desenhar sentado fica no piso ao lado.
        const Thing* rest = able(one->condition) ? nullptr : restAt(place, *at);
        if (rest && (rest->rest->lying || sits_)) {
            const Thing::Rest& seat = *rest->rest;
            const vec3 hips = seat.at + *systems_.targets->at(target(*rest)) - rest->at; // Onde o móvel está agora.
            if (glm::length(xz(hips - me)) > reach || std::ranges::contains(people_, rest->id, &Person::support)) return false;
            one->support = rest->id;
            one->rest = seat.lying ? Rest::Lying : Rest::Seated;
            one->at = hips;
            one->yaw = seat.yaw;
            one->stand = me;
            return true;
        }
        if (glm::length(xz(*at - me)) > reach) return false;
        lay(*one, *at);
        settle();
        return true;
    }

    Target carried() const override {
        const Person* one = std::as_const(*this).load();
        const std::string_view id = one ? std::string_view(one->id) : troupe_ ? troupe_->shouldered() : std::string_view();
        const Thing* npc = id.empty() ? nullptr : player_.house().thing(id);
        return npc ? target(*npc) : Target{};
    }

    void wound(const Wound& wound) override {
        const vec3 feet = player_.feet();
        const auto region = wound.region ? Clinic::Region(*wound.region) :
            wound.point ? clinic_.contactRegion(*wound.point, feet, glm::degrees(std::atan2(view_.forward.x, -view_.forward.z)),
                                                view_.eye.y - feet.y) : Clinic::Region::Ribs;
        if (clinic_.life() <= 0) return;
        clinic_.wound(region, Clinic::Severity(wound.severity), wound.bleeding, wound.loss);
        systems_.signals.push({.event = wounded_, .out = {Value{.text = regionId(int(region))}, Value{.number = double(wound.severity)}}});
    }
    void heal(float life, float breath, bool close) override { clinic_.heal(life, breath, close); }
    void trap(bool buried, std::string_view action, float seconds) override {
        burying_ = buried ? seconds : 0;
        if (buried) digWith_ = action;
        else clinic_.unbury();
    }
    void restrain(Movement& wish) const override {
        if (pinned_) {
            wish = {};
            return;
        }
        if (troupe_) return;
        if (clinic_.stamina() < .02f || std::as_const(*this).load()) wish.sprint = false;
        wish.direction *= clinic_.speedFactor(wish.sprint);
    }
    void pin(bool pinned) override { pinned_ = pinned; }
    bool pinned() const override { return pinned_; }

    void hear(const Target& source, vec3 at, float loudness) override {
        hearStimulus(source, at, loudness, false);
    }

    // People: a partida.

    std::span<const PlacedActor> dress(std::span<const PlacedActor> all, const Actors& actors) override {
        if (cast_.carried >= 0) cast_.actors[std::size_t(std::exchange(cast_.carried, -1))].visible = false;
        if (people_.empty()) {
            fallen_ = downedIn(all);
            return all;
        }
        bodies_.assign(all.begin(), all.end());
        for (Person& one : people_) {
            const auto body = std::ranges::find(bodies_, one.id, &PlacedActor::id);
            if (body == bodies_.end()) continue; // Escondido ou sem modelo.
            paint(one, body->marks);
            body->marks = one.marks;
            if (one.condition != Condition::Healthy && one.condition != Condition::Dead && body->face.mood == Mood::Neutral) {
                body->face.mood = Mood::Pain;
                body->face.amount = one.condition == Condition::Critical ? .9f : .5f;
            }
            if (one.rest == Rest::Own) {
                if (one.condition == Condition::Injured && body->posture == Posture::Normal) body->posture = Posture::Limping;
                continue;
            }
            body->walking = false;
            body->reach.reset();
            body->seat.reset();
            if (one.rest == Rest::Seated && actors.hasPose(body->modelId, ResidentMotion::Sit)) {
                body->motion = ResidentMotion::Sit;
                body->seconds = -1;
                body->seat = Perch{one.at, one.yaw};
            } else if (one.rest == Rest::Lying && actors.hasPose(body->modelId, ResidentMotion::Sleep)) {
                body->motion = ResidentMotion::Sleep;
                body->seconds = -1;
                body->feet = one.at;
                body->yaw = one.yaw;
            } else if (one.rest == Rest::Carried) {
                shoulder(one, *body, actors);
                if (cast_.carried >= 0) bodies_.erase(body);
            } else {
                // Quem não tem a pose fica como a queda o deixou.
                body->motion = ResidentMotion::Fall;
                body->yaw = one.yaw;
                body->push = one.push;
                body->seconds = one.down;
                if (one.rest != Rest::Fallen) {
                    body->feet = one.at;
                    body->seconds = -1;
                }
            }
        }
        fallen_ = downedIn(bodies_);
        for (Downed& body : fallen_)
            if (const Person* one = find(body.id); one && one->rest == Rest::Lying) body.bedded = !one->support.empty();
        // Quem morre cai como os outros, mas com o rosto de quem morreu.
        for (const Person& one : people_)
            if (one.condition == Condition::Dead)
                if (const auto body = std::ranges::find(bodies_, one.id, &PlacedActor::id);
                    body != bodies_.end() && body->motion == ResidentMotion::Fall) body->motion = ResidentMotion::Die;
        return bodies_;
    }
    std::span<const Downed> downed() const override { return fallen_; }
    const GameState* shoulder() const override { return cast_.carried >= 0 ? &cast_ : nullptr; }

    void beings(std::vector<Being>& out) const override {
        for (const Person& one : people_) {
            if (one.rest == Rest::Own) continue;
            const Thing* npc = player_.house().thing(one.id);
            if (!npc) continue;
            Being body{.id = npc->id, .name = npc->name, .kind = Target::Kind::Npc, .yaw = one.yaw, .height = .5f, .radius = .55f,
                       .alive = one.condition != Condition::Dead};
            if (one.rest == Rest::Fallen) body.feet = player_.spot(*npc).feet;
            else if (one.rest == Rest::Lying) body.feet = one.at;
            else if (one.rest == Rest::Seated) {
                body.feet = {one.at.x, one.stand.y, one.at.z};
                body.height = 1.3f;
                body.radius = .35f;
            } else {
                body.feet = player_.feet();
                body.visible = false;
            }
            out.push_back(body);
        }
    }

    // Domain.

    std::string_view key() const override { return "pessoas"; }

    void translate(glm::vec3 d) override {
        for (Person& one : people_) one.at += d, one.stand += d;
        for (PlacedActor& body : bodies_) {
            body.feet += d;
            if (body.reach) body.reach->point += d;
            if (body.seat) body.seat->at += d;
        }
        for (Actor& actor : cast_.actors) {
            actor.feet += d;
            if (actor.reach) actor.reach->point += d;
        }
        for (Downed& body : fallen_) {
            body.feet += d;
            if (body.hit) body.hit->point += d;
        }
        for (Memory& seen : memories_) {
            if (seen.who.kind == Target::Kind::Point) seen.who.point += d;
            if (seen.about.kind == Target::Kind::Point) seen.about.point += d;
        }
    }
    void advance(float dt) override {
        const auto* machine = player_.blueprintMachine();
        if (!machine) return; // Sem blueprint, ninguém fere, prende nem escuta.
        const bool hasIntelligence = machine->hasIntelligence();
        for (Person& one : people_) if (one.rest == Rest::Fallen && one.down >= 0) one.down += dt;
        hold();
        if (aid_.who) tend(dt);
        if (nursing_) nurse(dt);
        for (Memory& one : memories_) one.left -= dt;
        std::erase_if(memories_, [](const Memory& one) { return one.left <= 0; });
        look(dt);
        step(dt);
        if ((hearing_ || hasIntelligence) && systems_.sounds)
            for (const auto& noise : systems_.sounds->noises()) hearStimulus(noise.from, noise.at - up, noise.strength, noise.help);
        giveWay(dt);
    }

    void save(Json& out) const override {
        for (const Person& one : people_) {
            Json& body = out["gente"][one.id];
            body = {{"estado", nameOf(one.condition)}, {"causa", nameOf(one.harm)}, {"corpo", restNames[std::size_t(one.rest)]},
                    {"desde", one.since}, {"lugar", snapshot::writePoint(view_.origin,one.at)}, {"giro", one.yaw}, {"de_pe", snapshot::writePoint(view_.origin,one.stand)}};
            if (one.buried) body["soterrada"] = true;
            if (one.dressed) body["curativo"] = true;
            if (one.dusty) body["po"] = true;
            if (!one.support.empty()) body["movel"] = one.support;
        }
        // A ordem dos alvos e a dos nós de percepção podem mudar no próximo preparo.
        for (const auto& seen : memories_) {
            Json about;
            if (seen.about.kind == Target::Kind::Point) about = snapshot::writePoint(view_.origin, seen.about.point);
            else {
                auto id = systems_.targets->saved(seen.about);
                if (id.empty()) continue;
                about = std::move(id);
            }
            Json groups = Json::array();
            for (std::size_t i = 0; i < interests_.size(); ++i)
                if (seen.groups & (1u << std::min(i, std::size_t(31)))) groups.push_back(interests_[i].group);
            out["memoria"].push_back({{"quem", person(seen.who)->id}, {"alvo", std::move(about)},
                                      {"ouviu", seen.heard}, {"grupos", std::move(groups)}, {"resta", seen.left}});
        }
        Json health, fresh;
        clinic_.save(health);
        healthy().save(fresh);
        if (health != fresh) out["saude"] = std::move(health);
        if (pinned_) out["preso"] = true;
        if (clinic_.buried() || burying_ > 0)
            out["cava"] = {{"acao", digWith_}, {"segundos", burying_ > 0 ? burying_ : clinic_.digging()}};
        if (aid_.who) out["socorro"] = {{"quem", person(aid_.who)->id}, {"feito", aid_.done}, {"total", aid_.total}};
    }

    void check(const Json& in) const override {
        const auto need = [](bool right) {
            if (!right) throw std::invalid_argument("a parte \"pessoas\" do arquivo está errada");
        };
        const auto spot = [this](const Json& at) {
            return snapshot::savedPoint(at, player_.house().heightGrid.get());
        };
        need(in.is_object());
        int shoulders = 0;
        for (const auto& [name, part] : in.items()) {
            if (name == "preso") need(part.is_boolean());
            else if (name == "cava")
                need(part.is_object() && part.contains("acao") && part["acao"].is_string() && systems_.actions->find(part["acao"].get_ref<const std::string&>()) &&
                     part.contains("segundos") && part["segundos"].is_number() && part["segundos"] > 0);
            else if (name == "memoria") {
                need(part.is_array());
                for (const auto& item : part) {
                    need(item.is_object() && item.contains("quem") && item["quem"].is_string() &&
                         item.contains("alvo") && ((item["alvo"].is_string() && item["alvo"] != "") || spot(item["alvo"])) &&
                         item.contains("ouviu") && item["ouviu"].is_boolean() &&
                         item.contains("grupos") && item["grupos"].is_array() &&
                         item.contains("resta") && item["resta"].is_number() && item["resta"] > 0 && item["resta"] <= forgetting);
                    const auto* npc = player_.house().thing(item["quem"].get_ref<const std::string&>());
                    need(npc && npc->kind == Target::Kind::Npc);
                    for (const auto& group : item["grupos"]) need(group.is_string());
                }
            }
            else if (name == "socorro") {
                need(part.is_object() && part.contains("quem") && part["quem"].is_string());
                for (const char* field : {"feito", "total"}) need(part.contains(field) && part[field].is_number() && part[field] >= 0);
                const Thing* npc = player_.house().thing(part["quem"].get_ref<const std::string&>());
                need(npc && npc->kind == Target::Kind::Npc);
            } else if (name == "saude") need(part.is_object() && part.contains("vida") && part["vida"].is_number());
            else {
                need(name == "gente" && part.is_object());
                for (const auto& [id, body] : part.items()) {
                    const Thing* npc = player_.house().thing(id);
                    if (!npc || npc->kind != Target::Kind::Npc)
                        throw std::invalid_argument("uma regra mudou \"" + id + "\", que não existe mais neste lugar");
                    for (const char* field : {"estado", "causa", "corpo", "desde", "lugar", "giro", "de_pe"}) need(body.contains(field));
                    need(body["estado"].is_string() && conditionNamed(body["estado"].get_ref<const std::string&>()));
                    need(body["causa"].is_string() && harmNamed(body["causa"].get_ref<const std::string&>()));
                    need(body["corpo"].is_string() && std::ranges::contains(restNames, body["corpo"].get_ref<const std::string&>()));
                    need(body["desde"].is_number() && body["giro"].is_number() && spot(body["lugar"]) && spot(body["de_pe"]));
                    for (const char* flag : {"soterrada", "curativo", "po"}) need(!body.contains(flag) || body[flag].is_boolean());
                    need(!body.contains("movel") || body["movel"].is_string());
                    shoulders += body["corpo"] == restNames[std::size_t(Rest::Carried)];
                }
            }
        }
        need(shoulders <= 1);
    }

    void load(const Json& in) override {
        people_.clear();
        memories_.clear();
        open_ = false;
        pinned_ = false;
        aid_ = {};
        aiding_ = {};
        clinic_ = healthy();
        burying_ = 0;
        if (in.is_null()) return;
        pinned_ = in.value("preso", false);
        if (const auto dig = in.find("cava"); dig != in.end()) {
            digWith_ = dig->at("acao");
            clinic_.dig(dig->at("segundos"));
        }
        if (const auto health = in.find("saude"); health != in.end()) clinic_.load(*health);
        if (const auto aid = in.find("socorro"); aid != in.end())
            aid_ = {.who = target(*player_.house().thing((*aid)["quem"].get_ref<const std::string&>())), .done = (*aid)["feito"], .total = (*aid)["total"]};
        if (const auto memory = in.find("memoria"); memory != in.end()) {
            for (const auto& item : *memory) {
                const auto& saved = item.at("alvo");
                Target about;
                if (saved.is_array()) about = {.kind = Target::Kind::Point, .point = snapshot::readPoint(view_.origin, saved)};
                else {
                    const auto found = systems_.targets->named(saved.get_ref<const std::string&>());
                    if (!found) continue; // Uma criatura ou item temporário pode já não estar presente.
                    about = *found;
                }
                std::uint32_t groups = 0;
                const auto& names = item.at("grupos");
                for (std::size_t i = 0; i < interests_.size(); ++i)
                    if (std::find(names.begin(), names.end(), interests_[i].group) != names.end())
                        groups |= 1u << std::min(i, std::size_t(31));
                const auto& who = *player_.house().thing(item.at("quem").get_ref<const std::string&>());
                memories_.push_back({target(who), about, item.at("ouviu"), groups, item.at("resta")});
            }
        }
        const auto all = in.find("gente");
        if (all == in.end()) return;
        const auto states = player_.blueprintMachine() ? player_.blueprintMachine()->npcs() : std::span<const NpcState>{};
        for (const auto& [id, body] : all->items()) {
            Person& one = people_.emplace_back();
            one.id = id;
            one.support = body.value("movel", std::string());
            one.condition = *conditionNamed(body["estado"].get_ref<const std::string&>());
            one.harm = *harmNamed(body["causa"].get_ref<const std::string&>());
            one.rest = Rest(std::ranges::find(restNames, body["corpo"].get_ref<const std::string&>()) - restNames);
            one.buried = body.value("soterrada", false);
            one.dressed = body.value("curativo", false);
            one.dusty = body.value("po", false);
            one.down = -1;
            one.since = body["desde"];
            one.at = snapshot::readPoint(view_.origin,body["lugar"]);
            one.yaw = body["giro"];
            one.stand = snapshot::readPoint(view_.origin,body["de_pe"]);
            // Os blueprints já salvam o ponto de quem eles conhecem.
            if (!std::ranges::contains(states, id, &NpcState::id)) player_.put(id, one.stand);
        }
    }

    // O painel de primeiros socorros.

    bool panel(std::string_view name, bool open) override {
        if (name != healthPanel) return false;
        open_ = open;
        if (open && systems_.items) systems_.items->closeBag(); // Um painel por vez.
        return true;
    }
    bool shows(std::string_view name) const override { return open_ && name == healthPanel; }
    Cover cover() const override { return open_ ? Cover::Panel : Cover::None; }
    bool key(int code) override {
        if (!open_) return false;
        const auto pressed = SDL_Scancode(code);
        if (systems_.actions->find("clinic") == PlayerActions::idOf(pressed, false)) { // O cuidado começado continua.
            open_ = false;
            return true;
        }
        const bool taken = clinic_.key(pressed);
        if (clinic_.takeCloseRequest()) open_ = false;
        return taken;
    }
    void draw(const View&) override { if (open_) clinic_.draw(); }
    void stance(Stance& pose) const override {
        pose.hurt = std::max(pose.hurt, clinic_.impairment().legs);
        pose.marks = clinic_.marks();
        if (clinic_.busy() || (aid_.who && aid_.held)) pose.tending = true;
        if (std::as_const(*this).load()) {
            pose.carrying = true;
            pose.armed = false;
        }
    }

private:
    Clinic healthy() const { return troupe_ ? Clinic(care_, std::string(troupe_->elsewhere())) : Clinic(care_); } // Como a partida começa.
    struct Memory { Target who, about; bool heard; std::uint32_t groups; float left; };
    struct Interest { std::string group; bool sight, hearing; };

    static Target row(const Room& room, const Thing& thing) { return {thing.kind, std::uint32_t(&thing - room.things.data()), 0}; }
    Target target(const Thing& thing) const { return row(player_.house(), thing); }
    // O NPC da planta que é este alvo; nulo: não é um.
    const Thing* person(const Target& who) const {
        const auto& things = player_.house().things;
        return who.kind == Target::Kind::Npc && who.index < things.size() ? &things[who.index] : nullptr;
    }
    bool played(const Target& who) const { return troupe_ && troupe_->condition(person(who)->id); }
    const Person* find(std::string_view id) const {
        const auto found = std::ranges::find(people_, id, &Person::id);
        return found == people_.end() ? nullptr : &*found;
    }
    Person& touch(const Thing& npc) {
        if (const Person* known = find(npc.id)) return const_cast<Person&>(*known);
        Person& fresh = people_.emplace_back();
        fresh.id = npc.id;
        fresh.stand = player_.spot(npc).feet;
        return fresh;
    }
    const Person* load() const {
        const auto found = std::ranges::find(people_, Rest::Carried, &Person::rest);
        return found == people_.end() ? nullptr : &*found;
    }
    Person* load() { return const_cast<Person*>(std::as_const(*this).load()); }
    // Quem voltou a estar de pé e sem nada no corpo sai da lista.
    void settle() {
        std::erase_if(people_, [](const Person& one) {
            return one.condition == Condition::Healthy && one.rest == Rest::Own && !one.buried && !one.dusty;
        });
    }

    void fall(Person& one, bool shot) {
        const Thing& npc = *player_.house().thing(one.id);
        const auto now = player_.spot(npc);
        if (one.rest != Rest::Own) player_.put(one.id, one.rest == Rest::Carried ? player_.feet() : one.stand);
        else player_.put(one.id, now.feet); // Acaba com a caminhada.
        one.rest = Rest::Fallen;
        one.down = 0;
        one.yaw = now.yaw;
        const vec3 way = level(now.feet - player_.feet());
        one.push = shot && glm::length(way) > .01f ? glm::normalize(way) * shotPush : vec3{};
    }

    // Deita no piso quem não se sustenta, ou põe de pé quem anda, perto de `goal` e sem atravessar nada.
    void lay(Person& one, vec3 goal) {
        const vec3 me = player_.feet();
        vec3 way = level(goal - me);
        const float asked = glm::length(way);
        way = asked > .05f ? way / asked : glm::normalize(level(view_.forward) + vec3(0, 0, 1e-4f));
        vec3 spot = me;
        for (const float turn : {0.f, .8f, -.8f, 1.6f, -1.6f, 2.4f, -2.4f, 3.14f}) {
            const vec3 side = glm::angleAxis(turn, up) * way;
            const float wide = player_.sweep(me + up * knee, side, reach, .2f).distance - .25f;
            const float length = std::min(turn == 0 ? std::max(.6f, asked) : .8f, wide);
            if (length < .55f) continue;
            const vec3 candidate = me + side * length;
            const auto floor = player_.ground(candidate);
            if (!floor || std::abs(*floor - me.y) > .5f) continue;
            spot = {candidate.x, *floor, candidate.z};
            break;
        }
        const float facing = std::atan2(way.x, way.z);
        one.support.clear();
        one.stand = spot;
        player_.put(one.id, spot);
        one.rest = able(one.condition) ? Rest::Own : Rest::Lying;
        one.at = spot;
        one.yaw = facing + quarter;
        // De través para quem o pôs ali; sem espaço, no rumo em que o corpo cabe.
        for (const float turn : {quarter, 0.f, -quarter, 2 * quarter, .5f * quarter, -.5f * quarter}) {
            const vec3 along = heading(facing + turn), from = spot + up * .25f;
            if (player_.sweep(from, along, 1.f, .1f).distance < .95f || player_.sweep(from, -along, 1.f, .1f).distance < .95f) continue;
            one.yaw = facing + turn;
            break;
        }
    }

    // O móvel de deitar ou sentar que é `place`, ou em que o ponto `at` cai.
    const Thing* restAt(const Target& place, vec3 at) const {
        const Room& house = player_.house();
        if (place.kind == Target::Kind::Object) {
            const Thing& chosen = house.things[place.index];
            return chosen.rest ? &chosen : nullptr;
        }
        const Thing* nearest = nullptr;
        float best = 1e9f;
        for (const Thing& one : house.things) {
            if (!one.rest || player_.hidden(one.id)) continue;
            const auto meet = [&](const Body& box) {
                const vec2 off = xz(at) - box.center;
                const vec2 inside{std::abs(glm::dot(off, box.axis)), std::abs(glm::dot(off, across(box.axis)))};
                if (at.y < box.bottom - .1f || at.y > box.top + .1f || inside.x > box.half.x + .08f || inside.y > box.half.y + .08f) return;
                if (const float away = glm::length(off); away < best) {
                    best = away;
                    nearest = &one;
                }
            };
            for (int i = 0; i < one.bodies; ++i) meet(player_.solid(one.body + i));
            if (one.box) meet(*one.box);
        }
        return nearest;
    }

    void paint(Person& one, std::span<const Mark> planted) const {
        one.marks.clear();
        for (const Mark& mark : planted) one.marks.add(mark);
        if (one.condition != Condition::Healthy) {
            const bool light = one.condition == Condition::Injured;
            const float age = one.dressed ? 1.f : std::clamp(float(systems_.clock->now() - one.since) / drying, 0.f, 1.f);
            for (const bool second : {false, true}) {
                if (second && light) break;
                Hurt hurt = hurtOf(one.harm, second);
                hurt.size = light ? .5f : .9f;
                hurt.blood = one.dressed ? .5f : 1.f;
                hurt.age = age;
                hurt.dressed = one.dressed;
                one.marks.add(lesion(hurt));
                one.marks.add(bleeding(hurt));
            }
        }
        if (one.dusty) {
            const auto cover = [&](BodyPart part, BodySide side, float along, float radius) {
                one.marks.add({.kind = MarkKind::Dirt, .part = part, .side = side, .along = along, .radius = radius});
            };
            cover(BodyPart::Head, BodySide::Front, .55f, .12f);
            cover(BodyPart::Torso, BodySide::Front, .65f, .26f);
            cover(BodyPart::Torso, BodySide::Back, .6f, .26f);
            cover(BodyPart::LeftLeg, BodySide::Front, .5f, .14f);
        }
    }

    // `Actors` só curva a carga sobre o ombro de quem a leva para os quatro primeiros personagens do elenco; os outros
    // vão na pose pronta.
    void shoulder(Person& one, PlacedActor& body, const Actors& actors) {
        const float yaw = std::atan2(view_.forward.x, view_.forward.z);
        const vec3 at = player_.feet() + up * 1.39f + heading(yaw) * .02f - heading(yaw + quarter) * .04f;
        const auto all = actors.characters();
        sits_ = actors.hasPose(body.modelId, ResidentMotion::Sit);
        const auto slot = std::size_t(std::ranges::find(all, body.modelId, &CharacterInfo::id) - all.begin());
        if (slot < cast_.actors.size() && slot < all.size()) {
            cast_.carried = int(slot);
            cast_.actors[slot] = {.feet = at, .yaw = yaw + quarter, .marks = one.marks};
            return;
        }
        body.motion = ResidentMotion::Carried;
        body.feet = at;
        body.yaw = yaw + quarter;
    }

    // Quem não anda fica onde o corpo está, mesmo que outra regra o mande andar.
    // Quem está sob escombros não se vê: basta estar perto e à frente.
    bool facing(const Target& who, float reach) const {
        const vec3 way = *systems_.targets->at(who) + up * .3f - view_.eye;
        const float away = glm::length(way);
        return away <= reach && glm::dot(way, view_.forward) > .7f * away;
    }
    void tend(float dt) {
        const auto now = state(aid_.who);
        const bool gone = !now || now->condition == Condition::Dead || carried();
        if (!gone && aiding_.serial) {
            aid_.held = systems_.actions->held(aidKey_);
            if (aid_.held) {
                if ((troupe_ && !troupe_->handsFree()) || !facing(aid_.who, aidReach_) || (aid_.done += dt) < aid_.total) return;
                aid_ = {};
                player_.resume(std::exchange(aiding_, {}), 0);
                return;
            }
        }
        if (gone) aid_ = {};
        if (aiding_.serial) player_.resume(std::exchange(aiding_, {}), 1);
    }
    void hold() {
        const auto states = player_.blueprintMachine()->npcs();
        for (Person& one : people_) {
            if (one.rest == Rest::Own && able(one.condition)) continue;
            const auto now = std::ranges::find(states, one.id, &NpcState::id);
            if (now == states.end()) continue;
            if (one.rest == Rest::Carried) player_.put(one.id, player_.feet());
            else if (one.rest == Rest::Fallen) {
                if (now->walking) player_.put(one.id, now->feet);
            } else if (now->walking) player_.put(one.id, one.stand);
            else if (glm::distance(now->feet, one.stand) > .05f) { // Outra regra o mudou de lugar.
                one.support.clear();
                one.rest = Rest::Lying;
                one.at = one.stand = now->feet;
            }
        }
    }

    bool digs() const {
        const auto key = systems_.actions->find(digWith_);
        return key && systems_.actions->held(*key);
    }
    // O esforço de um quadro, as feridas e o cuidado, nesta ordem.
    void nurse(float dt) {
        const float speed = glm::length(player_.balance().velocity);
        const float effort = troupe_ ? player_.exertion() : speed / player_.who().run;
        const bool hard = speed > player_.who().walk + .05f;
        Items* const items = systems_.items;
        if (clinic_.buried() && (!troupe_ || troupe_->handsFree()) && digs() && clinic_.selfRescue(dt, true))
            systems_.signals.push({.event = freed_});
        clinic_.setStamina(clinic_.stamina() + clinic_.staminaDelta(dt, hard || (items && items->holdingBreath)));
        if (items && clinic_.stamina() <= 0) items->holdingBreath = false;
        if (effort > 0) clinic_.exert(dt, load() ? .6f : .4f * effort, effort, .35f * effort);
        if (burying_ > 0) { // Depois do esforço do quadro em que caiu.
            clinic_.bury(std::exchange(burying_, 0));
            if (items) items->lower();
        }
        clinic_.setAtHome(player_.blueprintMachine()->property("jogador", homeFlag) != 0);
        clinic_.setFieldFocused(!player_.focused());
        const bool arms = (items && !items->wielded().empty()) || aid_.who || carried();
        const float passed = float(systems_.clock->step());
        const int parts = std::max(1, int(std::ceil(passed / longestStep)));
        for (int i = 0; i < parts; ++i)
            clinic_.advance(dt / float(parts), passed / float(parts), clinic_.atHome(), false, troupe_ ? effort > 0 : speed > .05f, arms);
        if (clinic_.takeDefeat()) {
            open_ = false;
            systems_.signals.push({.event = defeated_});
        }
        if (clinic_.takeStartRequest()) {
            if (items) items->unequip();
            audio_.ui("field_cloth", .4f);
        }
        if (!clinic_.notice().empty() && systems_.screen->shown().empty()) systems_.screen->notice(clinic_.notice(), 4);
        clinic_.clearNotice();
    }

    // O que os blueprints usam: sem quem ouça, nenhum NPC olha em volta; sem quem mexa na saúde, o jogador não se cansa.
    void listen() {
        const auto& all = player_.house().blueprints;
        if (!all) return;
        for (const auto& graph : all->at("graphs"))
            for (const auto& node : graph.at("nodes")) {
                const auto& type = node.at("type").get_ref<const std::string&>();
                nursing_ |= type == "jogador.ferir" || type == "jogador.saude" || type == "jogador.curar" || type == "jogador.soterrar" || type == "golpe.firmar";
                if (type != "npc.percebeu") continue;
                const Json& values = node.at("values");
                const auto literal = [&](const char* pin) { return values.contains(pin) ? values[pin].get<std::string>() : std::string(); };
                const std::string sense = literal("sentido");
                const bool sight = sense != hearingId, hearing = sense != sightId;
                seeing_ |= sight;
                hearing_ |= hearing;
                interests_.push_back({literal("grupo"), sight, hearing});
            }
    }
    // Quais interesses das regras têm este alvo, um por bit; zero: ninguém quer saber dele. Além do 31º, dividem o bit.
    std::uint32_t heeded(const Target& about, bool heard) const {
        std::uint32_t out = 0;
        for (std::size_t i = 0; i < interests_.size(); ++i) {
            const Interest& one = interests_[i];
            if ((heard ? one.hearing : one.sight) &&
                (one.group.empty() || player_.blueprintMachine()->in(about, one.group, *systems_.targets)))
                out |= 1u << std::min(i, std::size_t(31));
        }
        return out;
    }
    bool aware(const Thing& npc) const {
        if (player_.hidden(npc.id)) return false;
        const Person* now = find(npc.id);
        return !now || (able(now->condition) && !now->buried && now->rest != Rest::Carried);
    }
    void perceive(const Target& who, const Target& about, bool heard, std::uint32_t groups, float strength) {
        const auto known = std::ranges::find_if(memories_, [&](const Memory& one) {
            return one.heard == heard && same(one.who, who) && same(one.about, about);
        });
        if (known != memories_.end()) {
            known->left = forgetting;
            // Quem entra num grupo que uma regra vigia, como o de ameaças, é notado de novo.
            if (!(groups & ~std::exchange(known->groups, groups))) return;
        } else memories_.push_back({who, about, heard, groups, forgetting});
        systems_.signals.push({.event = perceived_, .out = {Value{.target = who}, Value{.target = about}, Value{.number = double(strength)}},
                               .filter = heard ? hearingId : sightId, .about = about});
    }

    void record(std::string_view id, const Target& listener, vec3 at, float confidence,
                intelligence::Stimulus stimulus, intelligence::Sense sense, std::string_view possibleSource, bool notify) {
        if (!player_.observeNpc(id, intelligence::Observation{stimulus, sense, view_.time, confidence,
                                                               view_.origin.toGlobal(LocalPoint{at}), std::string(possibleSource)})) return;
        const auto* machine = player_.blueprintMachine();
        static const EventId iaPerceived = eventNamed("ia.percebeu");
        if (!notify || !machine->hasListeners(iaPerceived)) return;
        const auto* observed = machine->lastObservation(id);
        if (!observed) return;
        const std::string_view tipo = observed->stimulus == intelligence::Stimulus::Help ? "pedido_ajuda" : "ruido";
        systems_.signals.push({.event = iaPerceived,
            .out = {Value{.target = listener}, Value{.target = Target{.kind = Target::Kind::Point, .point = at}},
                    Value{.text = hearingId}, Value{.text = tipo}, Value{.number = double(observed->confidence)}},
            .filter = tipo});
    }

    void hearStimulus(const Target& source, vec3 at, float loudness, bool isHelp) {
        const auto* machine = player_.blueprintMachine();
        if (!machine) return;
        const std::uint32_t groups = isHelp ? 0 : heeded(source, true);
        const bool cognition = machine->hasIntelligence();
        if (!groups && !cognition) return;
        const std::string possibleSource = cognition && isHelp ? systems_.targets->saved(source) : std::string{};
        const float range = 4 + 16 * loudness;
        for (const int i : npcs_) {
            const Thing& npc = player_.house().things[std::size_t(i)];
            const Target listener = target(npc);
            const bool profile = cognition && machine->hasIntelligence(npc.id);
            if (same(listener, source) || !aware(npc) || (!groups && !profile)) continue;
            const vec3 ear = player_.spot(npc).feet + up * 1.5f, way = at + up - ear;
            const float away = glm::length(way);
            if (away >= range) continue;
            const bool open = away < .1f || player_.sweep(ear, way / away, away).distance >= away - .05f;
            const float level = loudness * (1 - away / range) * (open ? 1.f : .45f);
            if (level < faintest) continue;
            if (groups) perceive(listener, source, true, groups, level);
            if (profile) record(npc.id, listener, at, level,
                                isHelp ? intelligence::Stimulus::Help : intelligence::Stimulus::Noise,
                                intelligence::Sense::Hearing, possibleSource, !groups);
        }
    }

    void look(float dt) {
        const bool cognition = player_.blueprintMachine()->hasIntelligence();
        if ((!seeing_ && !cognition) || npcs_.empty()) return;
        turn_ += float(npcs_.size()) * dt / sweepTime;
        sightPositions_.clear();
        for (int visits = std::min(int(turn_), int(npcs_.size())); visits > 0; --visits) {
            next_ = (next_ + 1) % npcs_.size();
            if (!next_) ++sweep_;
            const Thing& npc = player_.house().things[std::size_t(npcs_[next_])];
            if (!aware(npc)) continue;
            const Target who = target(npc);
            const bool profile = cognition && player_.blueprintMachine()->hasIntelligence(npc.id);
            const auto from = systems_.targets->at(who);
            if (!from) continue;
            // Sem interromper rotinas, relógio ou memória: distribui as varreduras mais caras
            // em 1 s, depois 4 s; fora da vizinhança só há reações a eventos.
            const vec3 delta = *from - view_.eye;
            const float d2 = glm::dot(delta, delta);
            const auto phase = sweep_ + next_;
            if (d2 > 320*320 || (d2 > 140*140 && phase % 16) || (d2 > 48*48 && phase % 4)) continue;
            // Os sinais só são entregues depois da varredura. Compartilhe as posições
            // deste passo sem mudar a ordem jogador → NPCs da planta → criaturas.
            const auto meet = [&](const Target& other, const vec3& at) {
                if (same(who, other)) return;
                const float away = glm::distance(*from, at);
                if (away >= sightReach) return;
                const std::uint32_t groups = heeded(other, false);
                if ((!groups && !profile) || !systems_.targets->sees(who, other, sightReach, sightAngle)) return;
                const float confidence = 1 - away / sightReach;
                if (groups) perceive(who, other, false, groups, confidence);
                if (profile) record(npc.id, who, at, confidence, intelligence::Stimulus::Presence,
                                    intelligence::Sense::Sight, {}, false);
            };
            const auto visit = [&](const Target& other) {
                if (const auto at = systems_.targets->at(other)) meet(other, *at);
            };
            visit(systems_.targets->player());
            if (sightPositions_.empty())
                for (const int i : npcs_)
                    sightPositions_.push_back(systems_.targets->at(target(player_.house().things[std::size_t(i)])));
            for (std::size_t i = 0; i < npcs_.size(); ++i)
                if (sightPositions_[i]) meet(target(player_.house().things[std::size_t(npcs_[i])]), *sightPositions_[i]);
            systems_.targets->each("criatura", visit);
        }
        turn_ -= std::floor(turn_);
    }

    // Os passos do jogador: agachado ninguém ouve, correndo ouve-se de longe.
    void step(float dt) {
        if (!hearing_ && !player_.blueprintMachine()->hasIntelligence()) return;
        stride_ += dt;
        const float speed = glm::length(player_.balance().velocity);
        if (speed < 1.1f || stride_ < strideTime) return;
        stride_ = 0;
        hear(systems_.targets->player(), player_.feet(), speed > hurried ? .5f : .15f);
    }

    // Quem tem a propriedade `espaco`, em metros, sai do caminho quando o jogador chega mais perto que isso.
    void giveWay(float dt) {
        const Machine& machine = *player_.blueprintMachine();
        const vec3 me = player_.feet();
        for (const NpcState& npc : machine.npcs()) {
            const vec3 away = level(npc.feet - me);
            const float metres = glm::length(away);
            if (metres > 3 || std::abs(npc.feet.y - me.y) > 1 || npc.walking || npc.rising > 0) continue;
            const float space = float(machine.property(npc.id, spaceName));
            const auto pose = residentMotion(npc.pose).value_or(ResidentMotion::Auto);
            if (metres >= space || (pose != ResidentMotion::Auto && pose != ResidentMotion::Idle)) continue;
            if (const Person* now = find(npc.id); now && (now->rest != Rest::Own || !able(now->condition))) continue;
            if (player_.claimed(npc.id) || player_.hidden(npc.id)) continue;
            const vec3 back = metres > .05f ? away / metres : -level(view_.forward);
            for (const float turn : {0.f, .7f, -.7f, 1.4f, -1.4f}) {
                const vec3 way = glm::angleAxis(turn, up) * back;
                if (player_.sweep(npc.feet + up * .6f, way, .6f, .2f).distance < .5f) continue;
                const vec3 next = npc.feet + way * std::min(sidestep * dt, space - metres);
                const auto floor = player_.ground(next);
                if (!floor || std::abs(*floor - npc.feet.y) > .2f) continue;
                player_.lay(npc.id, {next.x, *floor, next.z});
                break;
            }
        }
    }

    Systems& systems_;
    Exploration& player_;
    Audio& audio_;
    View& view_;
    std::vector<Person> people_;
    std::vector<int> npcs_; // Linhas em Room::things.
    std::vector<std::optional<vec3>> sightPositions_;

    Troupe* troupe_ = nullptr;
    Aid aid_;
    Ticket aiding_; // O nó que espera o socorro.
    ActionId aidKey_{};
    float aidReach_ = 0;
    Clinic::CareTable care_;
    Clinic clinic_;
    std::string digWith_; // A ação que cava.
    float burying_ = 0;   // Caiu neste quadro: segundos até sair.
    bool open_ = false, pinned_ = false;

    bool seeing_ = false, hearing_ = false, nursing_ = false;
    std::vector<Interest> interests_;
    bool sits_ = true; // O corpo de quem está nos braços tem a pose sentada.
    std::vector<Memory> memories_;
    float turn_ = 0, stride_ = 0;
    std::size_t next_ = 0, sweep_ = 0;

    std::vector<PlacedActor> bodies_;
    std::vector<Downed> fallen_;
    GameState cast_{4}; // Limite das poses de ombro do catálogo livre; os demais usam a pose pronta.

    const EventId changed_ = eventNamed("pessoa.mudou"), perceived_ = eventNamed("npc.percebeu"),
                  wounded_ = eventNamed("jogador.ferido"), defeated_ = eventNamed("jogador.derrotado"), freed_ = eventNamed("jogador.livre");
};
} // namespace

std::unique_ptr<Domain> openPeople(Systems& systems, Exploration& player, Audio& audio, View& view) {
    auto crowd = std::make_unique<SceneCrowd>(systems, player, audio, view);
    systems.people = crowd.get();
    systems.health = &crowd->clinic();
    return crowd;
}

std::unique_ptr<Domain> openPeople(const SceneStage& stage) {
    return openPeople(stage.systems, stage.player, stage.audio, stage.view);
}

} // namespace venn
