#include "all.hpp"
#include "criaturas.hpp"
#include "inteligencia.hpp"

#include "../../audio/audio.hpp"
#include "../../gameplay/clinic.hpp"
#include "../../gameplay/exploration.hpp"
#include "../../gameplay/snapshot.hpp"
#include "../../actors/actors.hpp"
#include "../../actors/fallen.hpp"
#include "../../actors/habitat.hpp"
#include "../nodes/casa.hpp"
#include "../nodes/criaturas.hpp"
#include "../nodes/pessoas.hpp"
#include "../nodes/som.hpp"
#include "../../gameplay/scene_targets.hpp"
#include "../../render/view.hpp"
#include "../../world/weather.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <numbers>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace venn {

namespace {
using Json = nlohmann::json;
constexpr float kMaxSubstep = .1f;
constexpr float kMaxLeap = 24.f;
constexpr float kFarthestBlow = 1000.f;
constexpr float kForget = 1.f; // No limite do alcance o sentido falha e volta a cada quadro: não é outra percepção.
constexpr float kStepOut = .6f; // Metros entre o hospedeiro e a criatura que sai dele.
constexpr int kFirstNpcPresence = 100, kFirstFoodPresence = 1 << 14; // Somados à linha em Room::npcs e em Room::things.
constexpr std::string_view kFood = "alimento"; // A propriedade das peças que servem de comida.

class PerceivedSources {
public:
    int intern(std::string_view key) {
        if (key.empty()) return -1;
        if (const auto found = ids_.find(key); found != ids_.end()) return found->second;
        if (names_.size() == std::size_t(std::numeric_limits<int>::max()))
            throw std::invalid_argument("fontes percebidas demais");
        const int token = int(names_.size());
        const auto it = ids_.emplace(key,token).first;
        names_.push_back(it->first);
        return token;
    }
    std::string_view spelling(int token) const { return token < 0 ? std::string_view{} : names_.at(std::size_t(token)); }
    PerceivedSources() = default;
    PerceivedSources(const PerceivedSources&) = delete;
    PerceivedSources& operator=(const PerceivedSources&) = delete;
    PerceivedSources(PerceivedSources&&) = default;
    PerceivedSources& operator=(PerceivedSources&&) = default;
private:
    std::map<std::string,int,std::less<>> ids_;
    std::vector<std::string_view> names_; // As views são dos nós do mapa, movidos junto com elas.
};

bool sourceKey(std::string_view key) {
    if (key == "jogador") return true;
    std::size_t required = 0;
    if (key.starts_with("npc/")) key.remove_prefix(4);
    else if (key.starts_with("objeto/")) key.remove_prefix(7);
    else if (key.starts_with("criatura/livre/")) { key.remove_prefix(15); required = 1; }
    else if (key.starts_with("criatura/ocorrencia/")) { key.remove_prefix(20); required = 2; }
    else return false;
    std::size_t count = 0;
    for (;;) {
        const auto slash = key.find('/');
        const auto segment = key.substr(0,slash);
        if (segment.empty() || segment == "." || segment == ".." || segment.front() == ' ' || segment.back() == ' ' ||
            std::ranges::any_of(segment,[](unsigned char c) { return c < 32 || c == 127 || c == '\\'; })) return false;
        ++count;
        if (slash == std::string_view::npos) break;
        key.remove_prefix(slash + 1);
    }
    return required == 0 || count == required;
}

struct SeenPercept {
    int presence{};
    Sense sense{};
    float left{}; // Segundos sem perceber até valer como novidade.
    bool named{};
};

SeenPercept seenPercept(const Percept& percept, float left) {
    const bool named = percept.token >= 0;
    return {named ? percept.token : percept.presence, percept.sense, left, named};
}

class SceneBeasts final : public Beasts, public Domain {
public:
    explicit SceneBeasts(const SceneStage& stage)
        : systems_(stage.systems),
          player_(stage.player),
          targets_(stage.targets),
          acoustics_(stage.acoustics),
          audio_(stage.audio),
          view_(stage.view),
          actors_(stage.actors),
          bridge_(*this),
          occurrence_(stage.creatures != nullptr),
          occurrenceId_(stage.occurrenceId),
          lastShifted_(stage.player.house().shifted),
          lastPlayerFeet_(stage.player.feet()),
          lastPlayed_(occurrence_ ? systems_.clock->played() : 0.) {
        std::vector<Habitat::Member> members;
        if (!occurrence_) if (const auto& bundle = player_.house().creatures) {
            const Json& speciesTable = bundle->at("species");
            const Json& creatureTable = bundle->at("creatures");
            std::map<std::string, std::shared_ptr<const Species>> loadedSpecies;
            members.reserve(creatureTable.size());
            for (const auto& [id, raw] : creatureTable.items()) {
                if (!raw.is_object()) continue;
                const std::string specId = raw.at("especie").get<std::string>();
                auto& specPtr = loadedSpecies[specId];
                if (!specPtr) {
                    const auto it = speciesTable.find(specId);
                    if (it == speciesTable.end())
                        throw std::runtime_error("A espécie \"" + specId + "\" da criatura \"" + id + "\" não foi encontrada.");
                    specPtr = std::make_shared<Species>(Species::parse(*it));
                }
                Json copy = raw;
                if (!copy.contains("id")) copy["id"] = id;
                members.push_back({specPtr, Individual::parse(copy)});
            }
        }
        const auto& source = occurrence_ ? *stage.creatures : members;
        if (!source.empty()) {
            habitat_ = Habitat(source);
            hosts_.resize(habitat_.size());
            initialHosts_.resize(habitat_.size());
            for (size_t i = 0; i < habitat_.size(); ++i) {
                hosts_[i] = initialHosts_[i] = habitat_.host(i);
                forages_ |= std::ranges::contains(source[i].species->routine, Species::Chore::Feed, &Species::Task::chore);
            }
            crowd_.reserve(32);
            noises_.reserve(16);
            seenPercepts_.resize(habitat_.size());
            for (auto& list : seenPercepts_) list.reserve(32);
            rememberPercepts();
        }
        habitat_.save(initialSnapshot_,view_.origin);
        didEvent_ = eventNamed("criatura.fez");
        sensedEvent_ = eventNamed("criatura.percebeu");
        if (systems_.targets) {
            innerTargets_ = systems_.targets;
            systems_.targets = &bridge_;
        }
    }

    ~SceneBeasts() override {
        if (systems_.targets == &bridge_) systems_.targets = innerTargets_;
        if (systems_.beasts == this) systems_.beasts = nullptr;
    }

