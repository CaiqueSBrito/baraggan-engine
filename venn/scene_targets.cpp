#include "scene_targets.hpp"
#include "navigation.hpp"
#include "view.hpp"

#include <glm/geometric.hpp>
#include <glm/trigonometric.hpp>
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

constexpr std::string_view wild = "criatura/", device = "aparelho:";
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

vec3 middleOf(const Body& box) { return point(box.center, (box.bottom + box.top) * .5f); }

std::string_view commanded(const Thing& owner) {
    return owner.kind == Kind::Npc ? "a ocorrência comanda este morador." : "a ocorrência comanda este aparelho.";
}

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
    draw_ = nullptr;
    player_ = nullptr;
    room_ = nullptr;
    view_ = nullptr;
}

void SceneTargets::forget() {
    pieces_.clear();
    led_.clear();
    index_.reset();
}

void SceneTargets::frame(View& view) {
    if (!player_) return;
    view_ = &view;
    aim_.reset();
    beings_.reset();
    if (room_->revision != revision_) {
        for (const auto& [id, piece] : pieces_) player_->show(id, true);
        forget();
        player_->lose();
        revision_ = room_->revision;
    }
}

void SceneTargets::add(std::function<void(std::vector<Being>&)> source) { sources_.push_back(std::move(source)); }

const Thing* SceneTargets::thing(const Target& target) const {
    if (target.index >= room_->things.size() || target.serial) return nullptr;
    const Thing& found = room_->things[target.index];
    return found.kind == target.kind ? &found : nullptr;
}

const std::vector<Being>& SceneTargets::beings() const {
    if (beings_) return *beings_;
    auto& all = beings_.emplace();
    for (const auto& source : sources_) source(all);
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
    if (target.kind != Kind::Npc && target.kind != Kind::Creature) return nullptr;
    for (const Being& one : beings())
        if (one.kind == target.kind && one.index == target.index && one.serial == target.serial) return &one;
    return nullptr;
}

std::optional<SceneTargets::Person> SceneTargets::person(const Target& target) const {
    if (same(target, player())) {
        const vec3 feet = player_->feet();
        return Person{feet, std::atan2(view_->forward.x, view_->forward.z), (view_->eye.y - feet.y) / eyes};
    }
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
        if (owner->box) return middleOf(box(*owner));
        if (owner->body >= 0) return middleOf(player_->solid(owner->body));
    }
    return at(target);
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
    if (entity.starts_with(wild)) {
        for (const Being& one : beings())
            if (one.kind == Kind::Creature && one.id == entity.substr(wild.size())) return Target{one.kind, one.index, one.serial};
        return std::nullopt;
    }
    const Thing* found = room_->thing(entity);
    return found ? std::optional(row(*room_, *found)) : std::nullopt;
}

std::string SceneTargets::saved(const Target& target) const {
    if (same(target, player())) return std::string(groups[0].first);
    if (const Thing* owner = thing(target)) return owner->id;
    const Being* one = being(target);
    return one ? std::string(wild).append(one->id) : std::string();
}

std::optional<vec3> SceneTargets::at(const Target& target) const {
    if (target.kind == Kind::Point) return target.point;
    if (const auto who = person(target)) return who->feet;
    const Thing* owner = thing(target);
    if (!owner || owner->kind == Kind::Rule) return std::nullopt;
    if (owner->placed) {
        const auto piece = pieces_.find(owner->id);
        return piece == pieces_.end() ? owner->at : piece->second.at;
    }
    if (owner->body >= 0 && (owner->body == room_->table() || owner->body == room_->chair())) {
        const vec2 step = player_->solid(owner->body).center - room_->bodies[owner->body].center;
        return owner->at + point(step, 0);
    }
    return owner->at;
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
        const Thing* owner = thing(target);
        return owner && !owner->device.empty() && owner->device == group.substr(device.size());
    }
    const Kind kind = kindOf(group);
    if (kind == Kind::None || kind != target.kind) return false;
    return kind == Kind::Player ? same(target, player()) : kind == Kind::Creature ? being(target) != nullptr : thing(target) != nullptr;
}

void SceneTargets::each(std::string_view group, const std::function<void(const Target&)>& visit) const {
    const Kind kind = kindOf(group);
    if (kind == Kind::Player) return visit(player());
    if (kind == Kind::Creature) {
        for (const Being& one : beings()) if (one.kind == kind) visit({one.kind, one.index, one.serial});
        return;
    }
    if (kind == Kind::None && !group.starts_with(device)) return;
    for (const Thing& one : room_->things)
        if (kind != Kind::None ? one.kind == kind : !one.device.empty() && one.device == group.substr(device.size()))
            visit(row(*room_, one));
}

Target SceneTargets::player() const { return {.kind = Kind::Player}; }

const Aim& SceneTargets::aim() const {
    if (aim_) return *aim_;
    const Index& all = index();
    Aim found;
    const vec3 eye = view_->eye, way = view_->forward;
    RayHit hit = player_->sweep(eye, way, sight);
    if (hit.body >= 0 && std::size_t(hit.body) < all.owners.size() && all.owners[hit.body] >= 0)
        found.target = row(*room_, room_->things[all.owners[hit.body]]);
    const auto meet = [&](const Body& box, const Target& owner) {
        // Na mesma distância, a coisa vence a parede em que está. Quem está dentro do volume olha através dele.
        const RayHit next = rayBody(box, eye, way, sight);
        if (next.distance <= 0 || next.distance >= sight || next.distance > hit.distance + .001f) return;
        hit = next;
        found.target = owner;
    };
    for (const int i : all.npcs) {
        const Thing& npc = room_->things[i];
        const Target owner = row(*room_, npc);
        if (!player_->hidden(npc.id) && !player_->claimed(npc.id) && !being(owner)) meet(player_->volume(npc), owner);
    }
    for (const Being& one : beings()) {
        const Target owner{one.kind, one.index, one.serial};
        if (visible(owner)) meet({xz(one.feet), vec2(one.radius), {1, 0}, one.feet.y, one.feet.y + one.height}, owner);
    }
    for (const int i : all.boxes)
        if (const Thing& piece = room_->things[i]; !player_->hidden(piece.id)) meet(box(piece), row(*room_, piece));
    found.metres = hit.distance;
    found.point = eye + way * hit.distance;
    found.surface = hit.distance < sight;
    found.normal = glm::length(hit.normal) > 0 ? hit.normal : -way;
    found.wall = found.surface && std::abs(found.normal.y) < .5f;
    return aim_.emplace(found);
}

