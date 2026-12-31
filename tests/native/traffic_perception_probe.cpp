#include "../../src/world/population.hpp"
#include "../../src/render/view.hpp"
#include "../../src/world/vg10.hpp"
#include <nlohmann/json.hpp>
#include <glm/geometric.hpp>
#include <algorithm>
#include <cmath>
#include <iostream>
#include <set>

using namespace venn;
using Json = nlohmann::json;
using glm::vec2;
using glm::vec3;

namespace {
constexpr float tick = 1.f/30.f;
const std::array<CharacterInfo,2> cast{{{"a","a",1.7f,.25f},{"b","b",1.75f,.25f}}};
vec2 point(const Json& row) { return {row[0].get<float>(),row[1].get<float>()}; }
vec3 xyz(vec2 p, float y) { return {p.x,y,p.y}; }

struct Fixture {
    Room room;
    View view{{0,1.65f,-50},{0,0,-1}};
    Population::Scene scene;
    std::optional<Population> people;

    Fixture(const Json& in, bool fleet) {
        vg10::layout(room);
        room.bodies.resize(4,Body{{1e4f,1e4f},{.1f,.1f},{1,0},0,0});
        room.removed.resize(room.bodies.size());
        auto city = cityOf(in);
        city.peopleHours.fill(1.f);
        city.carsHours.fill(fleet ? 1.f : 0.f);
        room.city = std::make_shared<const City>(std::move(city));
        scene.hour = 18.f;
        scene.eye = view.eye;
        scene.forward = view.forward;
        scene.view = &view;
        people.emplace(room,cast);
        people->settle(scene,tick);
    }

