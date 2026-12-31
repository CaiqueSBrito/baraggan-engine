#include "fallen.hpp"
#include "../render/view.hpp"
#include "../world/room.hpp"
#include "actors.hpp"
#include "creature.hpp"
#include "../animation/motion.hpp"
#include "../world/navigation.hpp"
#include <glm/geometric.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <functional>
#include <map>
#include <numbers>
#include <stdexcept>
#include <string>

namespace venn {
namespace {
using glm::quat;
using glm::vec2;
using glm::vec3;
using Json = nlohmann::json;

constexpr vec3 Up{0, 1, 0};
constexpr float maxSpeed = 4.f;                       // m/s, na velocidade com que o corpo começa a cair.
constexpr float moveTolerance = .05f;                 // m: quanto o dono precisa mover o corpo para recomeçar.
constexpr float seatReach = 1.2f;                     // m, no plano, do quadril ao ponto do piso onde está.
constexpr float hipsHeight = .5f;                     // m acima do piso em que o quadril é posto ao girar.
constexpr float beddedHeight = .2f;                    // m acima do móvel em que o quadril é posto ao deitar.
constexpr float turnStep = std::numbers::pi_v<float> / 4.f;

bool far(vec3 a, vec3 b) { return glm::length(a - b) > moveTolerance; }

// Junta do quadril; vazio em quem não tem uma.
std::optional<vec3> hipsOf(const ragdoll::Figure& fig) {
    const uint32_t hips = fig.rig->roles[motion::Hips];
    if (hips == motion::None) return std::nullopt;
    return fig.world[hips].origin;
}

// Junta que recebe o golpe: o peito mais alto; sem peito, a primeira.
uint32_t chestOf(const ragdoll::Figure& fig) {
    uint32_t best = motion::None;
    for (const uint32_t role : {motion::Chest, motion::Chest2, motion::Chest3, motion::Chest4}) {
        const uint32_t joint = fig.rig->roles[role];
        if (joint != motion::None && (best == motion::None || fig.world[joint].origin.y > fig.world[best].origin.y))
            best = joint;
    }
    return best == motion::None ? 0 : best;
}

std::optional<ragdoll::Impulse> impulseOf(const Downed& d, const ragdoll::Figure& fig) {
    if (d.hit) return d.hit;
    const float force = glm::length(d.push);
    if (!std::isfinite(force) || force <= 0.f) return std::nullopt;
    return ragdoll::Impulse{fig.world[chestOf(fig)].origin, d.push / force, force};
}

vec3 startVelocity(const ragdoll::Figure& fig) {
    const float speed = glm::length(fig.velocity);
    return speed > maxSpeed ? fig.velocity * (maxSpeed / speed) : fig.velocity;
}

// Uma peça arrancada salta para longe do corpo.
vec3 parting(const ragdoll::Figure& fig) {
    const auto& order = fig.rig->order;
    const uint32_t root = *std::ranges::find_if(order, [&](uint32_t j) { return !fig.lost[j]; });
    const vec3 away = (fig.world[root].origin - fig.world[order.front()].origin) * vec3{1, 0, 1};
    const float length = glm::length(away);
    return Up * .8f + (length > 1e-3f ? away * (1.6f / length) : vec3{});
}

// A figura vista cabe onde está: o quadril perto do ponto do piso, à vista dele, e nenhuma junta atrás de um sólido
// visto do quadril.
bool fits(const ragdoll::Figure& fig, vec3 hips, vec3 feet, const Room& room, const View& view) {
    if (glm::length(vec2{hips.x - feet.x, hips.z - feet.z}) > seatReach) return false;
    if (!visible(room, view, feet + Up * .4f, hips)) return false;
    return std::ranges::all_of(fig.world, [&](const ragdoll::Pose& p) { return visible(room, view, hips, p.origin); });
}

// Gira a figura em torno da vertical que passa pelo quadril `from` e a põe com ele em `to`.
ragdoll::Figure spun(const ragdoll::Figure& fig, vec3 from, vec3 to, float angle) {
    const quat q = glm::angleAxis(angle, Up);
    ragdoll::Figure out = fig;
    for (auto& p : out.world) {
        p.origin = to + q * (p.origin - from);
        p.rotation = glm::normalize(q * p.rotation);
    }
    out.velocity = q * fig.velocity;
    return out;
}

// A figura vista fica onde está se couber; senão é levada para `feet` e girada de 45 em 45 graus até caber.
std::optional<ragdoll::Figure> fitting(const ragdoll::Figure& seen, vec3 feet, const Room& room, const View& view) {
    const auto hips = hipsOf(seen);
    if (!hips || fits(seen, *hips, feet, room, view)) return seen;
    const vec3 to = feet + Up * hipsHeight;
    for (int i = 0; i < 8; ++i) {
        ragdoll::Figure candidate = spun(seen, *hips, to, float(i) * turnStep);
        if (fits(candidate, to, feet, room, view)) return candidate;
    }
    return std::nullopt;
}

// O piso sob o quadril: o degrau, na escada; fora dela, a laje ou o terreno.
float floorUnder(const Room& room, vec3 hips) {
    if (const float step = tread(room, hips); step != hips.y) return step;
    const vec2 at = xz(hips);
    const float floor = support(room, at, hips.y, {at, at});
    return std::isfinite(floor) ? floor : hips.y;
}

// A figura de pé, deitada de costas com o quadril logo acima de `at`.
std::optional<ragdoll::Figure> supine(const Actors& actors, const Downed& d) {
    auto fig = actors.figure(d.model, d.feet, d.orientation * glm::angleAxis(-std::numbers::pi_v<float> / 2.f, vec3{1, 0, 0}));
    const auto hips = fig ? hipsOf(*fig) : std::nullopt;
    if (!hips) return std::nullopt;
    const vec3 move = d.feet + Up * beddedHeight - *hips;
    for (auto& p : fig->world) p.origin += move;
    return fig;
}

// Só a superfície do móvel: a caixa de colisão dele vai até a cabeceira, e o corpo ficaria em cima dela.
Room mattress(vec3 at) {
    Room room;
    room.hasNavigation = true;
    const vec2 half{1.5f};
    room.slabs.push_back({xz(at) - half, xz(at) + half, at.y - .3f, at.y});
    return room;
}

} // namespace

struct Fallen::Impl {
    explicit Impl(Actors& a) : actors(a) {}
    struct Entry {
        vec3 start{};   // Onde o dono pôs o corpo quando ele começou a cair.
        vec3 laid{};    // Último ponto que `lay` devolveu.
        bool refused{}; // Não caiu; não se tenta de novo enquanto o dono não o mudar de lugar.
        bool adopt{};   // Veio de `load`: o primeiro `feet` é adotado sem comparar.
        bool replayed{}; // "Ver a queda": cai da figura de pé em `feet`, sem velocidade, como se nunca tivesse caído.
        bool piece{};    // Uma parte arrancada.
        bool moved{};    // O dono pôs o corpo em outro lugar: cai de novo com a figura atual, de onde está.
    };
    Actors& actors;
    ragdoll::Falls falls;
    std::map<std::string, Entry, std::less<>> entries;
    OriginFrame frame; // Base em que `start` e `laid` estão.
};

Fallen::Fallen(Actors& actors) : impl(std::make_unique<Impl>(actors)) {}
Fallen::~Fallen() { impl->actors.replaceFalls(impl->falls,nullptr); }

void Fallen::advance(std::span<const Downed> downed, const Room& room, const View& view, float dt,
                     const std::function<void(std::string_view, vec3)>& lay) {
    auto& p = *impl;
    rebase(view.origin);
    p.actors.setFalls(&p.falls);
    // Quem saiu da lista volta a ser animado.
    std::erase_if(p.entries, [&](const auto& entry) {
        const bool listed = std::ranges::any_of(downed, [&](const Downed& d) { return d.id == entry.first; });
        if (!listed) p.falls.release(entry.first);
        return !listed;
    });
    for (const Downed& d : downed) {
        auto [it, fresh] = p.entries.try_emplace(std::string(d.id));
        Impl::Entry& e = it->second;
        if (!d.piece.empty()) {
            e.piece = true;
            if (!fresh) continue;
            auto fig = p.actors.figure(d.body);
            e.refused = !fig || !p.actors.detach(*fig, d.piece, d.lost) ||
                        !p.falls.start(d.id, *fig, startVelocity(*fig) + parting(*fig), room, view);
            continue;
        }
        if (d.placement && p.falls.adopt(*d.placement, view.origin)) {
            e = {.start = d.feet, .laid = d.feet};
            continue;
        }
        bool start = fresh;
        if (fresh) {
            e.start = e.laid = d.feet;
        } else {
            if (e.adopt) {
                e.adopt = false;
                e.start = e.laid = d.feet;
            } else if (far(d.feet, e.start) && far(d.feet, e.laid)) {
                // O dono o pôs em outro lugar: cai de novo dali, com a figura atual.
                e.start = e.laid = d.feet;
                e.moved = true;
                e.refused = false;
                p.falls.release(d.id);
            }
            start = !p.falls.has(d.id) && !e.refused;
        }
        if (!start) continue;
        // Quem morreu agora cai só quando o clipe `morte` acaba; quem levou o golpe que mata cai na hora.
        if (!d.resting && !d.hit && d.push == vec3{} && p.actors.dying(d.id)) continue;
        const bool rest = d.bedded || (d.resting && !e.replayed && !e.moved);
        std::optional<ragdoll::Figure> fig;
        vec3 velocity{};
        if (d.bedded) {
            fig = supine(p.actors, d);
        } else if (e.replayed) {
            fig = p.actors.figure(d.model, d.feet, d.orientation);
        } else {
            std::optional<ragdoll::Figure> seen;
            if (!rest) seen = p.actors.figure(d.id);
            if (seen) fig = fitting(*seen, d.feet, room, view);
            if (!fig) fig = p.actors.figure(d.model, d.feet, d.orientation);
            if (fig) velocity = startVelocity(*fig);
        }
        if (!fig) {
            e.refused = true;
            e.replayed = e.moved = false;
            continue;
        }
        const bool began = d.bedded ? p.falls.start(d.id, *fig, velocity, mattress(d.feet), view)
                                    : p.falls.start(d.id, *fig, velocity, room, view, impulseOf(d, *fig));
        e.replayed = e.moved = false;
        e.refused = !began;
        if (began && rest) p.falls.finish(d.id);
    }
    p.falls.advance(dt);
    if (!lay) return;
    for (const Downed& d : downed) {
        const auto it = p.entries.find(d.id);
        const auto hips = p.falls.hips(d.id);
        if (it == p.entries.end() || !hips || !d.piece.empty()) continue;
        it->second.laid = {hips->x, floorUnder(room, *hips), hips->z};
        lay(d.id, it->second.laid);
    }
}

void Fallen::replay(std::string_view id) {
    auto& p = *impl;
    const auto it = p.entries.find(id);
    if (it == p.entries.end()) return;
    p.falls.release(id);
    it->second.replayed = true;
    it->second.refused = false;
}

void Fallen::rebase(const OriginFrame& next) {
    auto& p = *impl;
    if (p.frame.global() != next.global()) {
        const glm::vec3 delta = glm::vec3(p.frame.global() - next.global());
        for (auto& entry : p.entries) {
            entry.second.start += delta;
            entry.second.laid += delta;
        }
    }
    p.falls.rebase(next);
    p.frame = next;
}

void Fallen::publish() noexcept { impl->actors.setFalls(&impl->falls); }

void Fallen::clear() {
    impl->falls.clear();
    impl->entries.clear();
}

std::optional<vec3> Fallen::hips(std::string_view id) const { return impl->falls.hips(id); }
std::optional<vec3> Fallen::top(std::string_view id) const { return impl->falls.top(id); }
bool Fallen::settled(std::string_view id) const { return impl->falls.settled(id); }

void Fallen::pools(const Room& room, std::vector<BloodPool>& out) const {
    constexpr float step = .2f;
    for (const auto& [id, entry] : impl->entries) {
        const auto pool = entry.piece ? impl->falls.pool(id) : std::nullopt;
        if (!pool || pool->radius <= 0.f) continue;
        const auto floor = [&](float x, float z) { return floorUnder(room, pool->at + vec3{x, 0, z}); };
        const float at = floor(0, 0);
        // Um degrau ou a beira de uma laje não inclina a poça.
        const auto slope = [&](float x, float z) {
            const float rise = floor(x, z) - floor(-x, -z);
            return std::abs(rise) < 2.f * step ? rise / (2.f * step) : 0.f;
        };
        out.push_back({{pool->at.x, at, pool->at.z}, glm::normalize(vec3{-slope(step, 0), 1.f, -slope(0, step)}), pool->radius});
    }
}

bool Fallen::empty() const {
    return std::ranges::none_of(impl->entries, [&](const auto& e) { return impl->falls.has(e.first); });
}

Json Fallen::save(const OriginFrame& origin) const { return impl->falls.save(origin); }

#ifdef VIGILIA_DEVELOPMENT
// Amostra da prova de adoção: dois corpos reais no mesmo pacote; nunca os vincula a Actors.
Json Fallen::fallingSample(const Room& room, const View& view, vec3 feet) const {
    for (const auto& body : impl->actors.motionBodies()) {
        ragdoll::Falls sample;
        const auto first = impl->actors.figure(body.id, feet, quat{1,0,0,0});
        const auto last = impl->actors.figure(body.id, feet + vec3(1,0,0), quat{1,0,0,0});
        if (first && last && sample.start("qa-1", *first, {}, room, view) && sample.start("qa-2", *last, {}, room, view)) {
            sample.advance(.02f);
            return sample.save(view.origin);
        }
    }
    throw std::runtime_error("A prova de queda requer um elenco com corpo articulado");
}
#endif

void Fallen::load(const Json& in, const Room& room, const View& view) {
    auto next = std::make_unique<Impl>(impl->actors);
    next->frame = view.origin;
    next->falls.load(in, [&](std::string_view model) { return next->actors.rig(model); }, room, view);
    // Quem Falls::load pulou não tem entrada: cai de novo pela regra normal.
    for (const auto& item : in.at("corpos")) {
        const auto& id = item.at("id").get_ref<const std::string&>();
        if (next->falls.has(id)) next->entries.try_emplace(id).first->second.adopt = true;
    }
    impl->actors.replaceFalls(impl->falls,&next->falls);
    impl.swap(next);
}

void Fallen::check(const Json& in, const Room& room, const View& view) const {
    ragdoll::Falls scratch;
    scratch.load(in, [&](std::string_view model) { return impl->actors.rig(model); }, room, view);
}

} // namespace venn
