#pragma once

#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <nlohmann/json.hpp>
#include <array>
#include <cmath>
#include <stdexcept>
#include <string>
#include <vector>

namespace venn {
enum class VehicleDrive { Front, Rear, All };

// Veículo dirigível do projeto (scene/vehicle.py: profile). `origin` é global e não acompanha a base local; os demais
// pontos são do chassi, a partir dele: +X frente, +Y cima. `wheels`: dianteira +Z, dianteira -Z, traseira +Z, traseira -Z.
struct VehicleProfile {
    std::string id;
    glm::vec3 origin{};
    glm::vec2 half{}, center{};
    float base{}, top{};
    std::array<glm::vec3,4> wheels{};
    float radius{}, mass{};
    glm::vec3 com{};
    float suspension{}, spring{}, damping{}, torque{}, idle{}, redline{};
    std::vector<float> gears;
    float reverse{}, final_drive{};
    bool automatic = true;
    VehicleDrive drive = VehicleDrive::Rear;
    // brake: força total (N); steer: esterço máximo (rad); response: 1/s.
    float brake{}, steer{}, response{}, load{};
    glm::vec3 eye{}, seat{}, passenger{}, exit{}, cargo{}, hold{}, shoulder{}, chase{};
    std::array<glm::vec3,2> headlights{}, hands{}, feet{};
    glm::vec3 shift{};
    float motor_hz{}, horn_hz{};
};

inline VehicleProfile parseVehicleProfile(const nlohmann::json& data) {
    const auto fail = [](const std::string& why) { return std::runtime_error("Perfil de condução inválido: " + why); };
    try {
        const auto number = [&](const nlohmann::json& value) {
            const float n = value.get<float>();
            if (!std::isfinite(n)) throw fail("número não finito");
            return n;
        };
        const auto pair = [&](const nlohmann::json& value) {
            if (!value.is_array() || value.size() != 2) throw fail("esperados 2 números");
            return glm::vec2(number(value[0]),number(value[1]));
        };
        const auto point = [&](const nlohmann::json& value) {
            if (!value.is_array() || value.size() != 3) throw fail("esperado um ponto [x, y, z]");
            return glm::vec3(number(value[0]),number(value[1]),number(value[2]));
        };
        const auto points = [&](const char* key, auto& out) {
            const auto& list = data.at(key);
            if (!list.is_array() || list.size() != out.size()) throw fail(std::string(key) + ": quantidade de pontos");
            for (size_t i = 0; i < out.size(); ++i) out[i] = point(list[i]);
        };
        VehicleProfile p;
        p.id = data.at("id").get<std::string>();
        p.origin = point(data.at("origin"));
        p.half = pair(data.at("half"));
        p.center = pair(data.at("center"));
        for (const auto& [key,field] : {std::pair{"base",&p.base},{"top",&p.top},{"radius",&p.radius},{"mass",&p.mass},
                {"suspension",&p.suspension},{"spring",&p.spring},{"damping",&p.damping},{"torque",&p.torque},
                {"idle",&p.idle},{"redline",&p.redline},{"reverse",&p.reverse},{"final_drive",&p.final_drive},
                {"brake",&p.brake},{"steer",&p.steer},{"response",&p.response},{"load",&p.load},
                {"motor_hz",&p.motor_hz},{"horn_hz",&p.horn_hz}})
            *field = number(data.at(key));
        for (const auto& [key,field] : {std::pair{"com",&p.com},{"eye",&p.eye},{"seat",&p.seat},{"passenger",&p.passenger},
                {"exit",&p.exit},{"cargo",&p.cargo},{"hold",&p.hold},{"shoulder",&p.shoulder},{"chase",&p.chase},
                {"shift",&p.shift}})
            *field = point(data.at(key));
        points("wheels",p.wheels);
        points("headlights",p.headlights);
        points("hands",p.hands);
        points("feet",p.feet);
        for (const auto& gear : data.at("gears")) p.gears.push_back(number(gear));
        p.automatic = data.at("automatic").get<bool>();
        const auto drive = data.at("drive").get<std::string>();
        if (drive == "front") p.drive = VehicleDrive::Front;
        else if (drive == "rear") p.drive = VehicleDrive::Rear;
        else if (drive == "all") p.drive = VehicleDrive::All;
        else throw fail("drive deve ser front, rear ou all");
        if (p.id.empty() || p.gears.empty() || !(p.mass > 0 && p.radius > 0 && p.suspension > 0 && p.spring > 0 &&
                p.torque > 0 && p.idle > 0 && p.redline > p.idle &&
                p.half.x > 0 && p.half.y > 0 && p.top > p.base))
            throw fail("valores fora do intervalo");
        return p;
    } catch (const nlohmann::json::exception& error) {
        throw fail(error.what());
    }
}
} // namespace venn