    void advance(int n = 1) { while (n-- > 0) people->advance(tick,scene); }
    Json sample() const { return people->inspect(); }
};

Json byId(const Json& snap, const std::string& id) {
    for (const auto& row : snap.at("walkers")) if (row.at("id") == id) return row;
    throw std::runtime_error("pedestre observado saiu da zona de prova");
}

StreetVehicle vehicle(vec2 p, vec2 travel = {}) {
    StreetVehicle out{};
    for (size_t i = 0; i < out.movers.size(); ++i)
        out.movers[i] = {p+vec2(float(i)-1,0),travel,.8f};
    return out;
}

std::shared_ptr<HeightGrid> ridge(vec2 middle, vec2 toward) {
    auto grid = std::make_shared<HeightGrid>();
    grid->origin = glm::dvec2(middle)-glm::dvec2(16);
    grid->spacing = .5;
    grid->nx = grid->nz = 64;
    for (uint32_t j = 0; j <= grid->nz; ++j) for (uint32_t i = 0; i <= grid->nx; ++i) {
        const glm::vec2 p = glm::vec2(grid->origin)+vec2(i,j)*.5f;
        grid->heights.push_back(std::abs(glm::dot(p-middle,toward)) < 1.f ? 3.f : 0.f);
    }
    return grid;
}

std::shared_ptr<HeightGrid> coldRay(vec2 listener, vec2 toward) {
    auto grid = std::make_shared<HeightGrid>();
    const int axis = std::abs(toward.x) > std::abs(toward.y) ? 0 : 1;
    const bool positive = toward[axis] > 0.f;
    // Rosto na página já residente, emissores do outro lado da divisa. O arquivo fica fechado de propósito.
    grid->origin = glm::dvec2(listener)-glm::dvec2(64);
    grid->origin[axis] = listener[axis]-(positive ? 123. : 132.);
    grid->spacing = 1;
    grid->nx = grid->nz = 255;
    grid->fileSource = std::make_shared<HeightGrid::FileSource>();
    const uint32_t page = positive ? 0 : 1;
    constexpr auto side = HeightGrid::FileSource::pageSide;
    grid->fileSource->pages.push_back({HeightGrid::FileSource::keyOf(axis == 0 ? page : 0,axis == 1 ? page : 0),
                                      0,std::vector<float>(side*side,0.f)});
    return grid;
}

Json sensing(const Json& city, std::string_view mode) {
    Fixture f(city,false);
    const auto start = f.sample().at("walkers").at(0);
    const auto id = start.at("id").get<std::string>();
    const auto p = point(start.at("at"));
    const float yaw = start.at("yaw");
    const vec2 facing(std::sin(yaw),std::cos(yaw)), side(-facing.y,facing.x);
    const auto source = p+facing*(mode == "far" ? 40.f : 8.f);
    if (mode == "wall") {
        f.room.bodies.push_back({(p+source)*.5f,{.18f,60.f},facing,0,9});
        f.room.removed.push_back(0);
        f.room.reindex();
    }
    if (mode == "ridge") f.room.heightGrid = ridge((p+source)*.5f,facing);
    if (mode == "cold") f.room.heightGrid = coldRay(p,facing);
    Acoustics acoustics(f.room);
    acoustics.update(f.view);
    f.scene.acoustics = &acoustics;
    f.scene.vehicle = vehicle(source);
    const StreetVehicle::Beam beam{{xyz(source+side*.6f,.85f),xyz(source-side*.6f,.85f)},
        glm::normalize(xyz(facing*(mode == "behind" ? 1.f : -1.f),-.105f))};
    if (mode != "off") f.scene.vehicle->beam = beam;
    f.advance();
    Json out{{"first",byId(f.sample(),id)}};
    const auto actors = f.people->with({});
    const auto actor = std::ranges::find(actors,id,&PlacedActor::id);
    out["looks_at_source"] = actor != actors.end() && actor->face.gaze == Gaze::Perceived && actor->attention &&
                             glm::dot(vec2(actor->attention->x-actor->feet.x,actor->attention->z-actor->feet.z),facing) > 1.f;
    f.advance(9);
    out["held_light"] = byId(f.sample(),id).at("beams");
    f.scene.vehicle->beam.reset();
    f.advance(12);
    if (mode != "off") f.scene.vehicle->beam = beam;
    f.advance();
    out["after_reentry"] = byId(f.sample(),id).at("beams");
    f.scene.vehicle->beam.reset();
    f.scene.vehicle->hornSource = glm::dvec3(xyz(source,1.f));
    f.scene.vehicle->hornSerial = 1;
    f.advance(9);
    out["first_horn"] = byId(f.sample(),id).at("horns");
    f.advance(9);
    out["held_horn"] = byId(f.sample(),id).at("horns");
    f.scene.vehicle->hornSerial = 2;
    f.advance();
    out["second_horn"] = byId(f.sample(),id).at("horns");
    if (mode == "cold") {
        const auto stats = f.room.heightGrid->fileSource->stats();
        out["blocking_misses"] = stats.blockingMisses;
        out["pages"] = stats.pages;
    }
    return out;
}

std::pair<int,int> crossing(const Json& sample) {
    int waiting = 0, moving = 0;
    for (const auto& row : sample.at("crosswalks")) {
        waiting += row.at("waiting").get<int>();
        moving += row.at("crossing").get<int>();
    }
    return {waiting,moving};
}

Json yieldAtCrossing(const Json& city) {
    Fixture wait(city,false), clear(city,false);
    const Json stripes = wait.sample().at("crosswalks");
    // Faixa central da rua de baixo; o carro ainda está a 9 m, mas chega em menos de 3 s.
    const auto match = std::ranges::find_if(stripes,[](const Json& row) {
        const auto middle = (point(row.at("a"))+point(row.at("b")))*.5f;
        return glm::distance(middle,vec2(0,-60)) < 8.f;
    });
    if (match == stripes.end()) throw std::runtime_error("sem faixa na rua da prova");
    const auto at = (point(match->at("a"))+point(match->at("b")))*.5f;
    wait.scene.vehicle = vehicle(at-vec2(9,0),vec2(4,0));
    bool passedClear = false, waited = false, passedBlocked = false, passedAgain = false;
    for (int n = 0; n < 900 && !(passedClear && waited); ++n) {
        wait.advance(); clear.advance();
        const auto [waiting,moving] = crossing(wait.sample());
        waited |= waiting > 0;
        passedBlocked |= moving > 0;
        passedClear |= crossing(clear.sample()).second > 0;
    }
    wait.scene.vehicle = vehicle(at-vec2(9,0),vec2(-4,0));
    for (int n = 0; n < 300 && !passedAgain; ++n) {
        wait.advance();
        passedAgain = crossing(wait.sample()).second > 0;
    }
    return {{"waited",waited},{"passed_blocked",passedBlocked},{"passed_clear",passedClear},{"passed_again",passedAgain}};
}

Json continuity(const Json& city) {
    Fixture f(city,true);
    auto initial = f.sample();
    const auto car = initial.at("cars").at(0);
    const auto at = point(car.at("at"));
    const size_t slot = car.at("slot").get<size_t>();
    float maxJump = 0.f;
    bool same = true, unique = true;
    auto prev = at;
    for (vec2 eye : {at+vec2(22,0),at+vec2(12,0),at+vec2(3,0),at+vec2(18,0)}) {
        f.scene.eye = xyz(eye,1.7f);
        f.scene.vehicle = vehicle(eye+vec2(0,5));
        f.advance(3);
        const auto now = f.sample();
        std::set<size_t> ids;
        bool found = false;
        for (const auto& row : now.at("cars")) {
            const size_t id = row.at("slot").get<size_t>();
            unique &= ids.insert(id).second;
            if (id != slot) continue;
            found = true;
            const auto here = point(row.at("at"));
            maxJump = std::max(maxJump,glm::distance(here,prev));
            prev = here;
        }
        same &= found;
        unique &= f.people->solids().size() == now.at("cars").size()+now.at("walkers").size();
    }
    return {{"same",same},{"unique",unique},{"jump",maxJump}};
}
}

int main() {
    Json city;
    std::cin >> city;
    Json out;
    for (const auto mode : {"clear","wall","behind","off","far","ridge","cold"}) out[mode] = sensing(city,mode);
    out["crossing"] = yieldAtCrossing(city);
    out["fleet"] = continuity(city);
    std::cout << out.dump() << '\n';
}
