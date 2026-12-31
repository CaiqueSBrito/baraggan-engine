// Banco de prova da física do veículo (src/physics/vehicle.cpp): Jolt e Room de verdade num lote plano, sem GPU.
// Entrada: o perfil de condução em JSON. Saída: o que cada manobra mediu. Compilado e conferido por test_driving.py.
#include "../../src/physics/vehicle.hpp"
#include "../../src/world/room.hpp"
#include <nlohmann/json.hpp>
#include <iostream>

namespace {
using namespace venn;
using Json = nlohmann::json;
constexpr float frame = 1.f/60.f;

// Rampa a 6%, com piso firme em +Z e terra solta em -Z. Os eixos começam sobre a mesma inclinação.
std::shared_ptr<HeightGrid> ramp() {
    auto grid = std::make_shared<HeightGrid>();
    grid->origin = {-16,-8};
    grid->spacing = .5;
    grid->nx = 128;
    grid->nz = 32;
    grid->palette = {{"firme","passo",1.f,.7f},{"solto","passo",.65f,.35f}};
    for (unsigned z = 0; z <= grid->nz; ++z) for (unsigned x = 0; x <= grid->nx; ++x) {
        grid->heights.push_back((x*.5f-16.f)*.06f);
        grid->paint.push_back(HeightGrid::Paint{{uint8_t(z < 16)},{255}});
    }
    return grid;
}

struct Bench {
    Room room;
    VehiclePhysics car;
    explicit Bench(const VehicleProfile& profile, bool slope = false) : car(profile) {
        room.hasNavigation = true;
        if (slope) room.heightGrid = ramp();
        room.reindex();
        car.place({{0,.02f,0},glm::angleAxis(slope ? std::atan(.06f) : 0.f,glm::vec3(0,0,1))});
        car.surroundings(room,nullptr,{});
        run(2,{});
    }
    void run(float seconds, const DriveInput& input, float wetness = 0) {
        for (float t = 0; t < seconds; t += frame) {
            car.surroundings(room,nullptr,{});
            car.advance(room,frame,input,wetness);
        }
    }
    Json state() const {
        const auto pose = car.exact();
        const auto velocity = car.velocity();
        int contacts = 0;
        Json travel = Json::array(), normal = Json::array();
        for (const auto& wheel : car.wheels()) {
            contacts += wheel.contact;
            travel.push_back(wheel.travel);
            normal.push_back(wheel.normalLoad);
        }
        return {{"x",pose.position.x},{"y",pose.position.y},{"z",pose.position.z},
                {"vx",velocity.x},{"vy",velocity.y},{"vz",velocity.z},
                {"up",(pose.rotation*glm::vec3(0,1,0)).y},{"contacts",contacts},{"travel",travel},{"normal",normal}};
    }
};
} // namespace

int main() try {
    const VehicleProfile profile = parseVehicleProfile(Json::parse(std::cin));
    Json out;
    {
        Bench bench(profile);
        out["rest"] = bench.state();
        bench.run(3,{.throttle = 1});
        out["accelerated"] = bench.state();
        bench.run(4,{.brake = 1});
        out["braked"] = bench.state();
        bench.run(2,{.throttle = 1,.direction = -1});
        out["reversed"] = bench.state();
    }
    {
        Bench bench(profile);
        bench.run(2.5f,{.throttle = .6f,.steer = .6f});
        out["steered"] = bench.state();
    }
    {
        Bench bench(profile);
        bench.car.load(profile.load);
        out["load_immediate"] = bench.state();
        bench.run(2,{});
        out["loaded"] = bench.state();
        bench.car.load(0);
        bench.run(3,{});
        out["unloaded"] = bench.state();
    }
    {
        Bench bench(profile);
        bench.room.bodies.push_back({{14,0},{.15f,3},{1,0},0,2}); // Muro fino atravessado.
        bench.room.removed.assign(bench.room.bodies.size(),0);
        ++bench.room.shifted;
        bench.room.reindex();
        bench.run(4,{.throttle = 1});
        out["wall"] = bench.state();
        out["impact"] = bench.car.takeImpact();
    }
    {
        Bench bench(profile,true);
        auto grip = [&] {
            Json values = Json::array();
            for (const auto& wheel : bench.car.wheels()) values.push_back(wheel.grip);
            return values;
        };
        auto resistance = [&] {
            Json values = Json::array();
            for (const auto& wheel : bench.car.wheels()) values.push_back(wheel.rollingResistance);
            return values;
        };
        bench.run(2,{.brake = 1});
        out["incline_empty"] = bench.state();
        out["dry"] = grip();
        out["resistance_dry"] = resistance();
        bench.run(2,{.brake = 1},1);
        out["wet"] = grip();
        out["resistance_wet"] = resistance();
        bench.car.load(profile.load);
        bench.run(2,{.handbrake = true},1);
        out["incline"] = bench.state();
        bench.run(4,{.handbrake = true},1);
        out["parked"] = bench.state();
        bench.run(3,{.throttle = 1},1);
        out["climb"] = bench.state();
    }
    {
        Bench bench(profile,true);
        bench.room.slabs.push_back({{-4,-8},{4,0},3.f,3.2f});
        ++bench.room.shifted;
        bench.room.reindex();
        bench.run(2,{.brake = 1},1);
        out["sheltered"] = Json::array();
        for (const auto& wheel : bench.car.wheels()) out["sheltered"].push_back(wheel.grip);
    }
    for (const auto& [name, wetness] : {std::pair{"brake_dry",0.f},std::pair{"brake_wet",1.f}}) {
        Bench bench(profile);
        bench.car.place(bench.car.exact(),{8,0,0});
        const float start = bench.car.exact().position.x;
        bench.run(3,{.brake = 1},wetness);
        out[name] = bench.state();
        out[name]["distance"] = bench.car.exact().position.x-start;
    }
    std::cout << out;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
