#include "case.hpp"
#include "acoustics.hpp"
#include "audio.hpp"
#include "blueprint.hpp"
#include "renderer.hpp"
#include <glm/geometric.hpp>
#include <glm/gtc/quaternion.hpp>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <stdexcept>

// As criaturas do manifesto na partida: quem elas percebem e o que fazem a cada um.
namespace venn {
namespace {
using Json = nlohmann::json;
using glm::vec3;
constexpr float stepSeconds = .1f;    // Maior passo das criaturas com o relógio acelerado.
constexpr float longestLeap = 24;     // Acima disso o relógio saltou: elas não viveram o intervalo.
constexpr float painSeconds = 1.2f;
constexpr float openWound = .75f;     // Dano a partir do qual o golpe perfura.
constexpr float noticed = 12;         // Metros em que o jogador ainda lê o que ela faz.
constexpr float personHeight = 1.7f, personRadius = .25f;
constexpr float hurry = 3.2f;         // m/s com o esforço no máximo.
constexpr float followThrough = .75f; // Até onde o golpe segue além do corpo: atravessa quem está na frente.
constexpr float shoulder = 1.2f;      // Folga do rombo sobre o corpo de quem bate: a borda recua até 14%.
constexpr float smallestHole = .2f, largestHole = 1.5f; // Metros; o máximo de damage.py.

constexpr float clawForce = 110.f, leastForce = 40.f; // N·s de um golpe de criatura, pelo dano dele.
constexpr float lyingHeight = .45f;   // Metros de um corpo caído acima do piso.
constexpr int blowFrames = 2;         // O golpe de um quadro só fere o morador no seguinte.

[[noreturn]] void broken(const std::string& reason) { throw std::runtime_error(reason); }
} // namespace

bool Case::claims(std::string_view id) const {
    return spec_.embodies(id) ||
           std::ranges::any_of(victims_,[&](const Victim& v) { return v.wound >= 1 && v.id == id; });
}

std::string_view Case::bodyId(int slot) const {
    return slot == Parasite && spec_.parasite ? std::string_view(spec_.parasite->id) : residentIds[size_t(slot)];
}

void Case::blow(std::string_view id, vec3 point, vec3 direction, float force) {
    const float length = glm::length(direction);
    if (!(length > 1e-4f)) return;
    std::erase_if(blows_,[&](const Blow& b) { return b.id == id; });
    blows_.push_back({std::string(id),{point,direction/length,force}});
}

std::span<const Downed> Case::downed(Exploration& player) {
    downed_.clear();
    if (vennCast()) for (int i = 0; i < ActorCount; ++i) {
        const auto& actor = state.actors[i];
        if (!actor.visible) continue;
        if (i < Parasite && (state.carried == i || state.support[i] >= 0)) continue;
        if (actor.alive && (i == Parasite || state.physical[i] != Physical::Critical)) continue;
        downed_.push_back({.id = bodyId(i),.model = bodyId(i),.feet = actor.feet,
                           .orientation = glm::angleAxis(actor.yaw,vec3(0,1,0))});
    }
    for (const auto& victim : victims_) if (victim.wound >= 1)
        downed_.push_back({.id = victim.id,.model = victim.body.modelId,.feet = victim.body.feet,
                           .orientation = glm::angleAxis(victim.body.yaw,vec3(0,1,0))});
    for (size_t i = 0; i < creatures.size(); ++i) {
        const auto& c = creatures.creature(i);
        if (!c.alive() && c.manifested() && !c.species().bodiless)
            downed_.push_back({.id = creatures.id(i),.model = c.species().id,.feet = c.feet(),.orientation = c.orientation()});
    }
    for (const auto& npc : player.downed()) if (!claims(npc.id)) downed_.push_back(npc);
    for (auto& body : downed_) {
        body.resting |= rested_;
        if (const auto hit = std::ranges::find(blows_,body.id,&Blow::id); hit != blows_.end()) body.hit = hit->impulse;
    }
    rested_ = false;
    std::erase_if(blows_,[](Blow& b) { return ++b.frames >= blowFrames; });
    return downed_;
}

void Case::lay(Exploration& player, std::string_view id, vec3 feet) {
    if (vennCast()) for (int i = 0; i < ActorCount; ++i) if (bodyId(i) == id) {
        state.actors[i].feet = feet;
        return;
    }
    if (const auto victim = std::ranges::find(victims_,id,&Victim::id); victim != victims_.end() && victim->wound >= 1) {
        victim->body.feet = feet;
        return;
    }
    for (size_t i = 0; i < creatures.size(); ++i) if (creatures.id(i) == id) {
        creatures.creature(i).lay(feet);
        return;
    }
    player.lay(id,feet);
}

void Case::dress() {
    for (int i = 0; i < Parasite; ++i) {
        auto& marks = castMarks_[i] = consequences_.marks(i);
        // O morador do elenco leva também as marcas postas no NPC que ele encarna.
        for (const auto& npc : room_.npcs)
            if (spec_.embodies(npc.id) && npc.id.ends_with(residentIds[i]))
                for (const auto& mark : npc.marks) marks.add(mark);
        state.actors[i].marks = marks;
    }
    auto& bug = castMarks_[Parasite];
    bug.clear();
    if (parasiteHits_ > 0) {
        bug.add({.kind = MarkKind::Wound, .species = "manto", .amount = parasiteHits_ > 1 ? .55f : .25f});
        // Só o tiro no nódulo mata no primeiro acerto; a outra morte assim é a do hospedeiro.
        if (parasiteHits_ == 1 && !state.actors[Parasite].alive && consequences_.link() != P06Link::HostLost)
            bug.add({.kind = MarkKind::Wound, .species = "nodulo"});
    }
    state.actors[Parasite].marks = bug;
}

std::span<const PlacedActor> Case::people(Exploration& player) {
    const auto standing = player.npcs();
    if (victims_.empty()) return standing;
    people_.assign(standing.begin(),standing.end());
    for (auto& victim : victims_) {
        const bool dead = victim.wound >= 1;
        const float harm = std::clamp(victim.wound,.4f,1.f), age = dead ? std::min(victim.body.seconds/300,1.f) : 0.f;
        victim.marks.clear();
        for (const auto& hurt : {Hurt{.part = BodyPart::RightForearm,.side = BodySide::Right,.along = .55f,.size = harm,.amount = harm,.blood = harm,.age = age},
                                 Hurt{.part = BodyPart::Torso,.along = .72f,.size = harm,.amount = harm,.blood = harm,.age = age}}) {
            if (hurt.part == BodyPart::Torso && victim.wound < .5f) break;
            victim.marks.add(lesion(hurt));
            victim.marks.add(bleeding(hurt));
        }
        for (const auto& mark : player.marks(*std::ranges::find(room_.npcs,victim.id,&PlacedActor::id))) victim.marks.add(mark);
        victim.body.marks = victim.marks;
        if (dead) {
            people_.push_back(victim.body);
            continue;
        }
        const auto person = std::ranges::find(people_,victim.id,&PlacedActor::id);
        if (person == people_.end()) continue;
        person->marks = victim.marks;
        if (person->walking || victim.pain <= 0) continue;
        person->motion = ResidentMotion::Pain;
        person->seconds = painSeconds-victim.pain;
    }
    return people_;
}

bool Case::sees(const View& view, const Creature& creature, float reach) const {
    if (!creature.manifested()) return false;
    const vec3 point = creature.center(), way = point-view.eye;
    const float distance = glm::length(way);
    return distance <= reach && glm::dot(view.forward,way) >= .73f*distance && visible(room_,view,view.eye,point);
}

std::string Case::presenceName(int presence) const {
    if (presence < 0) return {};
    if (presence == playerPresence) return "player";
    if (presence >= Habitat::firstCreature) return creatures.id(size_t(presence-Habitat::firstCreature));
    if (presence >= npcPresence) return room_.npcs.at(size_t(presence-npcPresence)).id;
    return residentIds.at(size_t(presence-residentPresence));
}

void Case::advanceCreatures(Exploration& player, const View& view, const Acoustics& acoustics, float passed) {
    for (auto& victim : victims_) {
        victim.pain = std::max(0.f,victim.pain-passed);
        if (victim.wound >= 1) victim.body.seconds += passed;
    }
    if (creatures.empty() || !(passed > 0)) {
        noises_.clear();
        return;
    }
    crowd_.clear();
    if (!state.baneAway) {
        const vec3 feet = player.feet();
        crowd_.push_back({.id = playerPresence,.name = {},.feet = feet,.height = std::max(.6f,view.eye.y-feet.y+.1f),
                          .radius = personRadius,.speed = hurry*player.effort,.effort = 1-clinic_.stamina(),
                          .torch = view.flashlight});
    }
    if (vennCast()) for (int i = 0; i < Parasite; ++i) {
        const auto& actor = state.actors[i];
        if (actor.visible) crowd_.push_back({.id = residentPresence+i,.name = residentIds[i],.feet = actor.feet,
            .height = lying(i) ? lyingHeight : personHeight,.radius = personRadius,.speed = actor.speed,.voice = float(state.speaking == i),
            .alive = actor.alive});
    }
    const auto persons = people(player);
    for (const auto& person : persons) {
        const auto index = std::ranges::find(room_.npcs,person.id,&PlacedActor::id)-room_.npcs.begin();
        const bool dead = person.motion == ResidentMotion::Die && claims(person.id);
        crowd_.push_back({.id = npcPresence+int(index),.name = person.id,.feet = person.feet,
            .height = fallen_ && fallen_->hips(person.id) ? lyingHeight : personHeight,
            .radius = personRadius,.speed = person.walking ? NpcState::defaultSpeed : 0.f,.voice = person.talk,
            .alive = !dead});
    }
    if (std::floor(state.elapsed) != std::floor(state.elapsed-passed))
        for (const vec3 speaker : speakers_) noises_.push_back({speaker,1.f});

    passed = std::min(passed,longestLeap);
    const int steps = std::max(1,int(std::ceil(passed/stepSeconds)));
    const RoomLight light(room_,view);
    for (int i = 0; i < steps; ++i) {
        creatures.advance({room_,view,&acoustics,light,crowd_,noises_},passed/float(steps));
        noises_.clear();
        // Um ataque ao jogador devolve a ele o tempo normal, em vez de se resolver dentro do salto.
        if (heedCreatures(player,view,persons) && watch_) {
            watch_ = false;
            speed_ = 0;
            break;
        }
    }
}

void Case::batter(const Exploration& house, const Creature& creature, const CreatureEvent& event) {
    if (event.destruction <= 0 || size_t(std::ranges::count(impacts,true,&Impact::creature)) >= breachLimit) return;
    const auto& model = creature.species().model;
    const vec3 from = creature.center();
    // Quem é atingido fica entre os dois pontos do contato; aí vale para onde ela encara.
    const vec3 way = event.presence < 0 ? event.point-from : creature.orientation()*vec3(0,0,1);
    const float length = glm::length(way);
    if (!(length > 1e-4f)) return;
    const vec3 direction = way/length;
    // O centro do corpo pode passar ao lado do que o corpo inteiro acerta.
    for (const float radius : {0.f,.9f*std::min(model.radius,.5f*model.height)}) {
        const auto hit = house.sweep(from,direction,model.radius+followThrough,radius);
        const vec3 contact = from+direction*hit.distance-hit.normal*(radius+.015f);
        if (!structural(contact)) continue;
        // Numa parede ao alcance do piso, o rombo desce até ele para dar passagem a quem o abriu.
        float half = .5f*model.height;
        const auto* zone = room_.zone(contact);
        if (const float low = zone ? contact.y-zone->floor : model.height*2; std::abs(hit.normal.y) < .5f && low <= 1.5f*model.height)
            half = std::max(low,model.height-low);
        const float hole = std::clamp(shoulder*std::hypot(model.radius,half),smallestHole,largestHole);
        // Bater de novo no mesmo trecho não abre outro rombo.
        const bool open = std::ranges::any_of(impacts,[&](const Impact& past) {
            return past.destruction >= uint32_t(event.destruction) && glm::distance(past.point,contact) < hole;
        });
        if (!open) impacts.push_back({contact,uint32_t(event.destruction),uint32_t(std::lround(100*hole)),true,hit.normal});
        return;
    }
}

bool Case::heedCreatures(const Exploration& house, const View& view, std::span<const PlacedActor> persons) {
    using Kind = CreatureEvent::Kind;
    bool urgent = false;
    for (const auto& [index,event] : creatures.events()) {
        const auto& creature = creatures.creature(size_t(index));
        const auto& species = creature.species();
        const auto tell = [&](const std::string& what) {
            if (!sees(view,creature,noticed)) return;
            feedback_ = species.name+" "+what;
            feedbackHold_ = 4.f;
        };
        const bool player = event.presence == playerPresence;
        switch (event.kind) {
        case Kind::Noise:
            // Com o relógio acelerado os passos de um quadro se amontoariam.
            if (event.up != vec3(0) && !species.bodiless && (!watch_ || speed_ == 0))
                audio_->tread(event.point,event.up,event.amount,species.model.height);
            break;
        case Kind::Warning:
            urgent |= player;
            if (player) tell("vai atacar!");
            break;
        case Kind::Contact: {
            batter(house,creature,event);
            // Quem é atingido está à frente dela.
            if (event.presence >= 0 && !player)
                blow(presenceName(event.presence),event.point,creature.orientation()*vec3(0,0,1),
                     std::max(leastForce,clawForce*std::min(1.f,event.amount)));
            if (event.presence < 0 || event.presence >= Habitat::firstCreature) break;
            if (event.presence < npcPresence) {
                urgent |= player;
                if (state.hitCount < state.hits.size())
                    state.hits[state.hitCount++] = {event.point,player ? -1 : event.presence-residentPresence,
                                                    Cause::Creature,event.amount >= openWound};
                if (player) {
                    feedback_ = species.name+" atingiu você.";
                    feedbackHold_ = 2.f;
                }
                break;
            }
            const auto& placed = room_.npcs[size_t(event.presence-npcPresence)];
            auto victim = std::ranges::find(victims_,placed.id,&Victim::id);
            if (victim == victims_.end()) victim = victims_.insert(victim,Victim{.id = placed.id});
            if (victim->wound >= 1) break;
            victim->wound += event.amount;
            victim->pain = painSeconds;
            if (victim->wound >= 1) {
                victim->body = *std::ranges::find(persons,placed.id,&PlacedActor::id);
                victim->body.motion = ResidentMotion::Die;
                victim->body.seconds = victim->body.talk = 0;
                victim->body.walking = false;
            }
            break;
        }
        case Kind::Lost:
            if (event.part >= 0) tell("perdeu "+species.parts[size_t(event.part)].name+".");
            break;
        case Kind::Mutation: tell(event.amount > 0 ? "mudou de forma." : "começou a mudar de forma."); break;
        case Kind::Death: tell("morreu."); break;
        default: break;
        }
    }
    return urgent;
}

void Case::saveCreatures(Json& document) const {
    if (!creatures.empty()) {
        Json& out = document["criaturas"];
        creatures.save(out["estado"]);
        out["feridos"] = Json::array();
        for (const auto& v : victims_)
            out["feridos"].push_back({{"id",v.id},{"ferida",v.wound},{"dor",v.pain},{"tempo",v.body.seconds},
                                      {"pes",{v.body.feet.x,v.body.feet.y,v.body.feet.z}},{"direcao",v.body.yaw}});
    }
    // Os pontos estão em `impactos`, na ordem entre os tiros; aqui fica o que os distingue de um tiro.
    for (size_t i = 0; i < impacts.size(); ++i) {
        const auto& hit = impacts[i];
        if (!hit.creature && hit.destruction == Impact{}.destruction && hit.centimeters == Impact{}.centimeters) continue;
        auto& saved = document["criaturas"]["rombos"].emplace_back(Json{{"impacto",i},{"pd",hit.destruction},{"centimetros",hit.centimeters}});
        if (!hit.creature) saved["jogador"] = true;
    }
}

void Case::loadCreatures(const Json& in) {
    if (!creatures.empty() || in.contains("estado")) { // Uma regra também rompe casa sem criatura.
        creatures.restore(in.at("estado"));
        for (const auto& item : in.at("feridos")) {
            const auto id = item.at("id").get<std::string>();
            const auto placed = std::ranges::find(room_.npcs,id,&PlacedActor::id);
            if (placed == room_.npcs.end()) broken("o personagem \""+id+"\" não está mais nesta ocorrência");
            const auto number = [&](const Json& value) {
                const float read = value.get<float>();
                if (!std::isfinite(read)) broken("ferimento inválido em \""+id+"\"");
                return read;
            };
            Victim v{id,number(item.at("ferida")),number(item.at("dor")),*placed};
            const auto& feet = item.at("pes");
            v.body.feet = {number(feet.at(0)),number(feet.at(1)),number(feet.at(2))};
            v.body.yaw = number(item.at("direcao"));
            v.body.seconds = number(item.at("tempo"));
            v.body.motion = ResidentMotion::Die;
            v.body.walking = false;
            v.body.talk = 0;
            victims_.push_back(std::move(v));
        }
    }
    // Sem o campo, só tiros tinham rompido a casa.
    if (const auto breaches = in.find("rombos"); breaches != in.end()) for (const auto& item : *breaches) {
        const auto index = item.at("impacto").get<size_t>();
        const auto destruction = item.at("pd").get<int64_t>(), centimeters = item.at("centimetros").get<int64_t>();
        if (index >= impacts.size() || impacts[index].creature || destruction < 1 || destruction > 5 ||
            centimeters < 100*smallestHole || centimeters > 100*largestHole) broken("rombo inválido");
        impacts[index] = {impacts[index].point,uint32_t(destruction),uint32_t(centimeters),!item.value("jogador",false)};
    }
}
} // namespace venn