    void transportCatalog(TransportCatalog resolver) override { catalog_ = std::move(resolver); }

    std::string state(const Target& creature, BeastState& out) const override {
        std::string error;
        const size_t i = creatureAt(creature, error);
        if (!error.empty()) return error;
        if (i == habitat_.size()) {
            const auto about = innerTargets_->about(creature);
            out = {.alive = about.alive, .visible = about.visible};
            return {};
        }
        const Creature& c = habitat_.creature(i);
        out.alive = c.alive();
        out.visible = c.manifested();
        out.life = std::max(0.f, c.wounds().life());
        out.activity = c.activity();
        return {};
    }

    std::string harm(const Target& creature, float damage, std::string_view agent, std::string_view part) override {
        std::string error;
        const size_t i = creatureAt(creature, error);
        if (!error.empty() || i == habitat_.size()) return error;
        if (!(damage >= 0) || !std::isfinite(damage)) return "o dano precisa ser um número finito não negativo.";
        const auto parsedAgent = fromId<Agent>(agent);
        if (!parsedAgent) return "agente desconhecido: \"" + std::string(agent) + "\".";
        Creature& c = habitat_.creature(i);
        int partIndex = -1;
        if (!part.empty()) {
            const auto& parts = c.species().parts;
            const auto found = std::ranges::find(parts, part, &Species::Part::id);
            if (found == parts.end())
                return "a espécie \"" + c.species().id + "\" não tem a parte \"" + std::string(part) + "\".";
            partIndex = int(found - parts.begin());
        }
        c.hit(partIndex, damage, *parsedAgent);
        emitCreatureEvents(i);
        targets_.changed();
        return {};
    }

    std::string hold(const Target& creature, float seconds) override {
        std::string error;
        const size_t i = creatureAt(creature, error);
        if (!error.empty() || i == habitat_.size()) return error;
        if (!(seconds >= 0) || !std::isfinite(seconds)) return "o tempo precisa ser um número finito não negativo.";
        habitat_.creature(i).hold(seconds);
        return {};
    }

    std::string expose(const Target& creature, std::string_view part, float seconds) override {
        std::string error;
        const size_t i = creatureAt(creature, error);
        if (!error.empty() || i == habitat_.size()) return error;
        if (!(seconds >= 0) || !std::isfinite(seconds)) return "o tempo precisa ser um número finito não negativo.";
        if (part.empty()) return "informe o nome da parte a expor.";
        Creature& c = habitat_.creature(i);
        const auto& parts = c.species().parts;
        const auto found = std::ranges::find(parts, part, &Species::Part::id);
        if (found == parts.end())
            return "a espécie \"" + c.species().id + "\" não tem a parte \"" + std::string(part) + "\".";
        c.exposePart(int(found - parts.begin()), seconds);
        return {};
    }

    std::string command(const Target& creature, std::string_view mode, const Target& destination) override {
        std::string error;
        const size_t i = creatureAt(creature, error);
        if (!error.empty() || i == habitat_.size()) return error;
        Creature::OrderKind kind = Creature::OrderKind::None;
        if (mode == "fugir") kind = Creature::OrderKind::Flee;
        else if (mode == "investigar") kind = Creature::OrderKind::Investigate;
        else if (mode == "voltar") kind = Creature::OrderKind::Return;
        else if (mode == "lançar") kind = Creature::OrderKind::Launch;
        else return "modo inválido: \"" + std::string(mode) + "\". Use fugir, investigar, voltar ou lançar.";
        const auto pos = innerTargets_ ? innerTargets_->at(destination) : std::nullopt;
        if (!pos) return "o alvo de destino não tem lugar na cena.";
        habitat_.creature(i).order(kind, *pos);
        return {};
    }

    std::string host(const Target& creature, bool attach, const Target& hostTarget) override {
        std::string error;
        const size_t i = creatureAt(creature, error);
        if (!error.empty() || i == habitat_.size()) return error;
        Creature& c = habitat_.creature(i);
        if (attach) {
            if (!hostTarget) return "informe o hospedeiro para ligar a criatura.";
            if (hostTarget.kind != Target::Kind::Npc && hostTarget.kind != Target::Kind::Player)
                return "o hospedeiro precisa ser uma pessoa da cena.";
            const auto pos = innerTargets_ ? innerTargets_->at(hostTarget) : std::nullopt;
            if (!pos) return "o hospedeiro precisa ser uma pessoa da cena.";
            hosts_[i] = innerTargets_->saved(hostTarget);
            habitat_.setHost(i, hosts_[i]);
            c.setHosted(true, *pos);
            targets_.changed();
            return {};
        }
        glm::vec3 exitPos = c.feet();
        if (!hosts_[i].empty() && innerTargets_) {
            if (const auto ht = innerTargets_->named(hosts_[i])) {
                if (const auto pos = innerTargets_->at(*ht)) exitPos = beside(*pos, c);
            }
        }
        hosts_[i].clear();
        habitat_.setHost(i, {});
        c.setHosted(false, exitPos);
        targets_.changed();
        return {};
    }

    std::string feed(const Target& creature, std::string_view food, float amount) override {
        std::string error;
        const size_t i = creatureAt(creature, error);
        if (!error.empty() || i == habitat_.size()) return error;
        if (food.empty()) return "informe o nome do alimento.";
        if (!(amount >= 0) || !std::isfinite(amount)) return "a quantidade precisa ser um número finito não negativo.";
        habitat_.creature(i).feed(food, amount);
        return {};
    }

    std::string stow(glm::vec3 near, float reach, float limit, std::string& id, float& mass) override {
        size_t found = habitat_.size();
        for (size_t i = 0; i < habitat_.size(); ++i) {
            const Creature& c = habitat_.creature(i);
            const float away = glm::distance(c.feet(),near);
            if (c.manifested() && away <= reach) found = i, reach = away;
        }
        if (found == habitat_.size()) return "Não há criatura junto do compartimento.";
        Creature& c = habitat_.creature(found);
        if (c.alive() && !c.restrained()) return "Prenda a criatura antes de embarcar.";
        const float height = c.species().model.height;
        const float weight = 35.f*height*height;
        if (weight > limit) return "A criatura é pesada demais para o compartimento.";
        id = habitat_.id(found);
        auto record = transport_.find(id);
        if (record != transport_.end() && record->value("ausente",false))
            return "A criatura não está nesta cena.";
        if (record == transport_.end()) transport_[id] = {{"origem",nullptr},{"autor",id}};
        transport_[id]["carregada"] = true;
        transport_[id].erase("pouso");
        c.setHidden(true);
        std::erase_if(unloaded_, [&](const Prepared& pending) { return pending.first == found; });
        transport_[id]["capsula"] = habitat_.saveMember(found,view_.origin);
        mass = weight;
        targets_.changed();
        return {};
    }

