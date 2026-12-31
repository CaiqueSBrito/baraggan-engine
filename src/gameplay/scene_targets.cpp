#include "scene_targets.hpp"
#include "snapshot.hpp"
#include "exploration.hpp"
#include "devices.hpp"
#include "../world/navigation.hpp"
#include "../render/view.hpp"

#include <glm/geometric.hpp>
#include <glm/trigonometric.hpp>
#include <glm/vector_relational.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace venn {
namespace {
using glm::vec2;
using glm::vec3;
using Kind = Target::Kind;

constexpr std::string_view wild = "criatura/", left = "colocado/", device = "aparelho:";
constexpr std::pair<std::string_view, Kind> groups[] = {
    {"jogador", Kind::Player}, {"npc", Kind::Npc}, {"criatura", Kind::Creature},
    {"porta", Kind::Door}, {"luz", Kind::Light}, {"objeto", Kind::Object}};
// Partes da altura: olhos e meio do corpo.
constexpr float eyes = .93f, chest = .59f;
constexpr float sight = 100; // Metros.

Kind kindOf(std::string_view group) {
    const auto found = std::ranges::find(groups, group, &std::pair<std::string_view, Kind>::first);
    return found == std::end(groups) ? Kind::None : found->second;
}

vec3 unit(vec3 v) { return v / std::sqrt(glm::dot(v, v)); }
vec3 middleOf(const Body& box) { return point(box.center, (box.bottom + box.top) * .5f); }

constexpr std::string_view commanded = "a ocorrência comanda este morador.";

Target row(const Room& room, const Thing& thing) { return {thing.kind, std::uint32_t(&thing - room.things.data()), 0}; }
} // namespace

void SceneTargets::open(Exploration& player, Room& room, View& view, Draw draw) {
    player_ = &player;
    room_ = &room;
    draw_ = std::move(draw);
    revision_ = room.revision;
    frame(view);
}

void SceneTargets::close() {
    pending_.reset();
    if (!player_) return;
    if (room_->revision == revision_) // Senão o editor já refez a casa pela planta.
        for (auto& [id, piece] : pieces_) {
            const Thing& owner = *room_->thing(id);
            player_->show(id, true);
            piece.at = owner.at;
            apply(owner, piece);
        }
    forget();
    sources_.clear();
    beings_.reset();
    aim_.reset();
    surface_.reset();
    draw_ = nullptr;
    glide_ = nullptr;
    player_ = nullptr;
    room_ = nullptr;
    view_ = nullptr;
}

void SceneTargets::translate(glm::vec3 d) {
    const glm::vec2 h(d.x, d.z);
    for (auto& entry : pieces_) {
        Piece& piece = entry.second;
        piece.at += d;
        if (piece.grip) *piece.grip += d;
        piece.box.center += h;
    }
    beings_.reset();
    index_.reset();
    aim_.reset();
    surface_.reset();
}

void SceneTargets::forget() {
    pieces_.clear();
    pulses_.clear();
    led_.clear();
    index_.reset();
}

const HeightGrid* SceneTargets::heightGrid() const { return room_->heightGrid.get(); }

void SceneTargets::frame(View& view) {
    if (!player_) return;
    view_ = &view;
    aim_.reset();
    surface_.reset();
    beings_.reset();
    if (room_->revision != revision_) {
        for (const auto& [id, piece] : pieces_) player_->show(id, true);
        forget();
        player_->lose();
        revision_ = room_->revision;
    }
}

void SceneTargets::add(std::function<void(std::vector<Being>&)> source, Strike strike) {
    sources_.push_back({std::move(source), std::move(strike)});
    changed();
}

const Thing* SceneTargets::thing(const Target& target) const {
    if (target.index >= room_->things.size() || target.serial) return nullptr;
    const Thing& found = room_->things[target.index];
    return found.kind == target.kind ? &found : nullptr;
}

void SceneTargets::changed() {
    beings_.reset();
    aim_.reset();
    surface_.reset();
}

