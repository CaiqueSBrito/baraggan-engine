#include "exploration.hpp"

#include "../blueprint/domain.hpp"
#if __has_include("../blueprint/domains/inteligencia.hpp")
#include "../blueprint/domains/inteligencia.hpp"
#endif
#include "../blueprint/blueprint.hpp"
#include "../blueprint/nodes/itens.hpp"
#include "../intelligence/intelligence.hpp"
#include "../world/navigation.hpp"
#include "../world/height_ray.hpp"
#include "../audio/audio.hpp"
#include "../render/renderer.hpp"
#include "../diagnostics/trace.hpp"
#include <glm/gtc/quaternion.hpp>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <iostream>
#include <limits>
#include <numbers>
#include <stdexcept>

namespace venn {
namespace {
using glm::vec2;
using glm::vec3;
constexpr float radius = .25f;
constexpr float reach = 1.85f;
constexpr float pi = std::numbers::pi_v<float>;
constexpr float stepUp = .17f, stepDown = .07f;
constexpr float rainSlip = .2f; // Piso externo encharcado.
constexpr float bottomless = -.12f; // `surface` sem piso nenhum.

// parseNpcs percorre as chaves do objeto JSON em ordem; a carga restaura as mesmas linhas.
const NpcState* npcState(const Machine* machine, std::string_view id) {
    if (!machine) return nullptr;
    const auto states = machine->npcs();
    const auto at = std::ranges::lower_bound(states, id, {}, &NpcState::id);
    return at != states.end() && at->id == id ? &*at : nullptr;
}

bool contains(vec2 p, vec2 low, vec2 high) {
    return glm::all(glm::greaterThanEqual(p,low)) && glm::all(glm::lessThanEqual(p,high));
}
vec2 low(const StairFlight& flight) { return {flight.rect.x,flight.rect.z}; }
vec2 high(const StairFlight& flight) { return {flight.rect.y,flight.rect.w}; }
bool touches(vec2 p, vec2 low, vec2 high, float width) {
    vec2 d = p-glm::clamp(p,low,high);
    return dot(d,d) < width*width;
}
// Solo pintado sob o pé, fora de cômodo, via, laje e escada, na altura do piso: o atrito da mistura de materiais.
float paintedSlip(const Room& room, vec3 feet, float wetness) {
    const HeightGrid* grid = room.heightGrid.get();
    if (!grid || grid->palette.empty() || room.zone(feet)) return 0.f;
    const vec2 at = xz(feet);
    if (room.paved(at)) return 0.f;
    const bool structure = std::ranges::any_of(room.flights,[&](const auto& flight) { return onFlight(flight,at); }) ||
        room.slabsAlong(at,at,0,[&](int i) { return contains(at,room.slabs[i].low,room.slabs[i].high); });
    if (structure) return 0.f;
    const auto ground = grid->sample(room.terrainXZ(at));
    if (!ground || std::abs(ground->height-feet.y) > .001f) return 0.f;
    const float t = std::clamp(wetness,0.f,1.f);
    return std::clamp(1.f-(ground->dry+(ground->wet-ground->dry)*t),0.f,1.f);
}
vec2 local(const Body& box, vec2 v) { return {dot(v,box.axis),dot(v,across(box.axis))}; }
vec2 separation(const Body& box, vec2 p) {
    vec2 d = local(box,p-box.center);
    vec2 delta = d - glm::clamp(d,-box.half,box.half);
    return box.axis * delta.x + across(box.axis) * delta.y;
}

// Eixos separadores das duas caixas orientadas; as alturas vêm dos GLBs.
bool overlap(const Body& a, const Body& b) {
    if (a.bottom >= b.top || a.top <= b.bottom) return false;
    auto gap = [&](vec2 axis) {
        return std::abs(dot(b.center-a.center,axis)) >= dot(glm::abs(local(a,axis)),a.half) +
                                                     dot(glm::abs(local(b,axis)),b.half);
    };
    return !gap(a.axis) && !gap(across(a.axis)) && !gap(b.axis) && !gap(across(b.axis));
}

} // namespace

RayHit rayBox(vec3 from, vec3 direction, vec3 low, vec3 high, float limit) {
    float enter = 0, leave = limit;
    vec3 face{};
    for (int axis = 0; axis != 3; ++axis) {
        if (std::abs(direction[axis]) < 1e-7f) {
            if (from[axis] < low[axis] || from[axis] > high[axis]) return {limit};
            continue;
        }
        const auto a = (low[axis]-from[axis])/direction[axis];
        const auto b = (high[axis]-from[axis])/direction[axis];
        if (std::min(a,b) > enter) {
            enter = std::min(a,b);
            face = vec3(0);
            face[axis] = a < b ? -1.f : 1.f;
        }
        leave = std::min(leave,std::max(a,b));
        if (enter > leave) return {limit};
    }
    return {enter,face};
}

// A normal volta ao espaço do mundo.
RayHit rayBody(const Body& b, vec3 origin, vec3 direction, float limit, float radius) {
    const vec2 from = local(b,xz(origin)-b.center), move = local(b,xz(direction));
    const auto hit = rayBox({from.x,origin.y,from.y},{move.x,direction.y,move.y},
                            {-b.half.x-radius,b.bottom-radius,-b.half.y-radius},
                            {b.half.x+radius,b.top+radius,b.half.y+radius},limit);
    const vec2 face = b.axis*hit.normal.x + across(b.axis)*hit.normal.z;
    return {hit.distance,{face.x,hit.normal.y,face.y}};
}

// O que a máquina de blueprints pode fazer nesta partida.
struct Exploration::Lights final : Host {
    Exploration& house;
    explicit Lights(Exploration& owner) : house(owner) {}
    std::optional<vec3> player() override { return house.feet(); }
    Navigator* navigator() override { return house.navigation.get(); }
    bool npcBusy(std::string_view id) override { return house.claimed(id); }
    std::optional<NpcPuppet> npcPuppet(std::string_view id) override {
        return house.puppets && house.claimed(id) ? house.puppets(id) : std::nullopt;
    }
    glm::vec3 npcCognitionLocal(GlobalPoint point) const override { return house.room.frame.toLocal(point).value; }
    bool npcCognitionReady(vec3 local) override {
        const auto& grid = house.room.heightGrid;
        if (!grid) return true; // Navegação ainda verifica o apoio construído.
        const auto global = house.room.terrainXZ(xz(local));
        return std::isfinite(global.x) && std::isfinite(global.y) &&
               detail::cellCoord(global.x, grid->origin.x, grid->spacing, grid->nx) &&
               detail::cellCoord(global.y, grid->origin.y, grid->spacing, grid->nz) &&
               grid->availability(global) == HeightGrid::Availability::Ready;
    }
    void cutNpcSpeech(std::string_view id) override {
        if (house.speaker != id) return;
        house.speaker.clear();
        house.speakerMouth = {};
        if (!house.sound || !house.animationOps) return;
        if (const auto* npc = npcState(house.machine.get(), id); npc && npc->voice)
            house.animationOps->cutVoice(*house.sound, *npc->voice);
    }
    float speechSeconds(int voice, std::string_view text, float estimate) override {
        const float real = house.sound ? house.sound->seconds(voice,text) : 0.f;
        return real > 0.f ? real : estimate;
    }
    void light(uint32_t light, LightAction action) override {
        auto& state = house.states[light];
        state = action == LightAction::Toggle ? state ^ 1 : action == LightAction::On;
    }
    void connect(uint32_t) override {}
    void door(int i) override { house.open(i); }
    Systems* systems() override { return house.systems; }
    AnimationReply animation(const AnimationOrder& order) override {
        return house.animationOps ? house.animationOps->command(house, order) : Host::animation(order);
    }
    AnimationOutcome animationOutcome(std::string_view npc, std::uint32_t execution) override {
        return house.animationOps ? house.animationOps->outcome(house, npc, execution) : AnimationOutcome::Unknown;
    }
    std::optional<glm::vec2> npcRoot(std::string_view npc, float dt) override {
        return house.animationOps ? house.animationOps->root(house, npc, dt) : std::nullopt;
    }
};

const Zone* RoomGeometry::zone(vec3 eye) const {
    const Zone* found = nullptr;
    zonesAt(xz(eye),[&](int i) {
        const auto& z = zones[i];
        if (eye.y >= z.floor && eye.y < z.floor+3.f && eye.x >= z.low.x && eye.x < z.high.x &&
            eye.z >= z.low.y && eye.z < z.high.y) found = &z;
        return found != nullptr;
    });
    return found;
}

const Thing* RoomBindings::thing(std::string_view id) const {
    const auto at = std::ranges::lower_bound(things,id,{},&Thing::id);
    return at != things.end() && at->id == id ? &*at : nullptr;
}

void Room::follow(const Room& now) {
    for (const Thing& piece : things) {
        if (!piece.placed || piece.body < 0) continue;
        bodies[piece.body] = now.bodies[piece.body];
        removed[piece.body] = now.removed[piece.body];
    }
    triggers = now.triggers;
    grips = now.grips;
    shifted = now.shifted;
    reindex();
}

void RoomGeometry::reindex() const {
    const auto same = [](const auto& box) { return [&](size_t i) { return std::pair(box[i].low,box[i].high); }; };
    slabIndex.build(slabs.size(),same(slabs));
    zoneIndex.build(zones.size(),same(zones));
    bodyIndex.build(bodies.size(),[&](size_t i) {
        // Os que se movem ficam num ponto da própria caixa e entram à parte em toda busca.
        const auto& b = bodies[i];
        const vec2 half = int(i) < movingEnd() ? vec2(0) : glm::abs(b.axis)*b.half.x+glm::abs(across(b.axis))*b.half.y;
        return std::pair(b.center-half,b.center+half);
    });
}

template<class F> void RoomGeometry::pick(std::vector<int>& out, F&& found) const {
    out.clear();
    if (bodyIndex.count() != bodies.size()) {
        for (int i = 0; i < int(bodies.size()); ++i) out.push_back(i);
        return;
    }
    for (int i = 0; i < std::min(movingEnd(),int(bodies.size())); ++i) out.push_back(i);
    found();
}
void RoomGeometry::bodiesIn(vec2 low, vec2 high, std::vector<int>& out) const {
    pick(out,[&] { bodyIndex.gather(low,high,out); });
}
void RoomGeometry::bodiesNear(vec2 a, vec2 b, float pad, std::vector<int>& out) const {
    pick(out,[&] { bodyIndex.gather(a,b,pad,out); });
}

// Mancha, piso e chuva fora de casa: o pior vence.
float RoomGeometry::slip(vec3 feet, float wetness) const {
    float most = 0;
    // A tração já faz a entrada gradual; a borda desenhada some antes do raio.
    for (const auto& s : slicks) if (std::abs(feet.y-s.center.y) < .15f && distance(xz(feet),xz(s.center)) < .85f*s.radius)
        most = std::max(most,s.slip);
    if (const Zone* here = zone(feet+vec3(0,.1f,0))) {
        if (floorSlips.size() == zones.size()) most = std::max(most,floorSlips[size_t(here-zones.data())]);
    } else if (wetness > 0) {
        const vec2 p = xz(feet);
        const bool covered = slabsAlong(p,p,0,[&](int i) {
            return slabs[i].bottom > feet.y+1.5f && contains(p,slabs[i].low,slabs[i].high);
        });
        if (!covered) most = std::max(most,rainSlip*std::min(1.f,wetness*damp));
    }
    return most;
}

// Trecho pavimentado: `axis` é o eixo ao longo (s) e a normal (−z, x) é o eixo através (t).
bool RoomGeometry::paved(vec2 p) const {
    for (const auto& r : paving) {
        const vec2 d = p-r.center;
        const float along = d.x*r.axis.x+d.y*r.axis.y;
        const float across = -d.x*r.axis.y+d.y*r.axis.x;
        if (std::abs(along) <= r.half.x && std::abs(across) <= r.half.y) return !r.earth;
    }
    return false;
}

// Algo baixo e solto à frente do pé: só peças pequenas, pois rodapé, soleira e degrau são compridos.
bool Room::snag(vec3 feet, vec2 way, float width) const {
    constexpr float lowest = .015f, highest = .35f, longest = .45f;
    const vec2 at = xz(feet)+way;
    return bodiesAlong(xz(feet),at,width,[&](int i) {
        if (i < fixedBegin() || removed[i]) return false;
        const auto& b = bodies[i];
        const float height = b.top-feet.y;
        if (height < lowest || height > highest || b.bottom < feet.y-.03f) return false;
        const bool debris = !soundMaterials.empty() && size_t(i) >= soundMaterials.size();
        if (!debris && std::max(b.half.x,b.half.y) > longest) return false;
        const vec2 away = separation(b,at);
        const float gap = length(away);
        return gap < width && (gap == 0 || -dot(away,way) > .5f*gap*length(way));
    });
}

float streetLevel(const View& view) { return glm::smoothstep(.35f,.65f,view.daylight.y+view.daylight.z); }

float RoomLights::lit(const View& view, int light) const {
    if (lights[light].w <= 0) return 0;
    if (lightPublic[light]) return streetLevel(view);
    if (!view.mains) return 0;
    // Uma luminária sem interruptor fica acesa enquanto houver energia.
    return light == mainLight ? view.lamp : view.circuits[light] || !controlled[light];
}

Exploration::Exploration(const Room& scene, const View& start, Playable playable, std::vector<std::string> rules, bool freePlay)
    : room(scene), who_(std::move(playable)), moving(scene.bodies.begin(),scene.bodies.begin()+scene.movingEnd()),
      position(xz(start.eye)), doors(scene.doors), states(scene.lights.size()),
      cited(std::move(rules)) {
    if (freePlay && room.blueprints && room.blueprints->contains("rules")) {
        for (const auto& [id, rule] : room.blueprints->at("rules").items())
            if (rule.value("free", false) && !std::ranges::contains(cited, id)) cited.push_back(id);
    }
    room.reindex(); // O editor pode ter arrastado móveis desde a abertura.
    if (const auto* zone = scene.zone(start.eye)) floor = zone->floor;
    else if (scene.heightGrid) {
        const auto terrain = scene.heightGrid->sample(scene.terrainXZ(position));
        if (!terrain) throw std::invalid_argument("A posição inicial está fora da grade do terreno.");
        floor = terrain->height;
    }
    const float support = surface(position,floor+1e-4f);
    grounded = support >= floor-stepDown;
    if (grounded) floor = support;
    // Vincular a luminária principal a um blueprint não muda como ela começa.
    if (scene.mainLight >= 0) states[scene.mainLight] = start.lamp;
    restart();
    if (machine) {
        const LightMask wired = machine->wired();
        for (size_t i = 0; i < states.size(); ++i)
            if (wired[i] && int(i) != scene.mainLight) states[i] = 1;
    }
    aim(start);
}

void Exploration::clearStart(View& view) {
    const vec3 eye = view.eye;
    const auto* home = room.zone(eye);
    const auto free = [&](vec2 at) {
        within(at-radius,at+radius,close);
        return std::ranges::none_of(close,[&](int i) {
            const auto& solid = body(i);
            return room.collides(i) && solid.top > floor+underfoot && solid.bottom < floor+who_.eye &&
                dot(separation(solid,at),separation(solid,at)) < radius*radius-1e-4f;
        });
    };
    if (free(position)) return;
    constexpr int turns = 24;
    for (float reach = .1f; reach < 4; reach += .1f)
        for (int k = 0; k < turns; ++k) {
            const float turn = 2*std::numbers::pi_v<float>*float(k)/turns;
            const vec2 at = position+reach*vec2(std::cos(turn),std::sin(turn));
            if (room.zone({at.x,eye.y,at.y}) != home || !free(at) || std::abs(surface(at,floor+1e-4f)-floor) > .02f) continue;
            position = at;
            view.eye.x = at.x;
            view.eye.z = at.y;
            return;
        }
}

void Exploration::translate(vec3 d) {
    const vec2 h = glm::vec2(d.x,d.z);
    position += h;
    for (auto& body : moving) body.center += h;
    if (tow) tow->box.center += h;
    for (auto& entry : loose) entry.second += d;
    sight.point += d;
    lastUse.grip.point += d;
    if (seat) seat->at += d;
    if (study) study->point += d;
    for (auto& actor : bodies) {
        actor.feet += d;
        if (actor.reach) actor.reach->point += d;
        if (actor.seat) actor.seat->at += d;
    }
    if (navigation) navigation->translate(d);
    if (machine) machine->translate(d);
}

void Exploration::stand(View& view) {
    std::vector<float> storeys{0.f};
    for (const auto& zone : room.zones)
        if (zone.floor <= view.eye.y && contains(position,zone.low,zone.high)) storeys.push_back(zone.floor);
    std::ranges::sort(storeys,std::greater{});
    const auto fits = [&] {
        within(position,position,close);
        for (const int i : close) {
            const auto& solid = body(i);
            if (room.collides(i) && solid.top > floor+underfoot && solid.bottom < floor+who_.eye &&
                separation(solid,position) == vec2(0)) return false;
        }
        return true;
    };
    // O forro também é laje: a procura para abaixo dele. Um móvel no caminho leva ao pavimento de baixo.
    constexpr float ceiling = 2.8f;
    for (const float base : storeys) {
        floor = surface(position,std::clamp(view.eye.y,base+1e-4f,base+ceiling));
        if (fits()) break;
    }
    grounded = true;
    view.eye.y = floor+who_.eye;
    aim(view);
}

bool Exploration::canStand(vec3 feet) const {
    const vec2 at = xz(feet);
    const float top = feet.y + who_.eye - who_.stoop*glm::smoothstep(0.f,1.f,lowered) + .12f;
    const auto blocks = [&](const Body& solid) {
        if (solid.top <= feet.y + underfoot || solid.bottom >= top) return false;
        const vec2 d = separation(solid, at);
        return dot(d,d) < radius*radius - 1e-6f;
    };
    within(at-radius,at+radius,close);
    if (std::ranges::any_of(close,[&](int i) { return room.collides(i) && blocks(body(i)); }) ||
        std::ranges::any_of(crowd_,blocks)) return false;
    return !room.slabsAlong(at,at,radius,[&](int i) {
        const auto& slab = room.slabs[i];
        return slab.top > feet.y + underfoot && slab.bottom < top && touches(at,slab.low,slab.high,radius);
    });
}

void Exploration::put(View& view, vec3 feet) {
    ++view.cameraCut;
    if (focused()) {
        study.reset();
        inspection = -1;
        focus = 0;
        view.zoom = 1;
        view.forward = oldDirection;
    }
    held = -1;
    drop();
    seat.reset();
    aboard_ = false;
    position = xz(feet);
    floor = feet.y;
    fallSpeed = 0;
    grounded = true;
    footing = {};
    wish_ = {};
    view.eye = {feet.x,floor+who_.eye-who_.stoop*glm::smoothstep(0.f,1.f,lowered),feet.z};
}

bool Exploration::drag(int i, float speed) {
    if (dragging() >= 0 || tow || focused() || seat || !grounded || std::abs(body(i).bottom-floor) > stepUp) return false;
    tow = Tow{i,speed,body(i)};
    return true;
}

void Exploration::examine(std::optional<Study> what) {
    if (what) {
        inspection = -1;
        focus = 0;
    }
    study = std::move(what);
}

void Exploration::sit(View& view, vec3 at, float eyes) {
    held = -1;
    drop();
    seat = Seat{at,eyes};
    aboard_ = false;
    position = xz(at);
    floor = at.y;
    fallSpeed = lowered = gait = effort = 0;
    grounded = true;
    footing = {};
    wish_ = {};
    view.eye = at+vec3(0,eyes,0);
    aim(view);
}

void Exploration::bindCognition(const std::filesystem::path& folder) {
    const auto path = folder / "inteligencia.vig";
    std::shared_ptr<const intelligence::Package> approved;
    if (std::filesystem::exists(path)) try {
        approved = std::make_shared<const intelligence::Package>(intelligence::Package::load(path));
    } catch (const std::exception& error) { // Sem perfis, a partida segue com a rotina da cena.
        std::cerr << path.string() << " recusado: " << error.what() << '\n';
    }
    bindCognition(std::move(approved));
}

void Exploration::bindProfiles(const std::shared_ptr<const intelligence::Package>& package) {
    if (!machine || !package) return;
    machine->bindIntelligence(package, [&](std::string_view id) -> std::optional<vec3> {
        const Thing* thing = room.thing(id);
        return thing && thing->kind != Target::Kind::Rule ? std::optional(thing->at) : std::nullopt;
    });
}

void Exploration::bindCognition(std::shared_ptr<const intelligence::Package> approved) {
    bindProfiles(approved);
    cognitivePackage = std::move(approved);
}

bool Exploration::observeNpc(std::string_view npc, intelligence::Observation observed) {
    if (!machine || !machine->observeNpc(npc, std::move(observed))) return false;
#if __has_include("../blueprint/domains/inteligencia.hpp")
    if (systems) {
        const auto* sanitized = machine->lastObservation(npc);
        if (sanitized && sanitized->stimulus == intelligence::Stimulus::Help && !sanitized->source.empty())
            if (auto* domain = intelligenceDomain(*systems)) domain->memory().observe(npc, *sanitized);
    }
#endif
    return true;
}

void Exploration::restart() {
    tow.reset();
    study.reset();
    seat.reset();
    const auto* rules = room.blueprints && room.blueprints->contains("rules") ? &room.blueprints->at("rules") : nullptr;
    for (const auto& rule : cited)
        if (!rules || !rules->contains(rule))
            throw std::runtime_error("a regra \"" + rule + "\" não existe neste lugar ou não tem blueprint. "
                                     "Prepare a ocorrência ou tire a regra dela.");
    machine = room.blueprints ? std::make_shared<Machine>(*room.blueprints,room.lightIds,cited) : nullptr;
    bindProfiles(cognitivePackage);
    if (machine && machine->empty() && !machine->hasIntelligence() &&
        std::ranges::none_of(machine->npcs(), [&](const auto& npc) { return rootRigs.contains(npc.id); }))
        machine.reset();
    bind();
    navigation.reset();
    loose.clear();
    if (machine && !machine->npcs().empty()) paths();
    halted.clear();
    haltAt = {};
}

// O lugar tem regras de cena. Sem casa não há onde vinculá-las, e a partida salva e carrega sozinha.
bool Exploration::ruled() const {
    return room.blueprints && room.blueprints->contains("rules") && !room.blueprints->at("rules").empty();
}

Navigator& Exploration::paths() {
    if (navigation) return *navigation;
    std::vector<vec3> points;
    if (machine) for (const auto& npc : machine->npcs()) points.push_back(npc.feet);
    if (points.empty()) points.push_back(feet());
    const auto terrain = surroundings(room,points);
    navigation = std::make_shared<Navigator>(terrain,terrain.low,terrain.high);
    navigation->rebuild(room);
    navigation->bar(locks);
    return *navigation;
}

bool Exploration::reaches(const View& view, vec3 from, vec3 to, bool opens) {
    Traveler walker = onFoot;
    walker.opens = opens;
    auto& map = paths();
    map.updateGeometry(view);
    // Num terreno grande a procura para no meio, sempre mais perto do destino: continua de onde chegou.
    for (Route route; map.seek(route,from,to,walker); from = route.points.back().p)
        if (!route.partial) return true;
    return false;
}

bool Exploration::request(ActionId action, bool early) {
    if (!awaits(action)) return false;
    if (systems->items && systems->items->blocksWeaponAction(action)) return true;
    Lights host(*this);
    return machine->request(action,targets()->aim(),host,early);
}

bool Exploration::awaits(ActionId action) const {
    return machine && targets() && machine->awaits(action,systems->actions);
}

bool Exploration::complete(const Ticket& ticket, const std::function<std::string_view()>& apply) {
    if (!machine) return false;
    Lights host(*this);
    return machine->complete(ticket, host, apply);
}

bool Exploration::resume(const Ticket& ticket, std::size_t exit, std::span<const Value> out) {
    if (!machine) return false;
    Lights host(*this);
    return machine->resume(ticket,exit,host,out);
}

void Exploration::reserve(std::function<bool(std::string_view)> cast,
                          std::function<std::optional<NpcPuppet>(std::string_view)> puppet) {
    reserved = std::move(cast);
    puppets = std::move(puppet);
}

void Exploration::bar(std::span<const uint8_t> locked) {
    locks.assign(locked.begin(),locked.end());
    if (navigation) navigation->bar(locks);
}

void Exploration::open(int door) {
    if (locked(door)) return;
    doors[door].open = true;
}

std::span<const Mark> Exploration::marks(const PlacedActor& placed) const {
    if (const auto* state = npcState(machine.get(), placed.id)) return state->marks;
    return placed.marks;
}

std::span<const PlacedActor> Exploration::npcs() {
    bodies.clear();
    for (const auto& placed : room.npcs) {
        if (claimed(placed.id) || hidden(placed.id)) continue;
        auto& actor = bodies.emplace_back(placed);
        const auto* state = npcState(machine.get(), placed.id);
        if (state) actor.marks = state->marks;
        if (placed.id == speaker) actor.mouth = speakerMouth;
        if (const auto* instance = controllers.find(placed.id))
            if (const auto at = bank->models.find(placed.modelId); at != bank->models.end()) {
                actor.controller = {instance->sources(), &at->second, instance->boneLayers()};
                if (navigation && rootRigs.contains(placed.id)) {
                    actor.controller.rootGroundContext = navigation.get();
                    actor.controller.rootGround = [](const void* world, glm::vec3 p) {
                        return static_cast<const Navigator*>(world)->rootFootGround(p);
                    };
                }
            }
        if (const auto at = loose.find(placed.id); at != loose.end()) {
            actor.feet = at->second;
            actor.seat.reset();
        }
        if (!state) continue;
        actor.feet = state->feet;
        // O assento vale só enquanto o NPC está no ponto da planta.
        if (glm::distance(state->feet, placed.feet) > .05f) actor.seat.reset();
        actor.yaw = state->yaw;
        actor.push = state->push;
        actor.walking = state->walking;
        actor.talk = state->speechRemaining > 0 ? 1.f : 0.f;
        actor.motion = state->walking ? ResidentMotion::Auto
                                      : residentMotion(state->pose).value_or(ResidentMotion::Auto);
        actor.seconds = state->poseSeconds;
        if (state->rising > 0) {
            actor.motion = ResidentMotion::Idle; // Levanta sozinho: o corpo faz a transição.
            actor.seconds = -1;
        }
        if (!state->gesture.empty()) actor.gesture = gestureNamed(state->gesture).value_or(Gesture::Auto);
        if (!state->movement.empty()) actor.state = state->movement;
        if (state->door >= 0) actor.reach = knob(state->door,state->feet+glm::vec3{0,1,0});
        if (const auto mood = moodNamed(state->mood)) actor.face.mood = *mood;
        if (const auto acting = machine->npcActing(std::size_t(state - machine->npcs().data()))) {
            if (!actor.wishVelocity && acting->wishVelocity) actor.wishVelocity = acting->wishVelocity;
            if (actor.face.gaze == Gaze::Free) {
                actor.face.gaze = Gaze::Perceived;
                if (acting->attention) actor.attention = room.frame.toLocal(*acting->attention).value;
                else actor.attention.reset();
            }
        }
    }
    return bodies;
}

void Exploration::speak(std::string_view id, Utterance mouth) {
    speaker = id;
    speakerMouth = mouth;
}

std::vector<Downed> downedIn(std::span<const PlacedActor> npcs) {
    std::vector<Downed> out;
    for (const auto& npc : npcs) {
        if (npc.motion != ResidentMotion::Fall || npc.walking) continue;
        out.push_back({npc.id, npc.modelId, npc.feet, glm::angleAxis(npc.yaw, vec3{0.f, 1.f, 0.f}), npc.push,
                       std::nullopt, npc.seconds < 0});
    }
    return out;
}

std::vector<Downed> Exploration::downed() { return downedIn(npcs()); }

void Exploration::lay(std::string_view id, vec3 feet) {
    if (npcState(machine.get(), id)) machine->lay(id, feet);
    else loose[std::string(id)] = feet;
}

bool Exploration::put(std::string_view npc, vec3 feet) {
    if (machine && machine->put(npc,feet)) return true;
    loose[std::string(npc)] = feet;
    return false;
}

void Exploration::replant(std::string_view npc) {
    if (const auto at = loose.find(npc); at != loose.end()) loose.erase(at);
}

void Exploration::show(std::string_view id, bool visible) {
    if (visible) {
        if (const auto at = unseen.find(id); at != unseen.end()) unseen.erase(at);
    } else unseen.emplace(id);
}

Exploration::Spot Exploration::spot(const Thing& npc) const {
    if (const auto* state = npcState(machine.get(), npc.id)) return {state->feet,state->yaw};
    const auto at = loose.find(npc.id);
    return {at == loose.end() ? npc.at : at->second,glm::radians(npc.yaw)};
}

void Exploration::bind() const {
    bound.revision = room.revision;
    bound.instances.clear();
    for (const auto& trigger : room.triggers)
        bound.instances.push_back(machine ? machine->find(trigger.object) : Machine::kNoInstance);
}

uint32_t Exploration::instance(const Room::Trigger& trigger) const {
    if (bound.revision != room.revision) bind();
    return bound.instances[size_t(&trigger-room.triggers.data())];
}

const NpcState* Exploration::npc(const Room::Trigger& trigger) const {
    if (instance(trigger) == Machine::kNoInstance) return nullptr;
    return npcState(machine.get(), trigger.object);
}

Body Exploration::volume(const Room::Trigger& trigger) const {
    if (trigger.body >= 0) return body(trigger.body);
    const auto* owner = npc(trigger);
    return owner ? volume(trigger.volume,*owner) : trigger.volume;
}

Body Exploration::volume(const Thing& npc) const {
    if (const auto* state = npcState(machine.get(), npc.id)) return volume(*npc.box,*state);
    Body box = *npc.box;
    const vec3 feet = spot(npc).feet;
    box.center = xz(feet);
    box.top += feet.y-box.bottom;
    box.bottom = feet.y;
    return box;
}

Body Exploration::volume(Body box, const NpcState& npc) const {
    box.center = xz(npc.feet);
    box.axis = {std::cos(npc.yaw),-std::sin(npc.yaw)};
    box.top += npc.feet.y - box.bottom;
    box.bottom = npc.feet.y;
    // Sentado no assento do ponto da planta: a mira aponta para o corpo, e não para o chão.
    const auto placed = std::ranges::find(room.npcs, npc.id, &PlacedActor::id);
    if (npc.pose == "Sentado" && placed != room.npcs.end() && placed->seat
        && glm::distance(npc.feet, placed->feet) <= .05f) {
        box.center = xz(placed->seat->at);
        box.axis = {std::cos(placed->seat->yaw),-std::sin(placed->seat->yaw)};
    }
    // Caído e parado: caixa baixa em torno do quadril, para o gatilho de quem está no chão.
    if (!npc.walking && npc.pose == "Caindo") {
        box.half = {.5f, .5f};
        box.top = box.bottom + .45f;
    }
    return box;
}

void Exploration::within(vec2 low, vec2 high, std::vector<int>& out) const {
    room.bodiesIn(low,high,out);
    if (tow) out.push_back(tow->body);
}

void Exploration::along(vec2 a, vec2 b, float pad, std::vector<int>& out) const {
    room.bodiesNear(a,b,pad,out);
    if (tow) out.push_back(tow->body);
}

RayHit Exploration::sweep(vec3 origin, vec3 direction, float limit, float radius, const Thing* through) const {
    RayHit nearest{limit};
    const vec2 from = xz(origin), to = xz(origin+direction*limit);
    along(from,to,radius,close);
    for (const int i : close) {
        if (!room.collides(i) || (through && i >= through->body && i < through->body+through->bodies)) continue;
        const auto hit = rayBody(body(i),origin,direction,nearest.distance,radius);
        if (hit.distance < nearest.distance) nearest = {hit.distance,hit.normal,i};
    }
    room.slabsAlong(from,to,radius,[&](int i) {
        const auto& slab = room.slabs[i];
        const auto hit = rayBox(origin,direction,vec3(slab.low.x,slab.bottom,slab.low.y)-radius,
                                vec3(slab.high.x,slab.top,slab.high.y)+radius,nearest.distance);
        if (hit.distance < nearest.distance) nearest = {hit.distance,hit.normal,-2};
        return false;
    });
    if (room.heightGrid) {
        if (const auto hit = heightRay(*room.heightGrid,room.frame.toGlobal(LocalPoint{origin-vec3(0,radius,0)}).value,direction,nearest.distance);
            hit && hit->distance < nearest.distance)
            nearest = {hit->distance,hit->normal,-3};
    } else if (direction.y < -1e-6f && origin.y > radius) {
        const float ground = (radius-origin.y)/direction.y;
        if (ground < nearest.distance) nearest = {ground,{0,1,0},-3};
    }
    return nearest;
}

Grip Exploration::contact(const View& view, glm::vec3 point) const {
    // Normal de quem olha: aponta para o olho; a mesma proteção de comprimento quase zero que a de `normal`.
    const auto unit = [](glm::vec3 v) {
        const float squared = glm::dot(v,v);
        return squared > 1e-8f ? v/std::sqrt(squared) : glm::vec3(0,0,1);
    };
    const float distance = glm::distance(view.eye, point);
    const glm::vec3 direction = unit(point-view.eye);
    const RayHit hit = sweep(view.eye, direction, distance+.05f);
    if (hit.distance < distance+.05f && hit.distance >= distance-.35f) return {view.eye+direction*hit.distance, hit.normal};
    return {point, unit(view.eye-point)};
}

float Exploration::gaze(const View& view, float limit) const {
    float distance = sweep(view.eye,view.forward,limit).distance;
    for (const auto& trigger : room.triggers)
        if (const auto* owner = npc(trigger); owner && !claimed(owner->id) && !hidden(owner->id))
            distance = rayBody(volume(trigger),view.eye,view.forward,distance).distance;
    return distance;
}

void Exploration::report(std::optional<std::string> error) {
    if (!error) return;
    halted = std::move(*error);
    haltAt = machine->lastHalt();
    std::fprintf(stderr,"%s\n",halted.c_str());
}

void Exploration::returned(View& view) {
    // Já, e não no próximo quadro: a tecla que vier antes dele não pode achar um nó esperando, nem os sistemas ainda na
    // carga. Nesta ordem: o nó que gravou só sabe que voltou enquanto a carga dura.
    circuits(view,0);
    if (systems) for (Domain* one : systems->domains) one->advance(0);
    if (!machine) return;
    Lights host(*this);
    machine->emit({.event = eventNamed("partida.carregou"), .out = {}, .filter = {}, .about = {}},host);
}

void Exploration::checkAnimationWaits() {
    if (!machine) return;
    Lights host(*this);
    machine->checkAnimationWaits(host);
}

void Exploration::animationFacts(std::span<const std::pair<std::string, animation::Event>> facts) {
    if (!machine || facts.empty()) return;
    static const EventId marker = eventNamed("animacao.marcador"), end = eventNamed("animacao.terminou"),
                         interrupted = eventNamed("animacao.interrompida");
    Lights host(*this);
    for (const auto& [id, fact] : facts) {
        const bool marked = fact.kind == animation::EventKind::Marker;
        const EventId event = marked ? marker : fact.kind == animation::EventKind::End ? end : interrupted;
        const std::string_view detail = marked ? fact.marker : fact.clip;
        Signal signal{.event = event, .out = {}, .filter = marked ? detail : std::string_view(fact.source), .about = {}};
        signal.out[0].text = id;
        signal.out[1].text = detail;
        signal.out[2].text = fact.source;
        signal.out[3].number = fact.execution;
        signal.out[4].number = fact.cycle;
        machine->emit(signal, host);
    }
}

void Exploration::hear() {
    if (!machine) return;
    Lights host(*this);
    machine->hear(host);
}

void Exploration::circuits(View& view, float dt) {
    if (!machine) return;
    if (navigation) navigation->updateGeometry(view);
    Lights host(*this);
    {
        Span span(Slice::Blueprint);
        report(machine->advance(dt,host));
    }
    if (room.controlled.none()) return;
    view.circuits.reset();
    for (size_t i = 0; i < room.lights.size(); ++i) view.circuits[i] = states[i];
    if (room.mainLight >= 0 && room.controlled[room.mainLight])
        view.lamp = states[room.mainLight];
}

bool Exploration::clear(int index, const Body& candidate, vec2 player) const {
    vec2 d = separation(candidate,player);
    if (candidate.top > floor && candidate.bottom < floor + who_.eye + .12f &&
        dot(d,d) < radius*radius - 1e-6f) return false;
    auto raised = candidate;
    raised.bottom += underfoot;
    const float reach = length(raised.half);
    within(raised.center-reach,raised.center+reach,touching);
    for (const int i : touching)
        if (i != index && room.collides(i) && overlap(raised,body(i))) return false;
    return true;
}

glm::vec4 RoomGeometry::swung(int door, float angle) const {
    const auto& closed = bodies[door];
    const float sign = size_t(door) < latchLeft.size() && latchLeft[door] ? -1.f : 1.f;
    const vec2 hinge = closed.center - closed.axis*closed.half.x + across(closed.axis)*(sign*closed.half.y);
    const vec2 axis(std::cos(angle),sign*std::sin(angle));
    return {axis,hinge - glm::mat2(axis,across(axis))*hinge};
}

void Exploration::swing(View& view, int index, float dt) {
    auto& door = doors[index];
    float goal = door.open ? pi*.5f : 0.f;
    if (door.angle == goal) return;
    const auto& closed = room.bodies[index];
    // Nunca saltar o jogador ou um móvel, mesmo no limite manual de 10 FPS.
    float end = door.angle + std::clamp(goal-door.angle,-2.3f*dt,2.3f*dt);
    while (door.angle != end) {
        float angle = std::clamp(end,door.angle-.014f,door.angle+.014f);
        const auto pose = room.swung(index,angle);
        const vec2 axis(pose);
        const glm::mat2 rotation(axis,across(axis));
        auto leaf = closed;
        leaf.center = rotation*closed.center + vec2(pose.z,pose.w);
        leaf.axis = rotation*closed.axis;
        door.blocked = !clear(index,leaf,position);
        if (door.blocked) break;
        door.angle = angle;
        moving[index] = leaf;
        view.motion[index] = pose;
    }
}

float Exploration::surface(vec2 point, float maximum) const {
    float level = room.heightGrid ? -std::numeric_limits<float>::infinity() : bottomless;
    bool rampNearby = false;
    for (const auto& flight : room.flights) {
        if (!onFlight(flight,point)) continue;
        const float y = ramp(flight,point);
        if (y > maximum) continue;
        level = std::max(level,y);
        rampNearby |= maximum-y <= stepUp+radius;
    }
    if (room.hasNavigation) {
        room.slabsAlong(point,point,radius,[&](int i) {
            const auto& slab = room.slabs[i];
            // Fora dos lances, o pé ainda apoia na borda de um vão estreito.
            // No lance, a laje ao lado não toma o lugar do degrau.
            if (slab.top > level && slab.top <= maximum &&
                (rampNearby ? contains(point,slab.low,slab.high) : touches(point,slab.low,slab.high,radius)))
                level = slab.top;
            return false;
        });
    } else {
        // Pacotes antigos descrevem apenas setores e o lance inicial.
        for (const auto& zone : room.zones) {
            if (zone.floor <= level || zone.floor > maximum || !contains(point,zone.low,zone.high)) continue;
            bool gap = std::ranges::any_of(room.flights, [&](const auto& flight) {
                return zone.floor == flight.floor+3.f && onFlight(flight,point);
            });
            if (!gap) level = zone.floor;
        }
    }
    // Sem grade, o terreno do lote é plano; dentro da casa fica sob a laje térrea.
    if (room.heightGrid) {
        const auto terrain = room.heightGrid->sample(room.terrainXZ(point));
        if (terrain && terrain->height <= maximum) return std::max(level,terrain->height);
        return level;
    }
    if (level < 0 && maximum >= 0 && !room.zone({point.x,0.f,point.y})) return 0.f;
    return level;
}

std::optional<float> Exploration::ground(vec3 at) const {
    const float level = surface(xz(at),at.y+.5f);
    const bool supported = room.heightGrid ? std::isfinite(level) : level > bottomless;
    return supported ? std::optional(level) : std::nullopt;
}

void Exploration::fall(float dt) {
    if (grounded) return;
    const float landing = surface(position,floor+1e-4f);
    held = -1;
    drop();
    constexpr float gravity = 9.81f;
    const float next = floor - dt*(fallSpeed+.5f*gravity*dt);
    grounded = next <= landing;
    floor = grounded ? landing : next;
    fallSpeed = grounded ? 0.f : fallSpeed+gravity*dt;
}

void Exploration::walk(View& view, vec2 delta) {
    int steps = int(std::ceil(length(delta)/.025f));
    if (!steps) return;
    delta /= float(steps);
    const float height = who_.eye - who_.stoop*glm::smoothstep(0.f,1.f,lowered) + .12f;
    const int pulled = dragging();
    for (int step = 0; step < steps; ++step) {
        vec2 next = position + delta;
        // As projeções abaixo levam o pé a menos de três raios daqui.
        room.bodiesIn(next-4*radius,next+4*radius,close);
        // Projetar para fora na normal de contato, conservando a componente tangente.
        for (int pass = 0; pass < 4; ++pass) {
            bool free = true;
            for (const int i : close) {
                if (i == pulled || !room.collides(i)) continue;
                const auto& obstacle = body(i);
                if (obstacle.top <= floor + underfoot || obstacle.bottom >= floor + height) continue;
                vec2 d = separation(obstacle,next);
                float d2 = dot(d,d);
                if (d2 >= radius*radius - 1e-6f) continue;
                // O raio toca a parede do patamar antes de o pé chegar ao
                // último degrau. Meça a altura à frente no lance deste piso.
                if (std::ranges::any_of(room.flights, [&](const auto& flight) {
                    const float end = flight.floor+3.f;
                    if (floor < flight.floor || floor > end || obstacle.top >= end || !onFlight(flight,next))
                        return false;
                    const float front = std::min(next.y+radius,flight.rect.w);
                    return front >= flight.rect.w-.1f &&
                           ramp(flight,{next.x,front})+.025f >= obstacle.top;
                })) continue;
                if (d2 == 0 || pass == 3) return;
                next += d*(radius/std::sqrt(d2)-1.f);
                free = false;
            }
            // Gente e carros da rua: parede que o pé desliza. Só bloqueia o que o afunda mais.
            for (const Body& person : crowd_) {
                if (person.top <= floor + underfoot || person.bottom >= floor + height) continue;
                const vec2 d = separation(person,next);
                const float d2 = dot(d,d);
                if (d2 >= radius*radius - 1e-6f || d2 >= dot(separation(person,position),separation(person,position))) continue;
                if (d2 == 0) { next = position; free = false; continue; }
                next += d*(radius/std::sqrt(d2)-1.f);
                free = false;
            }
            if (free) break;
        }
        if (room.heightGrid) {
            // Fora da grade o pé não anda; relevo que sobe além do degrau barra o passo.
            const auto terrain = room.heightGrid->sample(room.terrainXZ(next));
            if (!terrain) return;
            const bool onStructure = std::ranges::any_of(room.flights,[&](const auto& flight) { return onFlight(flight,next); }) ||
                room.slabsAlong(next,next,0,[&](int i) { return contains(next,room.slabs[i].low,room.slabs[i].high); });
            if (terrain->height > floor+(grounded ? stepUp : 1e-4f)) return;
            if (grounded && !onStructure && terrain->slope > 45.f && terrain->height > floor+1e-4f) return;
            if (!onStructure && room.heightGrid->waterDepth(room.terrainXZ(next),terrain->height) > .45) return;
        }
        const float support = surface(next,floor+(grounded ? stepUp : 1e-4f));
        const bool canStep = grounded && support >= floor-stepDown;
        const float level = canStep ? support : floor;
        if (room.slabsAlong(next,next,0,[&](int i) {
            const auto& slab = room.slabs[i];
            return slab.top > level+1e-4f && slab.bottom < level+height && contains(next,slab.low,slab.high);
        })) return;
        if (pulled >= 0) {
            Body candidate = body(pulled);
            candidate.center += next-position;
            if (!canStep || std::ranges::any_of(room.flights, [&](const auto& flight) {
                return floor >= flight.floor-stepDown && floor <= flight.floor+3.f+stepUp &&
                       (onFlight(flight,next) || touches(candidate.center,low(flight),high(flight),length(candidate.half)));
            })) return;
            if (!clear(pulled,candidate,next)) return;
            if (pulled < room.movingEnd()) {
                moving[pulled] = candidate;
                view.motion[pulled] = {1,0,candidate.center-room.bodies[pulled].center};
            } else tow->box = candidate;
        }
        position = next;
        floor = level;
        grounded = canStep;
    }
}

vec3 Exploration::clue(int index) const {
    const auto& clue = room.clues[index];
    vec3 point = clue.at;
    if (room.draggable(clue.body)) {
        vec2 offset = body(clue.body).center-room.bodies[clue.body].center;
        point += vec3(offset.x,0,offset.y);
    }
    return point;
}

void Exploration::aim(const View& view) {
    float nearest = reach;
    target = evidence = -1;
    oldDirection = view.forward;
    along(xz(view.eye),xz(view.eye+view.forward*reach),0,close);
    // Onde o olhar pousa num objeto; uma normal nula (olho dentro da caixa) cai no sentido contrário ao olhar.
    const auto look = [&](const RayHit& hit) {
        sight = {view.eye+view.forward*hit.distance, glm::length(hit.normal) > 0 ? hit.normal : -view.forward};
    };
    for (const int i : close) {
        if (!room.collides(i)) continue;
        const RayHit hit = rayBody(body(i),view.eye,view.forward,reach);
        if (hit.distance < nearest) {
            nearest = hit.distance;
            target = i;
            look(hit);
        }
    }
    trigger = -1;
    for (int i = 0; i < int(room.triggers.size()); ++i) {
        if (instance(room.triggers[i]) == Machine::kNoInstance || hidden(room.triggers[i].object)) continue;
        if (const auto* owner = npc(room.triggers[i]); owner && claimed(owner->id)) continue;
        const RayHit hit = rayBody(volume(room.triggers[i]),view.eye,view.forward,reach);
        if (hit.distance < reach && hit.distance <= nearest + .001f) {
            trigger = i;
            nearest = hit.distance;
            look(hit);
        }
    }
    if (trigger >= 0 || (target >= 0 && target < room.doors)) return;
    for (int i = 0; target >= 0 && i < int(room.clues.size()); ++i) {
        if (target != room.clues[i].body) continue;
        const float radius = room.clues[i].radius;
        vec3 to = clue(i)-view.eye;
        if (dot(to,to) > reach*reach) continue;
        vec3 miss = to - view.forward*dot(to,view.forward);
        if (dot(miss,miss) <= radius*radius) {
            evidence = i;
            return;
        }
    }
    // Só assistir quando o olhar não acertou outra interação. Testar a visibilidade
    // até a tecla real, não até uma caixa ampliada que atravessaria a parede.
    constexpr float switchReach = 2.4f;
    float best = .36f * .36f;
    for (int i = 0; i < int(room.triggers.size()); ++i) {
        const auto& item = room.triggers[i];
        if (!item.lightSwitch) continue;
        const vec3 to = *item.grip - view.eye;
        const float depth = dot(to,view.forward);
        const float squared = dot(to,to);
        if (depth <= 0 || squared > switchReach*switchReach) continue;
        const vec3 miss = to - depth*view.forward;
        const float error = dot(miss,miss);
        if (error >= best || error > .25f*depth*depth ||
            instance(item) == Machine::kNoInstance || hidden(item.object)) continue;
        const float distance = std::sqrt(squared);
        const vec3 direction = to/distance;
        if (sweep(view.eye,direction,distance).distance < distance-.01f) continue;
        trigger = i;
        best = error;
        sight = {*item.grip,-direction};
    }
}

bool Exploration::usable() const {
    if (inspecting()) return true;
    return !focused() && dragging() < 0 && (trigger >= 0 || evidence >= 0 || (target >= 0 && target < room.doors));
}

void Exploration::lose() {
    target = trigger = -1;
    if (!focused()) evidence = -1; // Examinando, o vestígio segura a câmera.
}

void Exploration::interact() {
    if (study) study->open = false;
    else if (inspecting()) inspection = -1;
    else if (!focused() && dragging() < 0) {
        if (trigger >= 0) {
            const Room::Trigger& volume = room.triggers[trigger];
            if (!npc(volume)) used(Handling::Press, volume.grip ? Grip{*volume.grip, sight.normal} : sight);
            Lights host(*this);
            report(machine->trigger(instance(volume),host));
        } else if (evidence >= 0) {
            inspection = evidence;
            examined |= 1u << evidence;
            used(Handling::Take, Grip{clue(evidence),{0,1,0}});
        } else if (target >= 0 && target < room.doors) {
            auto& door = doors[target];
            const bool bolted = !door.open && locked(target);
            if (bolted) tried = target;
            else door.open = !door.open;
            door.blocked = false;
            used(Handling::Grasp, *knob(target,sight.point),target);
        }
    }
}

void Exploration::used(Handling kind, const Grip& grip, int door) {
    lastUse = {kind,grip,door,lastUse.count+1};
}

std::optional<Grip> Exploration::knob(int door, vec3 from) const {
    if (door < 0 || door >= room.doors) return std::nullopt;
    return room.knob(door,body(door),from);
}

// Os números vêm de scene/architecture.py: o puxador fica a 1,0 m do piso e .100 m da borda livre da folha.
Grip RoomGeometry::knob(int, const Body& leaf, vec3 from) const {
    const vec2 side = across(leaf.axis);
    const float facing = dot(xz(from)-leaf.center,side) >= 0 ? 1.f : -1.f;
    const vec2 at = leaf.center + leaf.axis*(leaf.half.x+.025f-.100f) + side*facing*(leaf.half.y+.050f);
    return {{at.x,leaf.bottom+1.0f,at.y},{side.x*facing,0,side.y*facing}};
}

void Exploration::advance(View& view, Movement input, float dt, Audio& audio) {
    for (int i = 0; i < room.doors; ++i) swing(view,i,dt);
    vec2 forward = normalize(xz(view.forward)), right = across(forward);
    const vec2 before = position;
    if (!focused() && !seat) {
        aim(view);
        if (!input.grab) held = -1;
        else if (dragging() < 0 && room.draggable(target)) held = target;
        lowered += std::clamp(float(input.crouch)-lowered,-dt*3.7f,dt*3.7f);
        vec2 dir = right*input.direction.x + forward*input.direction.y;
        const bool moves = dot(dir,dir) > 0;
        float speed = lowered > 0 ? who_.sneak : input.sprint ? who_.run : who_.walk;
        const int pulled = dragging();
        if (moves && pulled >= 0) {
            speed = pulled != held ? tow->speed : room.drags[held-room.doors].speed;
            if (room.floorLayer() >= 0 && !room.removed[room.floorLayer()] && separation(body(room.floorLayer()),body(pulled).center) == vec2(0)) speed *= .78f;
        }
        // Analógico a meio curso anda a meia velocidade; a tecla vale 1 e a diagonal não soma.
        const float share = std::min(1.f,length(input.direction));
        // Tropeça antes do passo: a velocidade lida é a de antes de a intenção trocá-la. O jolt é do passo.
        footing.jolt = 0;
        if (moves && grounded && lowered == 0 && pulled < 0 && input.sprint &&
            room.snag(feet(),normalize(dir)*(dt*speed*share),radius))
            footing.trip(normalize(dir),who_.walk);
        if (footing.stumble > 0) speed = std::min(speed,.5f*who_.walk);
        const vec2 wish = moves ? normalize(dir)*(speed*share) : vec2(0);
        wish_ = wish;
        const float slickness = grounded ? std::max(room.slip(feet(),view.wetness),paintedSlip(room,feet(),view.wetness)) : 0.f;
        const bool slides = footing.step(wish,slickness,who_.walk,dt);
        // Piso firme: o passo de sempre, bit a bit; escorregando, o corpo vai com a velocidade que tem.
        if (slides) walk(view,footing.velocity*dt);
        else if (moves) walk(view,normalize(dir)*(dt*speed*share));
        if (dt > 0) footing.velocity = (position-before)/dt;
        if (grounded && footing.jolt > 0) audio.tread({position.x,floor,position.y},{0,1,0},.25f+.5f*footing.jolt,who_.eye);
    } else {
        footing = {};
        wish_ = {};
    }
    if (!seat) fall(dt);
    float moved = distance(before,position);
    float speed = dt > 0 ? moved/dt : 0;
    float strength = std::min(1.f,speed*.44f)*(1.f-.45f*lowered);
    effort += (strength-effort)*(1.f-std::exp(-13.f*dt));
    float oldGait = gait;
    gait += moved / (.62f + .065f*speed - .20f*lowered);
    if (int(oldGait) != int(gait)) {
        if (gait >= 2) gait -= 2;
        vec2 foot = position + right*(gait < 1 ? -.105f : .105f);
        bool soft = floor == 0 && room.floorLayer() >= 0 && !room.removed[room.floorLayer()] && separation(body(room.floorLayer()),foot) == vec2(0);
        if (grounded) audio.step({foot.x,floor,foot.y},soft,strength);
    }
    vec2 head = position + right*(.024f*effort*std::sin(pi*gait)*who_.sway);
    float y = floor + who_.eye - who_.stoop*glm::smoothstep(0.f,1.f,lowered) + .004f*std::sin(1.64f*float(view.time))*who_.sway
              - .024f*effort*std::cos(2*pi*gait)*who_.sway;
    view.eye = seat ? seat->at+vec3(0,seat->eyes,0) : vec3(head.x,y,head.y);
    if (focused()) {
        float& near = study ? study->focus : focus;
        near += std::clamp(float(inspecting())-near,-dt*4.f,dt*4.f);
        float t = glm::smoothstep(0.f,1.f,near);
        view.zoom = 1 + 1.85f*t;
        view.forward = normalize(glm::mix(oldDirection,normalize((study ? study->point : clue(evidence))-view.eye),t));
        if (study && !study->open && near <= 0) study.reset();
    }
    if (!focused() && dragging() < 0) aim(view);
}

const char* Exploration::action() const {
    if (inspecting()) return "[E] Voltar";
    if (focused()) return nullptr;
    if (held >= 0) return "[WASD] Arrastar   Solte G para largar";
    if (tow) return "[WASD] Arrastar";
    if (trigger >= 0) {
        const auto& item = room.triggers[trigger];
        if (item.lightSwitch) return "[E] Interruptor de luz";
        return npc(item) ? "[E] Falar" : "[E] Acionar";
    }
    if (target >= 0 && target < room.doors) {
        const auto& door = doors[target];
        if (door.blocked) return "Passagem obstruída   [E] Inverter";
        return door.open ? "[E] Fechar porta" : "[E] Abrir porta";
    }
    if (evidence >= 0) return room.clues[evidence].prompt;
    if (room.draggable(target)) return room.drags[target-room.doors].prompt;
    return nullptr;
}

const char* Exploration::observation() const {
    if (study) return study->open ? study->note.c_str() : nullptr;
    if (!inspecting()) return nullptr;
    const auto& clue = room.clues[inspection];
    return (examined & clue.requiresExamined) == clue.requiresExamined ? clue.note : clue.alternative;
}
} // namespace venn