bool SceneTargets::sees(const Target& from, const Target& to, float reach, float degrees) const {
    const auto who = person(from);
    const auto place = at(from), goal = middle(to);
    if (!place || !goal || !visible(to)) return false;
    const bool self = from.kind == Kind::Player;
    const vec3 eye = self ? view_->eye : *place + vec3(0, who ? eyes * who->height : .1f, 0);
    const float away = glm::distance(eye, *goal);
    if (away > reach) return false;
    if (away < .001f) return true;
    const vec3 way = (*goal - eye) / away;
    if (who && degrees < 360) {
        const vec3 front = self ? view_->forward : vec3(std::sin(who->yaw), 0, std::cos(who->yaw));
        if (glm::dot(way, front) < std::cos(glm::radians(degrees * .5f))) return false;
    }
    const RayHit hit = player_->sweep(eye, way, away, 0, thing(from));
    const Thing* owner = thing(to);
    if (owner && owner->body >= 0 && hit.body >= owner->body && hit.body < owner->body + owner->bodies) return true;
    // O ponto pode estar na face da parede, e a lâmpada, dentro da luminária.
    float slack = .05f;
    if (to.kind == Kind::Light)
        slack = room_->lightRadii[std::size_t(std::ranges::find(room_->lightIds, owner->id) - room_->lightIds.begin())];
    return hit.distance >= away - slack;
}

bool SceneTargets::reaches(const Target& from, const Target& to) const {
    const auto start = at(from), goal = at(to);
    return start && goal && player_->reaches(*view_, *start, *goal);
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
    room_->reindex();
    ++room_->shifted;
    draw_(owner.id, piece.at, owner.yaw, hidden ? 0.f : owner.scale);
}

std::string_view SceneTargets::show(const Target& target, bool visible) {
    const Thing* owner = thing(target);
    if (!owner || !(owner->kind == Kind::Npc || owner->placed))
        return "só um NPC ou uma peça da Biblioteca pode sumir. A peça da planta faz parte da casa.";
    if (player_->claimed(owner->id)) return commanded(*owner);
    if (player_->hidden(owner->id) != visible) return {};
    player_->show(owner->id, visible);
    if (owner->placed) apply(*owner, touch(*owner));
    return {};
}

std::string_view SceneTargets::move(const Target& target, const Target& to) {
    const Thing* owner = thing(target);
    const bool self = same(target, player());
    if (!self && (!owner || !(owner->kind == Kind::Npc || owner->placed)))
        return "só o jogador, um NPC ou uma peça da Biblioteca muda de lugar.";
    if (!self && player_->claimed(owner->id)) return commanded(*owner);
    const auto goal = at(to);
    const auto floor = goal ? player_->ground(*goal) : std::nullopt;
    if (!floor) return "não há piso no lugar escolhido. Escolha outro.";
    const vec3 feet{goal->x, *floor, goal->z};
    if (self) player_->put(*view_, feet);
    else if (owner->kind == Kind::Npc) {
        if (!player_->put(owner->id, feet)) led_.insert(owner->id);
    } else {
        Piece& piece = touch(*owner);
        piece.at = feet;
        apply(*owner, piece);
    }
    return {};
}

void SceneTargets::save(nlohmann::json& out) const {
    const auto moved = [&](const std::string& id, vec3 at) { out["movidos"][id] = {at.x, at.y, at.z}; };
    for (const Thing& one : room_->things)
        if (player_->hidden(one.id)) out["escondidos"].push_back(one.id);
    for (const auto& [id, piece] : pieces_)
        if (piece.at != room_->thing(id)->at) moved(id, piece.at);
    for (const auto& id : led_) moved(id, player_->spot(*room_->thing(id)).feet);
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
        } else {
            need(name == "movidos" && all.is_object());
            for (const auto& [id, at] : all.items()) {
                known(id);
                need(at.is_array() && at.size() == 3 && std::ranges::all_of(at, [](const nlohmann::json& metres) {
                    return metres.is_number() && std::abs(metres.get<double>()) <= 10000;
                }));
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
    if (!in.is_null()) {
        const auto unseen = in.value("escondidos", nlohmann::json::array());
        for (const auto& saved : unseen) {
            const Thing& owner = *room_->thing(saved.get_ref<const std::string&>());
            player_->show(owner.id, false);
            if (owner.placed) touch(owner);
        }
        const auto moved = in.value("movidos", nlohmann::json::object());
        for (const auto& [id, at] : moved.items()) {
            const Thing& owner = *room_->thing(id);
            const vec3 feet{at[0].get<float>(), at[1].get<float>(), at[2].get<float>()};
            if (owner.placed) touch(owner).at = feet;
            else if (!player_->put(id, feet)) led_.insert(id);
        }
    }
    for (const auto& [id, piece] : pieces_) apply(*room_->thing(id), piece);
    aim_.reset();
    beings_.reset();
}

} // namespace venn