const std::vector<Being>& SceneTargets::beings() const {
    if (beings_) return *beings_;
    auto& all = beings_.emplace();
    for (const auto& source : sources_) {
        const std::size_t before = all.size();
        source.beings(all);
        if (source.strike) for (Being& one : std::span(all).subspan(before)) one.shaped = true;
    }
    std::erase_if(all, [&](Being& one) {
        if (one.kind != Kind::Npc) return false;
        const Thing* placed = room_->thing(one.id);
        if (!placed || placed->kind != Kind::Npc) return true;
        const Target target = row(*room_, *placed);
        one.index = target.index;
        one.serial = target.serial;
        return false;
    });
    return all;
}

const Being* SceneTargets::being(const Target& target) const {
    if (target.kind != Kind::Npc && target.kind != Kind::Creature && target.kind != Kind::Placed) return nullptr;
    for (const Being& one : beings())
        if (one.kind == target.kind && one.index == target.index && one.serial == target.serial) return &one;
    return nullptr;
}

std::optional<SceneTargets::Person> SceneTargets::person(const Target& target) const {
    if (same(target, player())) {
        const vec3 feet = player_->feet();
        return Person{feet, std::atan2(view_->forward.x, view_->forward.z), (view_->eye.y - feet.y) / eyes};
    }
    if (target.kind == Kind::Placed) return std::nullopt;
    if (const Being* one = being(target)) return Person{one->feet, one->yaw, one->height};
    const Thing* npc = target.kind == Kind::Npc ? thing(target) : nullptr;
    if (!npc) return std::nullopt;
    const auto now = player_->spot(*npc);
    return Person{now.feet, now.yaw, npc->box->top - npc->box->bottom};
}

bool SceneTargets::visible(const Target& target) const {
    if (const Being* one = being(target); one && !one->visible) return false;
    const Thing* owner = thing(target);
    return !owner || !player_->hidden(owner->id);
}

Body SceneTargets::shifted(const Thing& owner, const Piece& piece) {
    const vec3 step = piece.at - owner.at;
    Body box = piece.box;
    box.center += xz(step);
    box.bottom += step.y;
    box.top += step.y;
    return box;
}

Body SceneTargets::box(const Thing& owner) const {
    const auto piece = pieces_.find(owner.id);
    return piece == pieces_.end() ? *owner.box : shifted(owner, piece->second);
}

std::optional<vec3> SceneTargets::middle(const Target& target) const {
    if (const auto who = person(target)) return who->feet + vec3(0, chest * who->height, 0);
    if (const Thing* owner = thing(target)) {
        if (!owner->device.empty())
            if (const auto center = centerOf(room_->devices, owner->id, *at(target))) return center;
        if (owner->box) return middleOf(box(*owner));
        if (owner->body >= 0) return middleOf(player_->solid(owner->body));
    }
    if (const Being* one = being(target)) return one->feet + vec3(0, one->height * .5f, 0);
    return at(target);
}

std::optional<vec3> SceneTargets::grip(const Target& target) const {
    const Being* one = being(target);
    return one ? one->grip : std::nullopt;
}

const SceneTargets::Index& SceneTargets::index() const {
    if (index_) return *index_;
    auto& all = index_.emplace();
    all.owners.assign(room_->bodies.size(), -1);
    for (int i = 0; i < int(room_->things.size()); ++i) {
        const Thing& one = room_->things[i];
        if (one.kind == Kind::Npc) {
            if (std::ranges::contains(room_->npcs, one.id, &PlacedActor::id) ||
                std::ranges::contains(room_->triggers, one.id, &Room::Trigger::object)) all.npcs.push_back(i);
        } else if (one.box) all.boxes.push_back(i);
        else if (one.body >= 0) std::fill_n(all.owners.begin() + one.body, one.bodies, i);
    }
    return all;
}

std::optional<Target> SceneTargets::named(std::string_view entity) const {
    if (entity == groups[0].first) return player();
    for (const auto& [prefix, kind] : {std::pair{wild, Kind::Creature}, std::pair{left, Kind::Placed}}) {
        if (!entity.starts_with(prefix)) continue;
        for (const Being& one : beings())
            if (one.kind == kind && one.id == entity.substr(prefix.size())) return Target{one.kind, one.index, one.serial};
        return std::nullopt;
    }
    const Thing* found = room_->thing(entity);
    return found ? std::optional(row(*room_, *found)) : std::nullopt;
}

