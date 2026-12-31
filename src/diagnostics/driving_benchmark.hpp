#ifndef VENN_DRIVING_BENCHMARK_HPP
#define VENN_DRIVING_BENCHMARK_HPP

#include "../physics/vehicle.hpp"
#include "../world/room.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace venn {
inline int drivingBenchmark(const char* input) {
    std::ifstream file(input);
    if (!file) throw std::runtime_error("não foi possível abrir o perfil de direção");
    using Json = nlohmann::json;
    const VehicleProfile profile = parseVehicleProfile(Json::parse(file));
    constexpr float dt = 1.f / 60.f;
    struct Stage { const char* id; int frames; DriveInput controls; };
    struct Route { const char* id; float wetness; std::array<Stage, 2> stages; int count; };
    const std::array<Route, 3> routes{{
        {"straight-brake", 0.f, {{{"accelerate", 180, {1.f, 0.f, 0.f}},
                                  {"brake", 240, {0.f, 1.f, 0.f}}}}, 2},
        {"turn", 0.f, {{{"turn", 150, {.6f, 0.f, .6f}}, {"", 0, {}}}}, 1},
        {"wet-turn-brake", .62f, {{{"turn", 150, {.6f, 0.f, -.6f}},
                                     {"brake", 240, {0.f, 1.f, 0.f, true}}}}, 2}
    }};
    Json output = {{"routes", Json::array()}, {"step_hz", 60}, {"physics_hz", 120}, {"warmup_frames", 120}};
    for (const auto& route : routes) {
        Room room;
        room.hasNavigation = true;
        room.reindex();
        VehiclePhysics car(profile);
        car.place({{0, .02f, 0}, {1, 0, 0, 0}});
        for (int i = 0; i < 120; ++i) {
            car.surroundings(room, nullptr, {});
            car.advance(room, dt, {}, route.wetness);
        }
        car.takeImpact();
        auto previous = car.exact().position;
        double cpuMs = 0, distance = 0;
        float peak = 0, impact = 0;
        Json stages = Json::array();
        for (int s = 0; s < route.count; ++s) {
            const auto& stage = route.stages[s];
            for (int i = 0; i < stage.frames; ++i) {
                const auto start = std::chrono::steady_clock::now();
                car.surroundings(room, nullptr, {});
                car.advance(room, dt, stage.controls, route.wetness);
                cpuMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
                const auto position = car.exact().position;
                distance += std::hypot(double(position.x - previous.x), double(position.z - previous.z));
                previous = position;
                peak = std::max(peak, glm::length(car.velocity()));
                impact = std::max(impact, car.takeImpact());
            }
            const auto position = car.exact().position;
            int contacts = 0;
            for (const auto& wheel : car.wheels()) contacts += wheel.contact;
            const auto& c = stage.controls;
            stages.push_back({{"id", stage.id}, {"frames", stage.frames},
                {"controls", {{"throttle", c.throttle}, {"brake", c.brake}, {"steer", c.steer},
                              {"handbrake", c.handbrake}, {"direction", c.direction}, {"gear", c.gear}}},
                {"position", {position.x, position.y, position.z}},
                {"speed_mps", glm::length(car.velocity())}, {"contacts", contacts}});
        }
        output["routes"].push_back({{"id", route.id}, {"wetness", route.wetness}, {"stages", stages},
            {"cpu_ms", cpuMs}, {"peak_speed_mps", peak}, {"distance_m", distance},
            {"impact_mps", impact}, {"final_speed_mps", glm::length(car.velocity())}});
    }
    std::cout << output;
    return 0;
}
} // namespace venn

#endif