    Unstow unstow(std::string_view id, glm::vec3 feet) override {
        const size_t i = findById(id);
        if (i == habitat_.size()) return Unstow::Missing;
        Creature& c = habitat_.creature(i);
        const auto& species = c.species();
        if (!c.alive() && !species.bodiless) {
            const auto turn = glm::angleAxis(c.yaw(), glm::vec3{0, 1, 0}); // Rumo que setHosted conserva no piso.
            const auto& room = player_.house();
            if (species.model.resource.empty()) {
                const float radius = std::max(species.model.radius, .15f);
                const float halfHeight = .5f * std::max(species.model.height, .2f);
                if (!ragdoll::clearBodyBox(feet, {radius, halfHeight, radius}, turn, room, view_)) return Unstow::Blocked;
            } else {
                if (!actors_) return Unstow::Blocked;
                std::vector<std::string_view> detached;
                for (size_t p = 0; p < species.parts.size(); ++p)
                    if (!c.wounds().attached(int(p))) detached.push_back(species.parts[p].id);
                const auto figure = actors_->figure(species.id, feet, turn, detached);
                if (!figure) return Unstow::Blocked;
                auto fit = ragdoll::fitPlacement(id, *figure, feet, room, view_);
                if (!fit.clear) return Unstow::Blocked;
                if (fit.fall) unloaded_.emplace_back(i, std::move(fit.fall));
            }
        }
        c.setHosted(false,feet);
        c.setHidden(false);
        if (c.alive()) c.hold(5.f);
        if (auto record = transport_.find(std::string(id)); record != transport_.end()) {
            (*record)["carregada"] = false;
            record->erase("pouso");
            (*record)["capsula"] = habitat_.saveMember(i,view_.origin);
        }
        targets_.changed();
        return Unstow::Landed;
    }

    std::string_view part(const Target& creature, glm::vec3 from, glm::vec3 way) const override {
        if (creature.kind != Target::Kind::Creature || creature.serial != 0 || creature.index >= habitat_.size()) return {};
        const auto met = habitat_.aim(from, way, kFarthestBlow);
        if (met.creature != int(creature.index) || met.part < 0) return {};
        return habitat_.creature(creature.index).species().parts[size_t(met.part)].id;
    }

    std::string_view key() const override { return "criaturas"; }