std::string SceneTargets::saved(const Target& target) const {
    if (same(target, player())) return std::string(groups[0].first);
    if (const Thing* owner = thing(target)) return owner->id;
    const Being* one = being(target);
    return one ? std::string(one->kind == Kind::Placed ? left : wild).append(one->id) : std::string();
}

std::optional<vec3> SceneTargets::at(const Target& target) const {
    if (target.kind == Kind::Point) return target.point;
    if (const auto who = person(target)) return who->feet;
    if (const Being* one = being(target)) return one->feet;
    const Thing* owner = thing(target);
    if (!owner || owner->kind == Kind::Rule) return std::nullopt;
    if (owner->placed) {
        const auto piece = pieces_.find(owner->id);
        const vec3 rest = piece == pieces_.end() ? owner->at : piece->second.at;
        if (owner->body < 0) return carry_ && piece == pieces_.end() ? carry_(rest) : rest;
        // Diferente só enquanto o jogador a arrasta.
        return rest + point(player_->solid(owner->body).center - room_->bodies[owner->body].center, 0);
    }
    if (room_->draggable(owner->body)) {
        const vec2 step = player_->solid(owner->body).center - room_->bodies[owner->body].center;
        return owner->at + point(step, 0);
    }
    return owner->body < 0 && carry_ ? carry_(owner->at) : owner->at;
}

Targets::About SceneTargets::about(const Target& target) const {
    if (const Being* one = being(target)) return {one->id, one->name, one->note, one->alive, one->visible};
    if (const Thing* owner = thing(target)) return {owner->id, name(target), {}};
    return {};
}

std::string_view SceneTargets::name(const Target& target) const {
    if (target.kind == Kind::Point) return "ponto";
    if (same(target, player())) return player_->who().name;
    if (const Being* one = being(target)) return one->name;
    const Thing* owner = thing(target);
    return owner ? std::string_view(owner->name) : std::string_view();
}

bool SceneTargets::in(const Target& target, std::string_view group) const {
    if (group.starts_with(device)) {
        if (const Thing* owner = thing(target)) return !owner->device.empty() && owner->device == group.substr(device.size());
    }
    const Kind kind = kindOf(group);
    if (kind == Kind::None) {
        const Being* one = being(target);
        return one && !one->group.empty() && one->group == group;
    }
    if (kind != target.kind) return false;
    return kind == Kind::Player ? same(target, player()) : kind == Kind::Creature ? being(target) != nullptr : thing(target) != nullptr;
}

void SceneTargets::each(std::string_view group, const std::function<void(const Target&)>& visit) const {
    const Kind kind = kindOf(group);
    if (kind == Kind::Player) return visit(player());
    if (kind == Kind::Creature) {
        for (const Being& one : beings()) if (one.kind == kind) visit({one.kind, one.index, one.serial});
        return;
    }
    if (kind == Kind::None) {
        for (const Being& one : beings()) if (!one.group.empty() && one.group == group) visit({one.kind, one.index, one.serial});
        if (!group.starts_with(device)) return;
    }
    for (const Thing& one : room_->things)
        if (kind != Kind::None ? one.kind == kind : !one.device.empty() && one.device == group.substr(device.size()))
            visit(row(*room_, one));
}

Target SceneTargets::player() const { return {.kind = Kind::Player}; }

const Aim& SceneTargets::aim() const {
    return aim_ ? *aim_ : aim_.emplace(cast(view_->eye, unit(view_->forward), sight));
}

const Aim& SceneTargets::surface() const {
    return surface_ ? *surface_ : surface_.emplace(cast(view_->eye, unit(view_->forward), sight, false));
}

