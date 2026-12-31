#include "population.hpp"
#include "height_ray.hpp"
#include "../actors/creature.hpp"
#include "../render/renderer.hpp"
#include <limits>
#ifdef VIGILIA_DEVELOPMENT
#include <format>
#include <nlohmann/json.hpp>
#endif
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace venn {
namespace {

constexpr float kStep = 1.f / 30.f;
constexpr int kMaxSteps = 3;
constexpr float kSightRange = 140.f;          // metros; além disso ninguém surge nem some à vista
constexpr float kSightHalfAngle = 1.0821041f; // 62 graus, em radianos
constexpr float kTallBody = 2.3f;             // corpo parado mais alto que isso tapa a vista
constexpr float kPlayerRadius = .35f, kOtherRadius = .3f, kOtherRange = 120.f;
constexpr float kPersonTop = 1.8f, kHeadlightHeight = .62f;
constexpr float kHeadlightDrop = .10471976f;  // 6 graus para baixo
constexpr float kHeadlightPower = 9.f, kShotReach = 60.f;
constexpr float kHornReach = 36.f, kAudible = .32f;
constexpr float kBeamReach = 30.f, kBeamCos = .8660254f, kPeripheral = -.18f;

const City& checkedCity(const std::shared_ptr<const City>& city) {
    if (!city) throw std::runtime_error("População sem cidade no cenário");
    return *city;
}

// Verdadeiro se o segmento em planta cruza a caixa orientada do corpo (`axis` é o X local).
bool crosses(const Body& body, glm::vec2 a, glm::vec2 b) {
    const glm::vec2 axis = body.axis, side(-axis.y, axis.x);
    const glm::vec2 pa = a - body.center, pb = b - body.center;
    float t0 = 0, t1 = 1;
    for (int k = 0; k < 2; ++k) {
        const glm::vec2 n = k == 0 ? axis : side;
        const float h = k == 0 ? body.half.x : body.half.y;
        const float da = glm::dot(pa, n), dd = glm::dot(pb, n) - da;
        if (std::abs(dd) < 1e-6f) {
            if (std::abs(da) > h) return false;
            continue;
        }
        float ta = (-h - da) / dd, tb = (h - da) / dd;
        if (ta > tb) std::swap(ta, tb);
        t0 = std::max(t0, ta);
        t1 = std::min(t1, tb);
        if (t0 > t1) return false;
    }
    return true;
}

// Falso se o ponto está longe, fora do cone da vista ou atrás de um corpo alto que tapa o segmento em planta.
bool visible(const Room& room, glm::vec3 eye, glm::vec3 forward, glm::vec3 point, float slack) {
    const glm::vec3 d = point - eye;
    const float dist = glm::length(d);
    if (dist > kSightRange) return false;
    const glm::vec2 plan(d.x, d.z), fwd = glm::normalize(glm::vec2(forward.x, forward.z));
    const float len = glm::length(plan);
    if (len > 1e-4f) {
        const float cosine = std::clamp(glm::dot(plan / len, fwd), -1.f, 1.f);
        if (std::acos(cosine) > kSightHalfAngle + std::atan2(slack, dist)) return false;
    }
    const glm::vec2 a(eye.x, eye.z), b(point.x, point.z);
    return !room.bodiesAlong(a, b, 0.f, [&](int i) {
        const Body& body = room.bodies[i];
        return room.collides(i) && body.top > kTallBody && crosses(body, a, b);
    });
}

bool terrainClear(const HeightGrid& grid, glm::dvec3 from, glm::vec3 direction, float reach) {
    bool resident = true;
    const auto hit = heightRay(grid,from,direction,reach,[&](uint32_t i, uint32_t j) {
        if (resident)
            if (const auto at = grid.supportVertexResident(i,j)) return *at;
        // O resultado geométrico passa a ser descartado; um raio incerto não provoca reação.
        resident = false;
        return glm::dvec3(0);
    });
    return resident && !hit;
}

} // namespace

Population::Population(const Room& room, std::span<const CharacterInfo> cast)
    : city_(room.city), room_(&room), traffic_(checkedCity(city_), room), passersby_(*city_, room, cast) {}

void Population::perceive(const Scene& scene, glm::vec3 base) {
    if (!scene.vehicle) return;
    const StreetVehicle& vehicle = *scene.vehicle;
    const bool horn = vehicle.hornSerial != hornSeen_;
    hornSeen_ = vehicle.hornSerial;
    const bool beams = vehicle.beam.has_value() && scene.view;
    if (!(beams || (horn && scene.acoustics))) return;

    const glm::vec3 source = glm::vec3(room_->frame.toLocal(GlobalPoint{vehicle.hornSource}).value);
    const glm::vec2 offset(base.x, base.z), hornAt(source.x, source.z);
    bool fieldReady = false;
    Acoustics::Field direct;
    const auto walkers = passersby_.walkers();
    for (size_t i = 0; i < walkers.size(); ++i) {
        const Walker& w = walkers[i];
        if (!w.alive || w.scared || w.fleeing) continue;
        const glm::vec2 p = w.p - offset;
        const glm::vec2 toHorn = p - hornAt;
        const bool canHear = horn && scene.acoustics && glm::dot(toHorn,toHorn) < kHornReach*kHornReach;
        const bool canSee = beams && std::ranges::any_of(vehicle.beam->emitters,[&](glm::vec3 lamp) {
            const glm::vec2 d = p - glm::vec2(lamp.x,lamp.z);
            return glm::dot(d,d) < kBeamReach*kBeamReach;
        });
        if (!canHear && !canSee) continue;
        float ground = 0.f;
        if (room_->heightGrid) {
            const auto sample = room_->heightGrid->sampleResident(room_->terrainXZ(p));
            if (!sample) continue;
            ground = sample->height;
        }
        const glm::vec3 head(p.x, ground + 1.48f*w.scale, p.y);

        if (canSee) {
            for (const auto emitter : vehicle.beam->emitters) {
                const glm::vec3 d = head - emitter;
                const float d2 = glm::dot(d,d);
                if (d2 < .01f || d2 >= kBeamReach*kBeamReach) continue;
                const float length = std::sqrt(d2);
                if (glm::dot(d,vehicle.beam->direction) < kBeamCos*length) continue;
                const glm::vec2 facing(std::sin(w.yaw),std::cos(w.yaw)), toward(-d.x,-d.z);
                if (glm::dot(facing,toward) < kPeripheral*glm::length(toward) ||
                    !venn::visible(*room_,*scene.view,emitter,head)) continue;
                // Um carro entre o foco e o rosto também faz sombra. Os sólidos da frota estão em coordenadas mundiais.
                const auto hides = [&](const Body& body) {
                    return segmentBox({local(body,emitter+base),emitter.y+base.y},
                                      {local(body,head+base),head.y+base.y},
                                      {-body.half,body.bottom},{body.half,body.top},1e-4f,.9999f);
                };
                if (std::ranges::any_of(cars_,hides)) continue;
                if (room_->heightGrid && !terrainClear(*room_->heightGrid,
                    room_->frame.toGlobal(LocalPoint{emitter}).value, d/length, length)) continue;
                passersby_.notice(i,StreetCue::Headlights,glm::vec2(emitter.x,emitter.z)+offset);
                break;
            }
        }
        if (!canHear) continue;
        const float away = glm::distance(source,head);
        if (away >= kHornReach*(1.f-kAudible)) continue;
        auto sound = scene.acoustics->hear(direct,source,head);
        if (sound.gain < 1.f) {
            if (!fieldReady) {
                // O som contorna obstáculos pelo mesmo campo, recíproco, para todos os ouvintes do pulso.
                scene.acoustics->start(hornField_,source,kHornReach);
                scene.acoustics->expand(hornField_,std::numeric_limits<int>::max());
                fieldReady = true;
            }
            sound = scene.acoustics->hear(hornField_,source,head);
        }
        const float level = sound.gain*(.65f+.35f*sound.cutoff)*(1.f-away/kHornReach);
        if (level >= kAudible) passersby_.notice(i,StreetCue::Horn,hornAt+offset);
    }
}

void Population::step(float dt, const Scene& scene, bool watched) {
    // A cidade é global; a cena de entrada e a casa são locais. Converte a entrada para global e volta no fim.
    const glm::vec3 base = glm::vec3(room_->frame.global());
    const glm::vec2 eye = glm::vec2(scene.eye.x, scene.eye.z) + glm::vec2(base.x, base.z);
    const glm::vec2 player = scene.player ? glm::vec2(scene.player->x, scene.player->z) + glm::vec2(base.x, base.z) : eye;
    const Seen sees = [&](glm::vec3 point, float slack) { return watched && visible(*room_, scene.eye, scene.forward, point - base, slack); };

    // O primeiro contador visto só registra; cada aumento depois é um tiro no jogador.
    if (!shots_) shots_ = scene.shots;
    else if (*shots_ != scene.shots) {
        passersby_.alarm({player, kShotReach, true});
        shots_ = scene.shots;
    }

    // Jogador e corpos perto entram como obstáculos móveis dos pedestres e do trânsito.
    extra_.clear();
    if (scene.player) extra_.push_back({player, {}, kPlayerRadius});
    for (const PlacedActor& a : scene.others) {
        const glm::vec2 p = glm::vec2(a.feet.x, a.feet.z) + glm::vec2(base.x, base.z);
        if (glm::distance(p, eye) < kOtherRange) extra_.push_back({p, {}, kOtherRadius});
    }

    // O veículo de quem joga para o trânsito e desvia os pedestres.
    const size_t vehicleStart = extra_.size();
    if (scene.vehicle) for (Mover one : scene.vehicle->movers) {
        one.p += glm::vec2(base.x, base.z);
        extra_.push_back(one);
    }
    const auto vehicle = std::span<const Mover>(extra_).subspan(vehicleStart);

    // Pedestres usam os carros do quadro anterior; o trânsito anda depois com os pedestres já no lugar.
    cars_.clear();
    traffic_.solids(cars_);
    if (watched) perceive(scene,base);
    passersby_.step(dt, scene.hour, scene.rain, player, extra_, cars_, &traffic_, sees, vehicle);

    movers_.clear();
    passersby_.movers(movers_);
    movers_.insert(movers_.end(), extra_.begin(), extra_.end());
    traffic_.step(dt, scene.hour, movers_, passersby_.crosswalks(), eye, sees);

    solids_.clear();
    traffic_.solids(solids_);
    for (const Walker& w : passersby_.walkers())
        if (w.alive) solids_.push_back({w.p, glm::vec2(.25f * w.scale), glm::vec2(1, 0), 0.f, kPersonTop});

    translate(-base);
    hour_ = scene.hour;
    rain_ = scene.rain;
}

void Population::advance(float dt, const Scene& scene) {
    accumulator_ += dt;
    for (int n = 0; accumulator_ >= kStep && n < kMaxSteps; ++n) {
        step(kStep, scene, true);
        accumulator_ -= kStep;
    }
    accumulator_ = std::fmod(accumulator_, kStep); // o atraso excedente é descartado, não vira rajada
    alpha_ = accumulator_ / kStep;
}

void Population::settle(const Scene& scene, float seconds) {
    const int steps = int(seconds / kStep);
    for (int i = 0; i < steps; ++i) step(kStep, scene, false);
    accumulator_ = 0;
    alpha_ = 0;
}

void Population::shoot(glm::vec2 p) { passersby_.alarm({glm::vec2(room_->terrainXZ(p)), kShotReach, true}); }

std::span<const PlacedActor> Population::with(std::span<const PlacedActor> others) {
    crowd_.assign(others.begin(), others.end());
    const std::size_t first = crowd_.size();
    passersby_.actors(alpha_, crowd_);
    // Só os da rua vêm globais; os da cena já são locais.
    const glm::vec3 base = glm::vec3(room_->frame.global());
    for (std::size_t i = first; i < crowd_.size(); ++i) {
        PlacedActor& a = crowd_[i];
        a.feet -= base;
        if (a.attention) *a.attention -= base;
        if (a.seat) a.seat->at -= base;
        if (a.reach) a.reach->point -= base;
    }
    return crowd_;
}

void Population::present(Renderer& renderer) const {
    // Lanternas e faróis de noite ou com chuva forte.
    const float lightHour = rain_ > .3f ? 0.f : hour_;
    poses_.clear();
    traffic_.poses(lightHour, alpha_, poses_);
    passersby_.poses(alpha_, poses_);
    renderer.fleet(poses_);

    const bool lit = lightHour < 6.5f || lightHour >= 17.5f;
    const auto cars = traffic_.cars();
    for (size_t i = 0; i < cars.size(); ++i) {
        const Traffic::Car& car = cars[i];
        const glm::vec2 forward(std::sin(car.yaw), std::cos(car.yaw));
        const glm::vec2 at = car.p + forward * city_->vehicles[i].front;
        const float c = std::cos(kHeadlightDrop), s = std::sin(kHeadlightDrop);
        const glm::vec3 dir(forward.x * c, -s, forward.y * c);
        renderer.headlight(int(i), glm::vec3(at.x, kHeadlightHeight, at.y), dir,
                           lit && car.active ? kHeadlightPower : 0.f);
    }
}

std::span<const Body> Population::solids() const { return solids_; }

Population::Count Population::count() const {
    int people = 0, cars = 0;
    for (const Walker& w : passersby_.walkers()) people += w.alive;
    for (const Traffic::Car& c : traffic_.cars()) cars += c.active;
    return {people, cars, traffic_.idle()};
}

#ifdef VIGILIA_DEVELOPMENT
nlohmann::json Population::inspect() const {
    using Json = nlohmann::json;
    Json cars = Json::array(), people = Json::array(), crossings = Json::array();
    const auto fleet = traffic_.cars();
    for (size_t i = 0; i < fleet.size(); ++i) {
        const auto& car = fleet[i];
        if (car.active) cars.push_back({{"slot",i},{"at",{car.p.x,car.p.y}},{"speed",car.speed},{"way",car.way},{"braking",car.braking}});
    }
    const auto crowd = passersby_.walkers();
    for (size_t i = 0; i < crowd.size(); ++i) {
        const auto& w = crowd[i];
        if (w.alive) people.push_back({{"id",std::format("rua/{:02d}",i)},{"at",{w.p.x,w.p.y}},{"yaw",w.yaw},
                                     {"waiting",w.act == Act::Wait},{"crossing",w.act == Act::Cross},
                                     {"horns",w.heardHorns},{"beams",w.seenBeams}});
    }
    for (const auto& c : passersby_.crosswalks())
        crossings.push_back({{"a",{c.a.x,c.a.y}},{"b",{c.b.x,c.b.y}},{"waiting",c.waiting},{"crossing",c.crossing}});
    return {{"horn_serial",hornSeen_},{"walkers",std::move(people)},{"cars",std::move(cars)},{"crosswalks",std::move(crossings)}};
}
#endif

} // namespace venn