    void translate(glm::vec3 d) override {
        habitat_.translate(d);
        lastPlayerFeet_ += d;
        for (auto& body : crowd_) body.feet += d;
        for (auto& noise : noises_) noise.point += d;
    }
    void advance(float dt) override {
        if (habitat_.empty()) return;
        if (occurrence_) {
            const double played = systems_.clock->played();
            dt = float(played - std::exchange(lastPlayed_, played));
        }
        if (!(dt > 0) || !std::isfinite(dt)) return;
        auto* cognition = intelligenceDomain(systems_);
        const Room& room = player_.house();
        if (room.shifted != lastShifted_) {
            lastShifted_ = room.shifted;
            habitat_.invalidate();
        }
        const auto npcs = player_.npcs();
        if (occurrence_) targets_.changed(); // Elenco e corpos seguem o quadro atual, não a última mira.
        for (size_t i = 0; i < habitat_.size(); ++i) {
            Creature& c = habitat_.creature(i);
            if (hosts_[i].empty() || !c.alive()) continue;
            if (c.hosted() && innerTargets_) {
                if (const auto ht = innerTargets_->named(hosts_[i])) {
                    if (const auto pos = innerTargets_->at(*ht)) c.setHosted(true, *pos);
                }
            }
            const auto host = std::ranges::find_if(room.npcs, [&](const PlacedActor& npc) {
                return npc.id == hosts_[i] || npc.id.ends_with("/" + hosts_[i]);
            });
            if (host != room.npcs.end() && dead(*host)) {
                c.hostDied();
                if (!c.alive()) {
                    hosts_[i].clear();
                    habitat_.setHost(i, {});
                    emitCreatureEvents(i);
                }
            }
        }

        crowd_.clear();
        frameTokens_.clear();
        const glm::vec3 pFeet = player_.feet();
        const float pSpeed = glm::distance(pFeet, lastPlayerFeet_) / dt;
        lastPlayerFeet_ = pFeet;
        const auto* clinic = systems_.people ? &systems_.people->clinic() : nullptr;
        const bool seated = systems_.house && systems_.house->seat();
        if (!occurrence_ || !clinic || clinic->canBeAttacked(seated)) {
            frameTokens_.push_back(sources_.intern("jogador"));
            crowd_.push_back({
            .id = 0,
            .name = "jogador",
            .feet = pFeet,
            .height = occurrence_ ? std::max(.6f, view_.eye.y - pFeet.y + .1f) : playerStandingEye,
            .radius = occurrence_ ? .25f : .3f,
            .speed = occurrence_ ? 3.2f * player_.exertion() : pSpeed,
            .effort = occurrence_ && clinic ? 1.f - clinic->stamina() : 0.f,
            .blood = occurrence_ && clinic ? std::max(std::min(1.f, 3.f * clinic->bloodLoss()),
                                                      bloodOn(systems_.people->carried())) : 0.f,
                .torch = view_.flashlight,
            });
        }
        auto npc = npcs.begin();
        for (size_t k = 0; k < room.npcs.size(); ++k) {
            const auto& placed = room.npcs[k];
            const PlacedActor* actor = npc != npcs.end() && npc->id == placed.id ? &*npc++ : nullptr;
            if (!actor && (!occurrence_ || !innerTargets_ || player_.hidden(placed.id))) continue;
            glm::vec3 feet = actor ? actor->feet : placed.feet;
            float height = 1.7f, radius = .25f;
            const auto target = innerTargets_ ? innerTargets_->named(placed.id) : std::nullopt;
            if (occurrence_ && target) {
                const Being* body = targets_.being(*target);
                if (body && !body->visible) continue;
                if (!actor && !body) continue;
                const auto at = innerTargets_->at(*target);
                if (!at) continue;
                feet = *at;
                if (body) {
                    height = body->height;
                    radius = body->radius;
                }
            } else if (!actor) continue;
            frameTokens_.push_back(sourceToken("npc/",placed.id));
            crowd_.push_back({
                .id = kFirstNpcPresence + int(k),
                .name = placed.id,
                .feet = feet,
                .height = height,
                .radius = radius,
                .speed = occurrence_ && actor && actor->walking ? NpcState::defaultSpeed : 0.f,
                .voice = occurrence_ && actor ? actor->talk : 0.f,
                .blood = occurrence_ && target ? bloodOn(*target) : 0.f,
                .alive = !dead(actor ? *actor : placed, target),
            });
        }

        if (const Machine* machine = player_.blueprintMachine(); forages_ && machine && innerTargets_) {
            for (size_t k = 0; k < room.things.size(); ++k) {
                const Thing& thing = room.things[k];
                if (thing.kind != Target::Kind::Object || player_.hidden(thing.id) || machine->property(thing.id, kFood) == 0) continue;
                const auto target = innerTargets_->named(thing.id);
                glm::vec3 at = target ? innerTargets_->at(*target).value_or(thing.at) : thing.at;
                if (thing.body >= 0) at.y = room.bodies[size_t(thing.body)].top; // Dentro do móvel, ninguém a veria.
                frameTokens_.push_back(sourceToken("objeto/",thing.id));
                crowd_.push_back({.id = kFirstFoodPresence + int(k), .name = {}, .feet = at, .height = .15f,
                                  .radius = .1f, .alive = false, .food = kFood});
            }
        }
        for (std::size_t i = 0; i < habitat_.size(); ++i)
            frameTokens_.push_back(sources_.intern(creatureKey(i)));
        if (systems_.sounds) {
            for (const auto& noise : systems_.sounds->noises()) {
                std::size_t pulse = 0;
                if (cognition && cognition->memory().package() && noise.help && innerTargets_) {
                    const auto& from = noise.from;
                    std::string source;
                    if (from.kind == Target::Kind::Player) {
                        const auto current = innerTargets_->player();
                        if (current && current.kind == Target::Kind::Player &&
                            current.index == from.index && current.serial == from.serial)
                            source = "jogador";
                    } else if (from.kind == Target::Kind::Npc) {
                        source = innerTargets_->about(from).id;
                    }
                    if (!source.empty()) {
                        helpSources_.push_back(std::move(source));
                        pulse = helpSources_.size();
                    }
                }
                noises_.push_back({noise.at, noise.strength, pulse});
            }
        }
        const auto seals = systems_.house ? systems_.house->seals() : std::span<const std::uint8_t>{};

        RoomLight light(room, view_);
        const std::optional<WeatherConditions> weather = systems_.weather ? std::optional{systems_.weather->conditions()} : std::nullopt;
        float left = std::min(dt, kMaxLeap);
        const int steps = int(std::ceil(left / kMaxSubstep));
        const float substep = occurrence_ ? left / float(steps) : kMaxSubstep;
        for (int n = 0; occurrence_ ? n < steps : left > 0.f; ++n) {
            const float step = occurrence_ ? substep : std::min(left, substep);
            left -= step;
            habitat_.advance({room, view_, &acoustics_, light, crowd_, noises_, seals, weather ? &*weather : nullptr, frameTokens_}, step);
            noises_.clear();
            for (const auto& entry : habitat_.events()) {
                handleEvent(size_t(entry.creature), entry.event);
            }
            for (size_t i = 0; i < habitat_.size(); ++i) {
                const auto& c = habitat_.creature(i);
                const Target self{Target::Kind::Creature, uint32_t(i), 0};
                auto& seen = seenPercepts_[i];
                if (cognition && cognition->memory().package() && c.alive() && c.manifested()) {
                    helpPercepts_.clear();
                    for (const auto& p : c.percepts()) {
                        if (p.sense != Sense::Hearing || p.helpPulse == 0 || p.helpPulse > helpSources_.size()) continue;
                        const auto found = std::ranges::find_if(helpPercepts_, [&](const Percept* other) {
                            return other->helpPulse == p.helpPulse;
                        });
                        if (found == helpPercepts_.end()) helpPercepts_.push_back(&p);
                        else if ((*found)->strength < p.strength) *found = &p;
                    }
                    if (!helpPercepts_.empty()) {
                        const std::string owner(creatureKey(i));
                        auto& memory = cognition->memory();
                        if (!owner.empty() && memory.package()->profile(owner)) {
                            for (const auto* p : helpPercepts_)
                                memory.observe(owner, {intelligence::Stimulus::Help, intelligence::Sense::Hearing,
                                    memory.state().now, p->strength, view_.origin.toGlobal(LocalPoint{p->point}),
                                    helpSources_[p->helpPulse - 1]});
                        }
                    }
                }
                for (auto& one : seen) one.left -= step;
                for (const auto& p : c.percepts()) {
                    const float left = p.presence < 0 ? step * .5f : kForget; // Um ruído sem dono é sempre outro ruído.
                    const auto key = seenPercept(p, left);
                    const auto known = std::ranges::find_if(seen, [&](const SeenPercept& one) {
                        return one.presence == key.presence && one.named == key.named && one.sense == key.sense;
                    });
                    if (known != seen.end()) {
                        known->left = left;
                        continue;
                    }
                    seen.push_back(key);
                    Signal signal;
                    signal.event = sensedEvent_;
                    signal.filter = idOf(p.sense);
                    signal.about = self;
                    signal.out[0].target = self;
                    signal.out[1].target = {.kind = Target::Kind::Point, .point = p.point, .normal = {0,1,0}};
                    signal.out[2].number = p.strength;
                    signal.out[3].target = signal.out[1].target;
                    signal.out[4].boolean = p.sense == Sense::Sight && p.token >= 0 &&
                        sources_.spelling(p.token) == "jogador";
                    systems_.signals.push(signal);
                }
                std::erase_if(seen, [](const SeenPercept& one) { return one.left <= 0; });
            }
            helpSources_.clear();
        }
        targets_.changed();
    }

    void save(Json& out) const override {
        if (habitat_.empty() && transport_.empty()) return;
        out = Json::object();
        habitat_.save(out["habitat"],view_.origin);
        auto& base = out["habitat"];
        auto& list = base["lista"];
        list.erase(list.begin() + initialHosts_.size(),list.end());
        auto& sounds = base["ruidos"];
        std::erase_if(sounds.get_ref<Json::array_t&>(), [&](const Json& noise) {
            return findById(noise.at("criatura").get_ref<const std::string&>()) >= initialHosts_.size();
        });
        savePerceivedSources(out);
        Json savedHosts = Json::object();
        for (size_t i = 0; i < initialHosts_.size(); ++i) {
            if (!hosts_[i].empty()) savedHosts[habitat_.id(i)] = hosts_[i];
        }
        if (!savedHosts.empty()) out["hospedeiros"] = std::move(savedHosts);
        if (!transport_.empty()) {
            out["transportadas"] = transport_;
            for (auto& [id,record] : out["transportadas"].items()) {
                if (!record.value("ausente",false))
                    record["capsula"] = habitat_.saveMember(findById(id),view_.origin);
            }
        }
    }