namespace {
// O contato do raio com uma caixa, se vem antes do que já se achou. Na mesma distância, a coisa vence a parede em que está.
// Quem está dentro do volume olha através dele.
bool meet(const Body& box, vec3 eye, vec3 way, float reach, RayHit& hit) {
    const RayHit next = rayBody(box, eye, way, reach);
    if (next.distance <= 0 || next.distance >= reach || next.distance > hit.distance + .001f) return false;
    hit = next;
    return true;
}
Aim aimed(const Target& target, const RayHit& hit, vec3 eye, vec3 way, float reach) {
    Aim found{.target = target, .metres = hit.distance, .point = eye + way * hit.distance,
              .normal = glm::length(hit.normal) > 0 ? hit.normal : -way, .surface = hit.distance < reach};
    found.wall = found.surface && std::abs(found.normal.y) < .5f;
    return found;
}
} // namespace

Target SceneTargets::ownerOf(const RayHit& hit) const {
    const Index& all = index();
    if (hit.body < 0 || std::size_t(hit.body) >= all.owners.size() || all.owners[hit.body] < 0) return {};
    return row(*room_, room_->things[all.owners[hit.body]]);
}

void SceneTargets::meetOthers(vec3 eye, vec3 way, float reach, bool shaped, RayHit& hit, Target& found) const {
    for (const Being& one : beings())
        if (one.body >= 0 && one.body == hit.body) found = {one.kind, one.index, one.serial};
    for (const int i : index().npcs) {
        const Thing& npc = room_->things[i];
        const Target owner = row(*room_, npc);
        if (!player_->hidden(npc.id) && !player_->claimed(npc.id) && !being(owner) && meet(player_->volume(npc), eye, way, reach, hit))
            found = owner;
    }
    const auto volume = [](const Being& one) {
        return Body{xz(one.feet), vec2(one.radius), {1, 0}, one.feet.y, one.feet.y + one.height};
    };
    const Being* first = nullptr;
    for (const Being& one : beings()) {
        const Target owner{one.kind, one.index, one.serial};
        if (one.radius <= 0 || (one.shaped && !shaped) || !visible(owner)) continue;
        if (meet(volume(one), eye, way, reach, hit)) found = owner;
        if (same(found, owner)) first = &one;
    }
    // O volume de quem caiu é folgado, e uma criatura pequena em cima da pessoa cabe inteira dentro dele: vale ela, enquanto vive.
    if (!first) return;
    const Body around = volume(*first);
    float nearest = reach;
    for (const Being& one : beings()) {
        const Target owner{one.kind, one.index, one.serial};
        if (&one == first || !one.alive || one.radius >= first->radius || (one.shaped && !shaped) || !visible(owner)) continue;
        const RayHit inner = rayBody(volume(one), eye, way, reach);
        const vec3 at = eye + way * inner.distance;
        if (inner.distance <= 0 || inner.distance >= nearest || at.y < around.bottom || at.y > around.top ||
            glm::any(glm::greaterThan(glm::abs(xz(at) - around.center), around.half))) continue;
        nearest = inner.distance;
        hit = inner;
        found = owner;
    }
}

Aim SceneTargets::cast(vec3 eye, vec3 way, float reach, bool others) const {
    RayHit hit = player_->sweep(eye, way, reach);
    Target found = ownerOf(hit);
    if (others) meetOthers(eye, way, reach, true, hit, found);
    for (const int i : index().boxes)
        if (const Thing& piece = room_->things[i]; !player_->hidden(piece.id) && meet(box(piece), eye, way, reach, hit))
            found = row(*room_, piece);
    return aimed(found, hit, eye, way, reach);
}

SceneTargets::Shot SceneTargets::shoot(vec3 eye, vec3 way, float reach,
                                       const std::function<void(const Target&, const Aim&)>& through) const {
    RayHit hit = player_->sweep(eye, way, reach);
    Target found = ownerOf(hit);
    Shot shot{.solid = hit.distance, .structure = !found};
    meetOthers(eye, way, reach, false, hit, found);
    shot.structure &= hit.distance == shot.solid;
    for (const auto& source : sources_) if (source.strike)
        if (const auto touch = source.strike(eye, way, hit.distance)) {
            hit = {touch->metres};
            shot.structure = false;
            found = touch->who;
            shot.part = touch->part;
        }
    for (const int i : index().boxes) {
        const Thing& piece = room_->things[i];
        RayHit crossed{hit.distance};
        if (player_->hidden(piece.id) || !meet(box(piece), eye, way, reach, crossed)) continue;
        const Target owner = row(*room_, piece);
        through(owner, aimed(owner, crossed, eye, way, reach));
    }
    shot.met = aimed(found, hit, eye, way, reach);
    return shot;
}

