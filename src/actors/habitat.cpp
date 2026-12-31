#include "habitat.hpp"
#include "../render/renderer.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cassert>
#include <cmath>
#include <stdexcept>

namespace venn {
namespace {
using Json = nlohmann::json;
using glm::vec2;
using glm::vec3;
constexpr float briskly = 3.2f; // m/s em que passo e deslocamento de ar chegam ao máximo.
constexpr float sky = 30;       // Altura livre que conta como céu aberto.
constexpr vec3 bodySize{.15f,.2f,.15f}; // Menor alvo que um tiro distingue.

// O que um corpo faz agora e os sentidos podem captar.
struct Signals {
    float speed, effort, voice, mass, lit;
    bool torch, alive, physical;
    float blood = 0;
};
auto emissionsOf(const Signals& s) {
    const float pace = std::min(1.f,s.speed/briskly)*s.mass;
    const float body = s.physical, living = s.alive ? body : 0.f, mind = s.alive;
    return std::array{
        Emission{Sense::Sight,body*(s.torch ? 1.f : s.lit)},
        Emission{Sense::Hearing,std::max(.55f*pace,.65f*s.voice)},
        Emission{Sense::Smell,body*(s.alive ? .5f+.5f*s.blood : .7f)},
        Emission{Sense::Vibration,pace},
        Emission{Sense::Temperature,living*(.6f+.2f*s.effort)},
        Emission{Sense::ElectricField,std::max(.3f*living,s.torch ? .6f : 0.f)},
        Emission{Sense::Breathing,living*(.3f+.5f*s.effort)},
        Emission{Sense::Heartbeat,living*(.3f+.6f*s.effort)},
        Emission{Sense::Air,body*std::min(1.f,s.speed/briskly)},
        Emission{Sense::Emotions,mind*(.35f+.5f*s.effort)},
        Emission{Sense::Thoughts,mind*.5f},
    };
}
// Os telhados não têm corpo: dentro de um cômodo não há céu.
bool open(const Room& room, const View& view, vec3 p) {
    return !room.zone(p) && visible(room,view,p,p+vec3(0,sky,0));
}

[[noreturn]] void broken(const std::string& reason) { throw std::runtime_error(reason); }
const Json& field(const Json& in, const char* key) {
    const auto found = in.is_object() ? in.find(key) : in.end();
    if (!in.is_object() || found == in.end()) broken(std::string("estado das criaturas: falta ")+key);
    return *found;
}
const Json& list(const Json& in, const char* key) {
    const Json& found = field(in,key);
    if (!found.is_array()) broken(std::string("estado das criaturas: ")+key+" deve ser lista");
    return found;
}
float number(const Json& in) {
    if (!in.is_number() || !std::isfinite(in.get<float>())) broken("estado das criaturas: número inválido");
    return in.get<float>();
}
} // namespace

float RoomLight::sun(vec3 p) const {
    const float level = (view.daylight.x+.5f*view.daylight.y)*(1-.6f*view.rain);
    return level > .01f && open(room,view,p) ? level : 0.f;
}
float RoomLight::light(vec3 p) const {
    // Mesma queda com a distância das luminárias desenhadas.
    float level = .35f*view.daylight.x+.2f*view.daylight.y+.04f*view.daylight.z;
    for (size_t i = 0; i < room.lights.size() && level < 1; ++i) {
        const auto lamp = room.lights[i], color = room.lightColors[i], cone = room.lightCones[i];
        const vec3 at = room.frame.toLocal(GlobalPoint{glm::dvec3(vec3(lamp))}).value;
        const vec3 way = at-p;
        const float square = glm::dot(way,way), reach = color.w*color.w;
        if (square >= reach || square < 1e-6f) continue;
        const float on = room.lit(view,int(i));
        if (on <= 0) continue;
        const float distance = std::sqrt(square);
        if (glm::dot(vec3(cone),-way/distance) < cone.w) continue;
        const float gain = 1.6f*lamp.w*on*(1-glm::smoothstep(reach*(25.f/49),reach,square))/(.16f+square);
        // A própria luminária não faz sombra em si.
        const float clear = distance-room.lightRadii[i]-.05f;
        if (gain > .02f && (clear <= 0 || visible(room,view,p,p+way*(clear/distance)))) level += gain;
    }
    if (view.flashlight && level < 1) {
        const vec3 from = view.torch ? view.torch->from : view.eye, to = view.torch ? view.torch->to : view.eye+view.forward;
        const vec3 way = p-from;
        const float distance = glm::length(way);
        if (distance < 15 && glm::dot(way,to-from) > .862f*distance*glm::length(to-from) && visible(room,view,from,p))
            level += 1/(1+distance*distance/36);
    }
    // Os faróis do veículo iluminam à frente dele.
    if (view.vehicle.present && view.vehicle.headlights && room.drive && level < 1) {
        const vec3 nose = (room.drive->headlights[0]+room.drive->headlights[1])*.5f;
        const vec3 from = room.frame.toLocal(GlobalPoint{view.vehicle.position+glm::dvec3(view.vehicle.rotation*nose)}).value;
        const vec3 way = p-from;
        const float distance = glm::length(way);
        if (distance < 30 && glm::dot(way,view.vehicle.rotation*vec3(1,0,0)) > .9f*distance && visible(room,view,from,p))
            level += 1/(1+distance*distance/144);
    }
    return std::min(level,1.f);
}

Habitat::Habitat(std::span<const Member> members) {
    creatures.reserve(members.size());
    for (const auto& m : members) {
        if (std::ranges::find(creatures,m.who.id,&Entry::id) != creatures.end())
            broken("criatura \""+m.who.id+"\": identificador repetido");
        creatures.push_back({m.species,m.who.id,m.who.host,{},m.who.position,Creature(*m.species,m.who)});
    }
}

void Habitat::shape(std::string_view species, std::span<const PartBox> boxes) {
    for (auto& entry : creatures) if (entry.species->id == species) entry.boxes.assign(boxes.begin(),boxes.end());
}

void Habitat::collect(int i) {
    auto& body = creatures[i].body;
    for (const auto& event : body.events()) {
        log.push_back({i,event});
        if (event.kind == CreatureEvent::Kind::Noise) sounds.push_back({i,{event.point,event.amount}});
    }
    body.clearEvents();
}

void Habitat::advance(const Scene& scene, float dt) {
    log.clear();
    if (empty() || !(dt > 0)) return;
    if (!terrain) {
        std::vector<vec3> points;
        for (const auto& entry : creatures) points.push_back(entry.home);
        for (const auto& person : scene.inhabitants) points.push_back(person.feet);
        terrain = surroundings(scene.room,points);
        navigator.emplace(*terrain,terrain->low,terrain->high);
    }
    if (std::exchange(stale,false)) navigator->rebuild(scene.room);
    navigator->updateGeometry(scene.view);
    navigator->seal(scene.seals);

    // Todas veem o mesmo instante, seja qual for a ordem delas.
    emissions.clear();
    present.clear();
    const auto lit = [&](vec3 p) {
        return .2f+.8f*std::max(scene.ambient.light(p),scene.ambient.sun(p));
    };
    assert(scene.perceptionTokens.empty() || scene.perceptionTokens.size() == scene.inhabitants.size() + size());
    const auto token = [&](int id) { return scene.perceptionTokens.empty() ? id : scene.perceptionTokens[present.size()]; };
    for (const auto& p : scene.inhabitants) {
        const vec3 center = p.feet+vec3(0,p.height*.5f,0);
        emissions.push_back(emissionsOf({p.alive ? p.speed : 0,p.effort,p.voice,1,lit(center),p.torch,p.alive,true,p.blood}));
        present.push_back({p.id,center,p.radius,{},p.food,token(p.id)});
    }
    for (size_t i = 0; i < size(); ++i) {
        const auto& c = creatures[i].body;
        const auto& model = c.species().model;
        const vec3 center = c.center();
        const bool physical = c.manifested() && !c.species().bodiless;
        emissions.push_back(emissionsOf({physical ? c.speed() : 0,c.strike().phase == Strike::Phase::Idle ? 0.f : 1.f,0,
            std::min(1.f,model.height),c.manifested() ? lit(center) : 0.f,false,c.alive(),c.manifested()}));
        present.push_back({firstCreature+int(i),center,model.radius,{},{},token(firstCreature+int(i))});
    }
    for (size_t i = 0; i < present.size(); ++i) present[i].emits = emissions[i];

    const auto made = std::exchange(sounds,{});
    const size_t people = scene.inhabitants.size();
    for (size_t i = 0; i < size(); ++i) {
        auto& entry = creatures[i];
        if (!entry.host.empty()) for (const auto& person : scene.inhabitants)
            if (!person.alive && (person.name == entry.host || person.name.ends_with("/"+entry.host))) entry.body.hostDied();
        others.assign(present.begin(),present.begin()+std::ptrdiff_t(people));
        for (size_t k = 0; k < size(); ++k)
            if (creatures[k].species->id != entry.species->id) others.push_back(present[people+k]);
        heard.assign(scene.noises.begin(),scene.noises.end());
        for (const auto& sound : made) if (sound.creature != int(i)) heard.push_back(sound.noise);
        entry.body.advance({scene.room,scene.view,*navigator,*terrain,scene.acoustics,scene.ambient,others,heard,scene.weather},dt);
        collect(int(i));
    }
    // Um bote de uma criatura em outra é ferimento de corpo, como o de um tiro.
    const size_t count = log.size();
    for (size_t k = 0; k < count; ++k) {
        const auto event = log[k].event;
        if (event.kind != CreatureEvent::Kind::Contact || event.presence < firstCreature) continue;
        const int victim = event.presence-firstCreature;
        creatures[victim].body.hit(-1,event.amount,Agent::Shot);
        collect(victim);
    }
}

Habitat::Aim Habitat::aim(vec3 origin, vec3 direction, float limit) const {
    Aim nearest{-1,-1,limit};
    for (size_t i = 0; i < size(); ++i) {
        const auto& entry = creatures[i];
        const auto& c = entry.body;
        if (!c.manifested()) continue;
        if (c.laid()) {
            // Caída, as caixas de pé não valem: o corpo ocupa uma caixa baixa em volta de onde parou.
            const float height = c.species().model.height;
            const vec3 size = glm::max(height*vec3(.3f,.28f,.3f),bodySize);
            const float distance = rayBox(origin,direction,c.feet()-vec3(size.x,0,size.z),c.feet()+size,nearest.distance).distance;
            if (distance < nearest.distance) nearest = {int(i),-1,distance};
            continue;
        }
        // No espaço da criatura: apoio na origem, frente em +Z e +Y para fora do apoio.
        const auto local = glm::conjugate(c.orientation());
        const vec3 from = local*(origin-c.feet()), way = local*direction;
        Aim hit{-1,-1,nearest.distance};
        for (const auto& box : entry.boxes) {
            if (!c.wounds().there(box.part) || !c.wounds().attached(box.part)) continue;
            const float distance = rayBox(from,way,box.low,box.high,hit.distance).distance;
            if (distance < hit.distance) hit = {int(i),box.part,distance};
        }
        if (hit.creature < 0) {
            const auto& model = c.species().model;
            const vec3 size = glm::max(vec3(model.radius,model.height,model.radius),bodySize);
            const float distance = rayBox(from,way,vec3(-size.x,0,-size.z),size,hit.distance).distance;
            if (distance >= hit.distance) continue;
            hit = {int(i),-1,distance};
            const vec3 at = from+way*distance;
            float closest = std::numeric_limits<float>::max();
            for (const auto& box : entry.boxes) {
                if (!c.wounds().there(box.part) || !c.wounds().attached(box.part)) continue;
                const float away = norm2(at-glm::clamp(at,box.low,box.high));
                if (away < closest) closest = away, hit.part = box.part;
            }
        }
        nearest = hit;
    }
    return nearest;
}

Json Habitat::saveMember(size_t i, const OriginFrame& frame) const {
    const Entry& entry = creatures[i];
    Json item{{"id",entry.id},{"conteudo",entry.species->content}};
    entry.body.save(item["estado"],frame);
    return item;
}
void Habitat::save(Json& out, const OriginFrame& frame) const {
    out = {{"lista",Json::array()},{"ruidos",Json::array()}};
    for (size_t i = 0; i < size(); ++i) out["lista"].push_back(saveMember(i,frame));
    for (const auto& [creature,noise] : sounds) {
        const auto p = frame.toGlobal(LocalPoint{noise.point}).value;
        out["ruidos"].push_back({{"criatura",creatures[creature].id},{"forca",noise.loudness},{"ponto",{p.x,p.y,p.z}}});
    }
}
namespace {
void reopen(Creature& body, const Json& item, const Species& species, const OriginFrame& frame) {
    const Json& state = field(item,"estado");
    if (field(item,"conteudo") == species.content) return body.restore(state,frame);
    try {
        body.restore(body.revised(state),frame);
    } catch (const std::exception&) { broken("a espécie \""+species.id+"\" mudou depois deste salvamento"); }
}
} // namespace
size_t Habitat::appendMember(const Member& authored, std::string localId, const Json& saved, const OriginFrame& frame) {
    if (localId.empty() || std::ranges::find(creatures,localId,&Entry::id) != creatures.end())
        broken("a criatura \""+localId+"\" tem identificador repetido ou vazio");
    if (!authored.species || authored.species->published.empty())
        broken("a espécie da criatura transportada não está publicada ou disponível");
    const Json& state = field(saved,"estado");
    if (field(state,"individuo") != authored.who.id || field(state,"especie") != authored.species->id)
        broken("o exemplar transportado não corresponde à ficha autorizada");
    Individual who;
    who.id = authored.who.id;
    who.position = frame.toLocal(GlobalPoint{glm::dvec3(authored.who.position)}).value;
    who.territory = authored.who.territory;
    if (who.territory)
        who.territory->center = frame.toLocal(GlobalPoint{glm::dvec3(who.territory->center)}).value;
    Entry next{authored.species,std::move(localId),{},{},who.position,Creature(*authored.species,who)};
    reopen(next.body,saved,*authored.species,frame);
    creatures.push_back(std::move(next));
    terrain.reset();
    navigator.reset();
    stale = true;
    return size()-1;
}
void Habitat::check(const Json& in, const OriginFrame& frame) const {
    try {
        Habitat copy;
        copy.creatures = creatures;
        copy.restore(in,frame);
    } catch (const std::runtime_error& e) {
        throw std::invalid_argument(e.what());
    }
}
void Habitat::restore(const Json& in, const OriginFrame& frame) {
    const Json& saved = list(in,"lista");
    const auto index = [&](const Json& id) {
        const auto found = id.is_string() ? std::ranges::find(creatures,id.get_ref<const std::string&>(),&Entry::id)
                                          : creatures.end();
        if (found == creatures.end()) broken("a criatura "+id.dump()+" não está mais nesta ocorrência");
        return int(found-creatures.begin());
    };
    auto next = creatures;
    std::vector<uint8_t> seen(size());
    for (const Json& item : saved) {
        const int i = index(field(item,"id"));
        auto& entry = next[i];
        if (const Json& state = field(item,"estado"); field(state,"especie") != entry.species->id)
            broken("a criatura \""+entry.id+"\" era de outra espécie");
        reopen(entry.body,item,*entry.species,frame);
        seen[i] = 1;
    }
    for (size_t i = 0; i < size(); ++i)
        if (!seen[i]) broken("a criatura \""+creatures[i].id+"\" entrou na ocorrência depois deste salvamento");
    std::vector<Sound> pending;
    for (const Json& item : list(in,"ruidos")) {
        const Json& p = list(item,"ponto");
        if (p.size() != 3) broken("estado das criaturas: ponto deve ter três números");
        glm::dvec3 point;
        for (int k = 0; k < 3; ++k) {
            if (!p[k].is_number()) broken("estado das criaturas: ponto inválido");
            point[k] = p[k].get<double>();
        }
        try {
            pending.push_back({index(field(item,"criatura")),{frame.toLocal(GlobalPoint{point}).value,number(field(item,"forca"))}});
        } catch (const std::out_of_range&) { broken("estado das criaturas: ponto fora dos limites"); }
    }
    creatures = std::move(next);
    sounds = std::move(pending);
    log.clear();
}
void Habitat::adopt(Habitat&& staged) {
    for (size_t i = 0; i < size(); ++i) creatures[i].body = std::move(staged.creatures[i].body);
    sounds = std::move(staged.sounds);
    log.clear();
    stale = true;
}
} // namespace venn