    void check(const Json& in) const override {
        try { (void)readState(in); }
        catch (const std::runtime_error& cause) { throw std::invalid_argument(cause.what()); }
    }

    void load(const Json& in) override {
        auto loaded = readState(in);
        habitat_ = std::move(loaded.habitat);
        hosts_ = std::move(loaded.hosts);
        transport_ = std::move(loaded.transport);
        sources_ = std::move(loaded.sources);
        unloaded_.clear();
        seenPercepts_.resize(habitat_.size());
        for (auto& list : seenPercepts_) list.reserve(32);
        forages_ = false;
        for (size_t i = 0; i < habitat_.size(); ++i) {
            habitat_.setHost(i,hosts_[i]);
            forages_ |= std::ranges::contains(habitat_.creature(i).species().routine, Species::Chore::Feed,&Species::Task::chore);
        }
        if (occurrence_) lastPlayed_ = systems_.clock->played();
        lastPlayerFeet_ = player_.feet();
        targets_.changed();
        rememberPercepts();
    }

    void fillBeings(std::vector<Being>& out) const {
        for (size_t i = 0; i < habitat_.size(); ++i) {
            const Creature& c = habitat_.creature(i);
            const Species& s = c.species();
            out.push_back({
                habitat_.id(i),
                s.name,
                Target::Kind::Creature,
                uint32_t(i),
                0,
                c.feet(),
                c.yaw(),
                s.model.height,
                s.model.radius,
                c.manifested(),
                "criatura_de_ficha",
                c.alive(),
            });
            out.back().trappable = !s.bodiless;
            out.back().shaped = occurrence_; // Na ocorrência, Case::touch compara as partes com a mira no elenco.
        }
    }

    void fillDowned(std::vector<Downed>& out) {
        for (size_t i = 0; i < habitat_.size(); ++i) {
            const Creature& c = habitat_.creature(i);
            if (!c.alive() && c.manifested() && !c.species().bodiless) {
                const auto prepared = std::ranges::find(unloaded_, i, &Prepared::first);
                out.push_back({
                    .id = habitat_.id(i),
                    .model = c.species().id,
                    .feet = c.feet(),
                    .orientation = c.orientation(),
                    .placement = prepared == unloaded_.end() ? nullptr : std::move(prepared->second),
                });
            }
        }
        unloaded_.clear();
        size_t count = 0;
        for (size_t i = 0; i < habitat_.size(); ++i) {
            const auto& c = habitat_.creature(i);
            for (size_t p = 0; p < c.species().parts.size(); ++p) count += c.wounds().dropped(int(p));
        }
        if (!count) return;
        pieces_.resize(count);
        shed_.resize(habitat_.size());
        for (size_t i = 0, k = 0; i < habitat_.size(); ++i) {
            const auto& c = habitat_.creature(i);
            const auto& parts = c.species().parts;
            shed_[i].clear();
            for (size_t p = 0; p < parts.size(); ++p) if (!c.wounds().attached(int(p))) shed_[i].push_back(parts[p].id);
            for (size_t p = 0; p < parts.size(); ++p) {
                if (!c.wounds().dropped(int(p))) continue;
                auto& id = pieces_[k++];
                id.assign(habitat_.id(i)).append(1,Fallen::pieceMark).append(parts[p].id);
                out.push_back({.id = id,.model = c.species().id,.feet = c.feet(),.piece = parts[p].id,
                               .body = habitat_.id(i),.lost = shed_[i]});
            }
        }
    }

    // As peças arrancadas, como Actors as desenha onde a queda as pôs.
    void fillPieces(std::vector<CreaturePose>& out) const {
        for (size_t i = 0, k = 0; i < habitat_.size(); ++i) {
            const auto& c = habitat_.creature(i);
            const auto& parts = c.species().parts;
            for (size_t p = 0; p < parts.size(); ++p)
                if (c.wounds().dropped(int(p)))
                    out.push_back({.id = pieces_.at(k++),.species = c.species().id,.feet = c.feet(),.alive = false,
                                   .lost = shed_.at(i),.piece = parts[p].id});
        }
    }

    bool lay(std::string_view id, glm::vec3 feet) {
        const size_t i = findById(id);
        if (i >= habitat_.size()) return false;
        habitat_.creature(i).lay(feet);
        return true;
    }

    std::string_view presence(int who) const {
        if (!innerTargets_ || who < 0) return {};
        if (who == 0) return "player"; // Nome que o controle usa para o jogador.
        return innerTargets_->about(targetOf(who, {})).id;
    }

    Habitat& habitat() { return habitat_; }
    const Habitat& habitat() const { return habitat_; }

private:
    class TargetBridge final : public Targets {
    public:
        explicit TargetBridge(SceneBeasts& owner) : owner_(owner) {}

        std::optional<Target> named(std::string_view entity) const override {
            return owner_.innerTargets_->named(entity);
        }
        std::string saved(const Target& t) const override { return owner_.innerTargets_->saved(t); }
        std::optional<glm::vec3> at(const Target& t) const override { return owner_.innerTargets_->at(t); }
        std::optional<glm::vec3> grip(const Target& t) const override { return owner_.innerTargets_->grip(t); }
        std::string_view name(const Target& t) const override { return owner_.innerTargets_->name(t); }
        About about(const Target& t) const override { return owner_.innerTargets_->about(t); }
        bool in(const Target& t, std::string_view group) const override { return owner_.innerTargets_->in(t, group); }
        void each(std::string_view group, const std::function<void(const Target&)>& visit) const override {
            owner_.innerTargets_->each(group, visit);
        }
        bool sees(const Target& from, const Target& to, float reach, float degrees) const override {
            return owner_.innerTargets_->sees(from, to, reach, degrees);
        }
        bool reaches(const Target& from, const Target& to) const override {
            return owner_.innerTargets_->reaches(from, to);
        }
        Target player() const override { return owner_.innerTargets_->player(); }
        const Aim& aim() const override { return owner_.innerTargets_->aim(); }
        const Aim& surface() const override { return owner_.innerTargets_->surface(); }
        std::string_view show(const Target& t, bool visible) override {
            if (t.kind != Target::Kind::Creature) return owner_.innerTargets_->show(t, visible);
            if (t.serial != 0 || t.index >= owner_.habitat_.size())
                return "esta criatura não está mais na cena.";
            Creature& c = owner_.habitat_.creature(t.index);
            if (!visible && c.activeOrder() == Creature::OrderKind::Flee) {
                owner_.emitDid(t.index, "escapou", {Target::Kind::Point, 0, 0, c.feet(), {0, 1, 0}}, 0.0, {});
            }
            c.setHidden(!visible);
            owner_.targets_.changed();
            return {};
        }
        std::string_view pulse(const Target& t, float amplitude, float seconds) override { return owner_.innerTargets_->pulse(t, amplitude, seconds); }
        std::string_view move(const Target& t, const Target& to) override { return owner_.innerTargets_->move(t, to); }