bool SceneTargets::sees(const Target& from, const Target& to, float reach, float degrees) const {
    const auto who = person(from);
    const auto place = at(from), goal = middle(to);
    if (!place || !goal || !visible(to)) return false;
    const bool self = from.kind == Kind::Player;
    const vec3 eye = self ? view_->eye : *place + vec3(0, who ? eyes * who->height : .1f, 0);
    const float away = glm::distance(eye, *goal);
    const Being* seen = being(to);
    if (away > reach || (seen && seen->reach > 0 && away > seen->reach)) return false;
    if (away < .001f) return true;
    const vec3 way = (*goal - eye) / away;
    const Being* left = from.kind == Kind::Placed ? being(from) : nullptr;
    if ((who || left) && degrees < 360) {
        const float yaw = who ? who->yaw : left->yaw;
        const vec3 front = self ? view_->forward : vec3(std::sin(yaw), 0, std::cos(yaw));
        if (glm::dot(way, front) < std::cos(glm::radians(degrees * .5f))) return false;
    }
    // A caixa de colisão cobre reentrâncias do móvel (tampo sob a tampa aberta, prateleira): um ponto pousado ali é
    // visto por cima dela.
    vec3 spot = *goal;
    if (seen && seen->height == 0) for (int i = room_->doors; i < int(room_->bodies.size()); ++i) {
        if (!active(*room_, i)) continue;
        const Body body = posed(*room_, *view_, i);
        const vec2 offset = glm::abs(local(body, spot));
        if (offset.x <= body.half.x && offset.y <= body.half.y && body.bottom <= spot.y && body.top > spot.y &&
            body.top < goal->y + .6f) spot.y = body.top + .01f;
    }
    const float path = glm::distance(eye, spot);
    const RayHit hit = player_->sweep(eye, (spot - eye) / path, path, 0, thing(from));
    const Thing* owner = thing(to);
    if (owner && owner->body >= 0 && hit.body >= owner->body && hit.body < owner->body + owner->bodies) return true;
    // O ponto pode estar na face da parede, e a lâmpada, dentro da luminária.
    float slack = .05f;
    if (to.kind == Kind::Light)
        slack = room_->lightRadii[std::size_t(std::ranges::find(room_->lightIds, owner->id) - room_->lightIds.begin())];
    return hit.distance >= path - slack;
}

bool SceneTargets::reaches(const Target& from, const Target& to) const {
    const auto start = at(from), goal = at(to);
    return start && goal && player_->reaches(*view_, *start, *goal, from.kind == Kind::Npc);
}

SceneTargets::Piece& SceneTargets::touch(const Thing& owner) {
    const auto [piece, fresh] = pieces_.try_emplace(owner.id);
    if (fresh) {
        const auto grip = room_->grips.find(owner.id);
        piece->second = {owner.at, owner.box ? *owner.box : room_->bodies[owner.body],
                         grip == room_->grips.end() ? std::nullopt : std::optional(grip->second)};
    }
    return piece->second;
}

void SceneTargets::apply(const Thing& owner, const Piece& piece) {
    const bool hidden = player_->hidden(owner.id);
    const Body now = shifted(owner, piece);
    if (owner.body >= 0) {
        room_->bodies[owner.body] = now;
        room_->removed[owner.body] = hidden;
    }
    std::optional<vec3> grip;
    if (piece.grip) room_->grips[owner.id] = *(grip = *piece.grip + piece.at - owner.at);
    for (auto& trigger : room_->triggers)
        if (trigger.object == owner.id) {
            trigger.volume = now;
            trigger.grip = grip;
        }
    if (owner.body >= 0) { // Quem só se vê não muda o caminho de ninguém.
        room_->reindex();
        ++room_->shifted;
    }
    if (draw_) draw_(owner.id, piece.at, owner.yaw, hidden ? 0.f : owner.scale);
}

