#pragma once
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <glm/ext/quaternion_float.hpp>
#include <nlohmann/json_fwd.hpp>
#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace venn {
// Vida de um bairro como o Studio a entrega (chave `city`). Só dados: quem anda está em Traffic e Passersby.
struct City {
    enum class Flow : uint8_t { Auto, Both, Forward, Backward }; // Auto: o que couber; Forward segue `line`.
    struct Way {
        std::string id, name;
        float width{}, sidewalk{}, median{};
        float people = 1, cars = 1;
        Flow flow{};
        std::vector<glm::vec2> line;
        std::vector<float> at;   // Comprimento acumulado até cada ponto.
        float length() const { return at.back(); }
        glm::vec2 point(float s) const;   // Sobre a linha central.
        glm::vec2 heading(float s) const; // Unitária.
    };
    struct Node { glm::vec2 p; float radius; std::vector<int> ways; };
    struct Crossing { int way; glm::vec2 p, along; float length; };
    struct Shop { glm::vec2 p, out; }; // Comércio na rua; `out` aponta para fora da porta.
    struct Vehicle { glm::vec3 half; float front, rear, track, radius, cruise; int body, wheels, lamps, brakes; };
    struct Range { int first{}, count{}; };
    uint32_t seed{};
    int people{}, cars{};
    float open = 8, close = 19;
    std::array<float,24> peopleHours{}, carsHours{};
    std::vector<Way> ways; std::vector<Node> nodes; std::vector<Crossing> crossings; std::vector<Shop> shops;
    std::vector<uint32_t> slots; std::vector<Vehicle> vehicles;
    Range umbrellas;
};
City cityOf(const nlohmann::json& city);
float hourly(const std::array<float,24>& table, float hour); // Interpola entre as horas cheias; 24 volta a 0.
bool during(float open, float close, float hour);            // Aceita faixa que passa da meia-noite; open == close: sempre.

// Onde um modelo da frota está neste quadro; `slot` é o índice em City::slots.
struct ModelPose { uint32_t slot; glm::vec3 position{}; glm::quat rotation{1,0,0,0}; };
// Alguém ou algo no chão que o trânsito e os pedestres não podem atravessar.
struct Mover { glm::vec2 p, velocity; float radius; };
// Faixa ou passagem de pedestres; `a` e `b` são as pontas, na calçada.
struct Crosswalk { glm::vec2 a, b; int waiting{}, crossing{}; };
// Verdadeiro se quem joga pode ver um ponto (com folga em metros): nada surge nem some enquanto isso.
using Seen = std::function<bool(glm::vec3 point, float slack)>;
}