    private:
        SceneBeasts& owner_;
    };

    struct Loaded {
        Habitat habitat;
        std::vector<std::string> hosts;
        Json transport;
        PerceivedSources sources;
    };

    std::string_view creatureKey(std::size_t i) {
        const auto& id = habitat_.id(i);
        std::string_view who = id;
        std::string_view origin = occurrenceId_;
        if (const auto it = transport_.find(id); it != transport_.end()) {
            who = it->at("autor").get_ref<const std::string&>();
            const auto& saved = it->at("origem");
            if (!saved.is_null()) origin = saved.get_ref<const std::string&>();
        }
        if (occurrence_ && origin.empty()) return {};
        keyScratch_.assign(origin.empty() ? "criatura/livre/" : "criatura/ocorrencia/");
        if (!origin.empty()) keyScratch_.append(origin).push_back('/');
        keyScratch_.append(who);
        return keyScratch_;
    }
    int sourceToken(std::string_view prefix, std::string_view id) {
        keyScratch_.assign(prefix);
        keyScratch_.append(id);
        return sources_.intern(keyScratch_);
    }
    void savePerceivedSources(Json& out) const {
        Json names = Json::array(), individuals = Json::object();
        std::map<int,std::size_t> dense;
        std::vector<int> refs;
        for (std::size_t i = 0; i < initialHosts_.size(); ++i) {
            const auto& who = habitat_.id(i);
            if (transport_.contains(who)) continue; // A associação externa não usa a cápsula.
            habitat_.creature(i).perceivedSources(refs);
            if (std::ranges::all_of(refs,[](int id) { return id < 0; })) continue;
            auto& ids = individuals[who] = Json::array();
            for (const int id : refs) {
                if (id < 0) { ids.push_back(nullptr); continue; }
                const auto [it, inserted] = dense.try_emplace(id,names.size());
                if (inserted) names.push_back(sources_.spelling(id));
                ids.push_back(it->second);
            }
        }
        if (!individuals.empty())
            out["fontes_percebidas"] = {{"formato",1},{"fontes",std::move(names)},{"individuos",std::move(individuals)}};
    }
    void readPerceivedSources(const Json& saved, Loaded& out) const {
        const auto bad = [](const char* reason) {
            throw std::invalid_argument(std::string("criaturas.fontes_percebidas: ")+reason);
        };
        if (!saved.is_object() || saved.size() != 3 || !saved.contains("formato") ||
            !saved.at("formato").is_number_integer() || saved.at("formato") != 1 || !saved.contains("fontes") ||
            !saved.at("fontes").is_array() || saved.at("fontes").empty() || !saved.contains("individuos") ||
            !saved.at("individuos").is_object() || saved.at("individuos").empty()) bad("tabela inválida");
        const auto& names = saved.at("fontes");
        std::size_t expected = 0;
        for (const auto& name : names) {
            if (!name.is_string()) bad("ID de fonte inválido");
            const auto& key = name.get_ref<const std::string&>();
            if (!sourceKey(key)) bad("ID de fonte inválido");
            if (std::size_t(out.sources.intern(key)) != expected++) bad("ID de fonte repetido");
        }
        std::vector<std::uint8_t> used(names.size());
        std::vector<int> refs;
        for (const auto& [who, ids] : saved.at("individuos").items()) {
            std::size_t i = 0;
            while (i < initialHosts_.size() && out.habitat.id(i) != who) ++i;
            if (i == initialHosts_.size() || out.transport.contains(who) || !ids.is_array()) bad("indivíduo inválido");
            refs.clear();
            bool any = false;
            for (const auto& id : ids) {
                if (id.is_null()) { refs.push_back(-1); continue; }
                if (!id.is_number_unsigned() || id >= names.size()) bad("índice de fonte inválido");
                const auto n = id.get<std::size_t>();
                used[n] = 1;
                any = true;
                refs.push_back(int(n));
            }
            if (!any) bad("indivíduo sem fonte");
            out.habitat.creature(i).restorePerceivedSources(refs);
        }
        if (std::ranges::find(used,std::uint8_t{}) != used.end()) bad("fonte sem referência");
    }