std::string_view SceneTargets::show(const Target& target, bool visible) {
    const Thing* owner = thing(target);
    if (!owner || !(owner->kind == Kind::Npc || owner->placed))
        return "só um NPC ou uma peça da Biblioteca pode sumir. A peça da planta faz parte da casa.";
    if (player_->claimed(owner->id)) return commanded;
    if (player_->hidden(owner->id) != visible) return {};
    player_->show(owner->id, visible);
    if (owner->placed) apply(*owner, touch(*owner));
    return {};
}

std::string_view SceneTargets::pulse(const Target& target, float amplitude, float seconds) {
    const Thing* owner = thing(target);
    if (!owner || !owner->placed) return "só uma peça da Biblioteca pode pulsar.";
    const auto now = pulses_.find(owner->id);
    if (amplitude <= 0 || seconds <= 0) {
        if (now == pulses_.end()) return {};
        pulses_.erase(now);
        apply(*owner, touch(*owner));
        return {};
    }
    touch(*owner);
    Pulse& pulse = now == pulses_.end() ? pulses_[owner->id] : now->second; // A fase continua.
    pulse.amplitude = amplitude;
    pulse.seconds = seconds;
    return {};
}

void SceneTargets::advance(float dt) {
    constexpr float seen = 30; // Metros: mais longe, o movimento não se distingue.
    for (auto& [id, pulse] : pulses_) {
        pulse.phase = std::fmod(pulse.phase + dt / pulse.seconds, 1.f);
        const Thing& owner = *room_->thing(id);
        const vec3 at = pieces_.at(id).at;
        if (player_->hidden(id) || glm::distance(at, view_->eye) > seen) continue;
        const Draw& draw = glide_ ? glide_ : draw_;
        const float swell = .5f - .5f * std::cos(glm::radians(360.f) * pulse.phase);
        if (draw) draw(id, at, owner.yaw, owner.scale * (1 + pulse.amplitude * swell));
    }
}

void SceneTargets::requestTeleport(NodeCall& call, const Target& to, std::string_view node) {
    if (pending_) return call.stop(std::string(node) + ": o jogador já está mudando de lugar.");
    const auto goal = at(to);
    if (!goal) return call.stop(std::string(node) + ": o destino não existe mais.");
    const auto destination = view_->origin.toGlobal(LocalPoint{*goal});
    if (const auto& grid = room_->heightGrid) grid->prefetch({destination.value.x, destination.value.z});
    pending_ = Transfer{call.park(), destination, node};
}

bool SceneTargets::finishTeleport() {
    if (!pending_) return true;
    const auto request = *pending_;
    const auto& p = request.destination.value;
    const auto ready = room_->heightGrid ? room_->heightGrid->availability({p.x,p.z}) : HeightGrid::Availability::Ready;
    if (ready == HeightGrid::Availability::Pending) return false;
    const bool unreadable = ready == HeightGrid::Availability::Failed;
    pending_.reset(); // A continuação pode pedir outro salto para a próxima barreira.
    std::string error;
    player_->complete(request.ticket, [&]() -> std::string_view {
        if (unreadable) return "Não foi possível ler o terreno de destino.";
        const auto point = view_->origin.toLocal(request.destination).value;
        const auto cause = move(player(), {.kind = Kind::Point, .point = point});
        if (!cause.empty()) {
            error = std::string(request.node) + ": " + std::string(cause);
            return error;
        }
        changed();
        return {};
    });
    return true;
}