    Loaded readState(const Json& in) const {
        Loaded out{habitat_.layout(initialHosts_.size()),initialHosts_,Json::object(),{}};
        const auto bad = [] { throw std::invalid_argument("a parte de criaturas transportadas não corresponde ao habitat"); };
        if (in.is_null()) {
            out.habitat.restore(initialSnapshot_,view_.origin);
            return out;
        }
        if (!in.is_object() || (!in.contains("habitat") && (!out.hosts.empty() || !in.contains("transportadas")))) bad();
        Json base = in.contains("habitat") ? in.at("habitat") : initialSnapshot_;
        if (in.contains("transportadas")) {
            out.transport = in.at("transportadas");
            if (!out.transport.is_object()) bad();
        }
        out.hosts.assign(initialHosts_.size(),{});
        if (in.contains("hospedeiros")) {
            if (!in.at("hospedeiros").is_object()) bad();
            for (const auto& [cid,value] : in.at("hospedeiros").items()) {
                const auto id = value.is_string() ? std::string_view(value.get_ref<const std::string&>()) : std::string_view{};
                const bool npc = !id.empty() && std::ranges::any_of(player_.house().things, [&](const Thing& actor) {
                    return actor.kind == Target::Kind::Npc && (actor.id == id ||
                           (actor.id.ends_with(id) && actor.id[actor.id.size() - id.size() - 1] == '/'));
                });
                const size_t i = findById(cid);
                if (i >= out.hosts.size() || (!npc && id != "jogador") || out.transport.contains(cid)) bad();
                out.hosts[i] = id;
            }
        }
        for (const auto& [id,record] : out.transport.items()) {
            const auto& from = record.at("origem");
            if (!from.is_null() && !from.is_string()) bad();
            const auto& author = record.at("autor").get_ref<const std::string&>();
            if (author.empty() || author.contains('/')) bad();
            const bool native = id == author;
            if (!native && (from.is_null() || id != from.get_ref<const std::string&>()+"/"+author)) bad();
            const bool away = record.value("ausente",false);
            const bool carried = record.at("carregada").get<bool>();
            const auto& capsule = record.at("capsula");
            const auto& body = capsule.at("estado");
            if (body.at("individuo") != author || body.value("escondida",false) != carried ||
                (away && (carried || !native))) bad();
            if (native) {
                auto& list = base.at("lista");
                auto found = std::ranges::find_if(list,[&](const Json& entry) { return entry.at("id") == id; });
                if (found == list.end() || found->at("conteudo") != capsule.at("conteudo")) bad();
                if (away) (*found)["estado"]["escondida"] = true;
                else {
                    *found = capsule;
                    (*found)["id"] = id;
                }
            }
        }
        out.habitat.restore(base,view_.origin);
        for (const auto& [id,record] : out.transport.items()) {
            const auto& author = record.at("autor").get_ref<const std::string&>();
            if (id == author) continue;
            auto member = catalog_ ? catalog_(record.at("origem").get_ref<const std::string&>(),author) : std::nullopt;
            if (!member) throw std::invalid_argument("a espécie ou o exemplar transportado não está disponível no catálogo autorizado");
            const size_t i = out.habitat.appendMember(*member,id,record.at("capsula"),view_.origin);
            const auto at = view_.origin.toGlobal(LocalPoint{out.habitat.creature(i).feet()}).value;
            if (!snapshot::worldPoint(at,player_.house().heightGrid.get())) bad();
            out.hosts.emplace_back();
        }
        if (const auto found = in.find("fontes_percebidas"); found != in.end()) readPerceivedSources(*found,out);
        return out;
    }

    size_t findById(std::string_view id) const {
        for (size_t i = 0; i < habitat_.size(); ++i)
            if (habitat_.id(i) == id) return i;
        return habitat_.size();
    }

    size_t creatureAt(const Target& t, std::string& error) const {
        if (t.kind == Target::Kind::Creature && t.serial == 0) {
            if (t.index < habitat_.size()) return t.index;
            if (occurrence_ && innerTargets_ && !innerTargets_->about(t).id.empty()) return habitat_.size();
        }
        error = "o alvo não é uma criatura. Escolha uma criatura da cena.";
        return habitat_.size();
    }

    Target targetOf(int presence, glm::vec3 point) const {
        if (presence == 0 && innerTargets_) return innerTargets_->player();
        if (presence >= kFirstFoodPresence && presence < Habitat::firstCreature && innerTargets_) {
            const auto& things = player_.house().things;
            const size_t idx = size_t(presence - kFirstFoodPresence);
            if (idx < things.size()) {
                if (const auto found = innerTargets_->named(things[idx].id)) return *found;
            }
        } else if (presence >= kFirstNpcPresence && presence < Habitat::firstCreature && innerTargets_) {
            const size_t idx = size_t(presence - kFirstNpcPresence);
            const auto& npcs = player_.house().npcs;
            if (idx < npcs.size()) {
                if (const auto found = innerTargets_->named(npcs[idx].id)) return *found;
            }
        }
        if (presence >= Habitat::firstCreature) {
            const size_t ci = size_t(presence - Habitat::firstCreature);
            if (ci < habitat_.size()) return {Target::Kind::Creature, uint32_t(ci), 0};
        }
        return {Target::Kind::Point, 0, 0, point, {0, 1, 0}};
    }

    void emitDid(size_t i, std::string_view what, const Target& target, double value, std::string_view name, std::optional<glm::vec3> at = {}) {
        const Target self{Target::Kind::Creature, uint32_t(i), 0};
        Signal signal;
        signal.event = didEvent_;
        signal.filter = what;
        signal.about = self;
        signal.out[0].target = self;
        signal.out[1].target = target;
        signal.out[2].number = value;
        signal.out[3].text = name;
        signal.out[4].target = {.kind = Target::Kind::Point, .point = at.value_or(habitat_.creature(i).feet())};
        systems_.signals.push(signal);
    }

    // O que as criaturas já percebem não é notícia.
    void rememberPercepts() {
        for (size_t i = 0; i < habitat_.size(); ++i) {
            seenPercepts_[i].clear();
            for (const auto& p : habitat_.creature(i).percepts()) seenPercepts_[i].push_back(seenPercept(p, kForget));
        }
    }

    // Um lugar livre em volta de `host` para a criatura sair, de preferência para onde ela olha.
    glm::vec3 beside(glm::vec3 host, const Creature& c) const {
        const auto& model = c.species().model;
        const glm::vec3 middle = host + glm::vec3(0, std::max(model.height * .5f, model.radius + .03f), 0);
        glm::vec3 best = host;
        float farthest = 0;
        for (const int turn : {0, 1, -1, 2, -2, 3, -3, 4}) {
            const float yaw = c.yaw() + float(turn) * std::numbers::pi_v<float> * .25f;
            const glm::vec3 way{std::sin(yaw), 0, std::cos(yaw)};
            const float open = std::min(kStepOut, player_.sweep(middle, way, kStepOut, model.radius).distance);
            const auto floor = player_.ground(host + way * open);
            if (open <= farthest || !floor || std::abs(*floor - host.y) > .3f) continue;
            farthest = open;
            best = {host.x + way.x * open, *floor, host.z + way.z * open};
            if (open >= kStepOut) break;
        }
        return best;
    }

    // Morto na planta ou pelas regras da partida.
    bool dead(const PlacedActor& npc, std::optional<Target> target = std::nullopt) const {
        if (npc.motion == ResidentMotion::Die) return true;
        if (!systems_.people || !innerTargets_) return false;
        if (!target) target = innerTargets_->named(npc.id);
        const auto state = target ? systems_.people->state(*target) : std::nullopt;
        return state && state->condition == Condition::Dead;
    }

    // Quanto a ferida de alguém cheira. O curativo abafa, mas não apaga.
    float bloodOn(const Target& who) const {
        const auto state = systems_.people ? systems_.people->state(who) : std::nullopt;
        if (!state || state->condition == Condition::Healthy || state->condition == Condition::Dead) return 0;
        const float open = state->condition == Condition::Critical ? 1.f : .5f;
        return state->dressed ? .4f * open : open;
    }

    void emitCreatureEvents(size_t i) {
        Creature& c = habitat_.creature(i);
        for (const auto& ev : c.events()) handleEvent(i, ev);
        c.clearEvents();
    }

    void handleEvent(size_t i, const CreatureEvent& ev) {
        const Creature& c = habitat_.creature(i);
        const Species& s = c.species();
        const auto skillId = [&](int idx) -> std::string_view {
            return idx >= 0 && idx < int(s.skills.size()) ? std::string_view(s.skills[idx].id) : std::string_view{};
        };
        const Target point{Target::Kind::Point, 0, 0, ev.point, {0, 1, 0}};
        switch (ev.kind) {
        case CreatureEvent::Kind::Noise:
            if (ev.up != glm::vec3(0) && !s.bodiless && (!occurrence_ || systems_.clock->pace() == 1))
                audio_.tread(ev.point, ev.up, ev.amount, s.model.height);
            break;
        case CreatureEvent::Kind::Warning:
            emitDid(i, "vai atacar", targetOf(ev.presence, ev.point), 0.0, skillId(ev.skill));
            break;
        case CreatureEvent::Kind::Contact:
            if (ev.presence >= 0) emitDid(i, "acertou", targetOf(ev.presence, ev.point), ev.amount, skillId(ev.skill), ev.point);
            else emitDid(i, "bateu na casa", {.kind = Target::Kind::Point, .point = ev.point}, ev.destruction, skillId(ev.skill));
            break;
        case CreatureEvent::Kind::Lost: {
            std::string_view name;
            if (ev.part >= 0 && ev.part < int(s.parts.size())) name = s.parts[ev.part].id;
            else if (ev.stage >= 0 && ev.stage < int(s.stages.size())) name = s.stages[ev.stage].id;
            emitDid(i, "perdeu parte", point, 0.0, name);
            if (ev.part >= 0 && s.parts[ev.part].detaches) {
                const glm::vec3 at = c.feet() + glm::vec3(0, .5f * s.model.height, 0);
                audio_.play("creature_feed", at, .9f, .75f);
                audio_.play("beast_roar", at, 1.f, std::clamp(2.1f / s.model.height, .7f, 1.6f));
            }
            break;
        }
        case CreatureEvent::Kind::Mutation:
            if (ev.amount > 0) {
                std::string_view name;
                if (ev.mutation >= 0 && ev.mutation < int(s.mutations.size())) {
                    const auto& m = s.mutations[ev.mutation];
                    name = m.form >= 0 && m.form < int(s.forms.size()) ? std::string_view(s.forms[m.form].id)
                                                                       : std::string_view(m.id);
                }
                emitDid(i, "mudou de forma", point, 1.0, name);
            }
            break;
        case CreatureEvent::Kind::Stage:
            if (ev.amount > 0 && ev.stage >= 0 && ev.stage < int(s.stages.size()))
                emitDid(i, "mudou de forma", point, 1.0, s.stages[ev.stage].id);
            break;
        case CreatureEvent::Kind::Feed: {
            std::string_view foodName;
            for (const auto& one : crowd_) {
                if (one.id == ev.presence) {
                    foodName = one.food;
                    break;
                }
            }
            emitDid(i, "quer comer", targetOf(ev.presence, ev.point), 0.0, foodName);
            break;
        }
        case CreatureEvent::Kind::Trace:
            emitDid(i, "deixou rastro", point, 0.0, skillId(ev.skill));
            break;
        case CreatureEvent::Kind::Death:
            hosts_[i].clear();
            habitat_.setHost(i, {});
            emitDid(i, "morreu", point, 0.0, s.id);
            break;
        default:
            break;
        }
    }

    Systems& systems_;
    Exploration& player_;
    SceneTargets& targets_;
    Acoustics& acoustics_;
    Audio& audio_;
    View& view_;
    Actors* const actors_;
    Targets* innerTargets_ = nullptr;
    TargetBridge bridge_;
    const bool occurrence_;
    const std::string occurrenceId_;
    Habitat habitat_;
    PerceivedSources sources_;
    std::vector<int> frameTokens_;
    std::string keyScratch_;
    Json initialSnapshot_;
    TransportCatalog catalog_;
    Json transport_ = Json::object();
    using Prepared = std::pair<size_t, std::shared_ptr<ragdoll::Placement>>;
    std::vector<std::string> pieces_;                 // Ids das peças arrancadas neste quadro, por criatura e parte.
    std::vector<std::vector<std::string_view>> shed_; // Por criatura, as partes fora do corpo; só com peças na cena.
    std::vector<Prepared> unloaded_; // Entregas à próxima atualização física, ainda fora da lista de quedas.
    std::vector<std::string> hosts_, initialHosts_;
    std::vector<Inhabitant> crowd_;
    std::vector<Noise> noises_;
    std::vector<std::string> helpSources_;
    std::vector<const Percept*> helpPercepts_;
    bool forages_ = false; // Alguma espécie da cena procura comida na rotina.
    std::vector<std::vector<SeenPercept>> seenPercepts_;
    uint32_t lastShifted_ = 0;
    glm::vec3 lastPlayerFeet_{};
    double lastPlayed_{};
    EventId didEvent_{}, sensedEvent_{};
};

} // namespace

std::unique_ptr<Domain> openBeasts(const SceneStage& stage) {
    auto beasts = std::make_unique<SceneBeasts>(stage);
    stage.systems.beasts = beasts.get();
    return beasts;
}

void beastsBeings(const Beasts& beasts, std::vector<Being>& out) {
    static_cast<const SceneBeasts&>(beasts).fillBeings(out);
}

Habitat* beastsHabitat(Beasts& beasts) {
    return &static_cast<SceneBeasts&>(beasts).habitat();
}

const Habitat* beastsHabitat(const Beasts& beasts) {
    return &static_cast<const SceneBeasts&>(beasts).habitat();
}

std::string_view beastsPresence(const Beasts& beasts, int presence) {
    return static_cast<const SceneBeasts&>(beasts).presence(presence);
}

void beastsDowned(Beasts& beasts, std::vector<Downed>& out) {
    static_cast<SceneBeasts&>(beasts).fillDowned(out);
}
void beastsPieces(const Beasts& beasts, std::vector<CreaturePose>& out) {
    static_cast<const SceneBeasts&>(beasts).fillPieces(out);
}

bool beastsLay(Beasts& beasts, std::string_view id, glm::vec3 feet) {
    return static_cast<SceneBeasts&>(beasts).lay(id, feet);
}

} // namespace venn