std::string_view SceneTargets::move(const Target& target, const Target& to) {
    const Thing* owner = thing(target);
    const bool self = same(target, player());
    if (!self && (!owner || !(owner->kind == Kind::Npc || owner->placed)))
        return "só o jogador, um NPC ou uma peça da Biblioteca muda de lugar.";
    if (!self && player_->claimed(owner->id)) return commanded;
    const auto goal = at(to);
    const auto floor = goal ? player_->ground(*goal) : std::nullopt;
    if (!floor) return "não há piso no lugar escolhido. Escolha outro.";
    const vec3 feet{goal->x, *floor, goal->z};
    if (self) {
        if (!player_->canStand(feet)) return "não há espaço para o jogador no lugar escolhido. Escolha outro.";
        player_->put(*view_, feet);
    }
    else if (owner->kind == Kind::Npc) {
        if (!player_->put(owner->id, feet)) led_.insert(owner->id);
    } else put(*owner, feet);
    return {};
}

void SceneTargets::put(const Thing& owner, vec3 feet) {
    Piece& piece = touch(owner);
    piece.at = feet;
    apply(owner, piece);
}

void SceneTargets::save(nlohmann::json& out) const {
    const auto moved = [&](const std::string& id, vec3 at) { out["movidos"][id] = snapshot::writePoint(view_->origin,at); };
    for (const Thing& one : room_->things)
        if (player_->hidden(one.id)) out["escondidos"].push_back(one.id);
    for (const auto& [id, piece] : pieces_)
        if (piece.at != room_->thing(id)->at) moved(id, piece.at);
    for (const auto& id : led_) moved(id, player_->spot(*room_->thing(id)).feet);
    for (const auto& [id, pulse] : pulses_) out["pulsos"][id] = {pulse.amplitude, pulse.seconds};
}

void SceneTargets::check(const nlohmann::json& in) const {
    const auto need = [](bool right) {
        if (!right) throw std::invalid_argument("a parte \"alvos\" do arquivo está errada");
    };
    const auto known = [&](const std::string& id) {
        const Thing* owner = room_->thing(id);
        if (!owner || !(owner->kind == Kind::Npc || owner->placed))
            throw std::invalid_argument("uma regra mudou \"" + id + "\", que não existe mais neste lugar");
    };
    need(in.is_object());
    for (const auto& [name, all] : in.items()) {
        if (name == "escondidos") {
            need(all.is_array());
            for (const auto& id : all) {
                need(id.is_string());
                known(id.get_ref<const std::string&>());
            }
        } else if (name == "pulsos") {
            need(all.is_object());
            for (const auto& [id, pulse] : all.items()) {
                known(id);
                need(room_->thing(id)->placed && pulse.is_array() && pulse.size() == 2 && pulse[0].is_number() &&
                     pulse[1].is_number() && pulse[0] > 0 && pulse[1] > 0);
            }
        } else {
            need(name == "movidos" && all.is_object());
            for (const auto& [id, at] : all.items()) {
                known(id);
                need(snapshot::savedPoint(at, room_->heightGrid.get()));
            }
        }
    }
}

void SceneTargets::load(const nlohmann::json& in) {
    // O que o arquivo não cita volta à planta.
    for (const Thing& one : room_->things) player_->show(one.id, true);
    for (auto& [id, piece] : pieces_) piece.at = room_->thing(id)->at;
    for (const auto& id : led_) player_->replant(id);
    led_.clear();
    pulses_.clear();
    if (!in.is_null()) {
        const auto beating = in.value("pulsos", nlohmann::json::object());
        for (const auto& [id, pulse] : beating.items()) {
            touch(*room_->thing(id));
            pulses_[id] = {pulse[0].get<float>(), pulse[1].get<float>()};
        }
        const auto unseen = in.value("escondidos", nlohmann::json::array());
        for (const auto& saved : unseen) {
            const Thing& owner = *room_->thing(saved.get_ref<const std::string&>());
            player_->show(owner.id, false);
            if (owner.placed) touch(owner);
        }
        const auto moved = in.value("movidos", nlohmann::json::object());
        for (const auto& [id, at] : moved.items()) {
            const Thing& owner = *room_->thing(id);
            const vec3 feet = snapshot::readPoint(view_->origin,at);
            if (owner.placed) touch(owner).at = feet;
            else if (!player_->put(id, feet)) led_.insert(id);
        }
    }
    for (const auto& [id, piece] : pieces_) apply(*room_->thing(id), piece);
    changed();
}

} // namespace venn
