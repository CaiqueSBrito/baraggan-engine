#pragma once
#include "city.hpp"
#include "room_geometry.hpp"
#include <glm/vec2.hpp>
#include <nlohmann/json_fwd.hpp>
#include <cstdint>
#include <array>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace venn {
// Leitura da mesma instância física; os três círculos são aproximações do seu único chassi.
struct StreetVehicle {
    struct Beam { std::array<glm::vec3,2> emitters; glm::vec3 direction; };
    std::array<Mover,3> movers;
    std::optional<Beam> beam; // Os emissores estão no referencial local do quadro.
    uint64_t hornSerial{};
    glm::dvec3 hornSource{}; // Ponto mundial na emissão; não se desloca com o veículo nem com o rebase.
};

// Trânsito de um bairro: carros andam pelas faixas livres da rede de `City`. Módulo puro, sem Vulkan, sem áudio.
class Traffic {
public:
    struct Car { glm::vec2 p, velocity; float yaw, speed, steer, spin; bool active, braking; int way = -1; };
    Traffic(const City& city, const RoomGeometry& room);     // Lê `room.bodies` parados para saber por onde a pista está livre.
    // Um passo fixo. `crosswalks` é o de Passersby: carro para se há gente atravessando ou esperando e ele consegue parar.
    // `movers`: pedestres na pista, jogador, NPCs, criatura.
    void step(float dt, float hour, std::span<const Mover> movers, std::span<const Crosswalk> crosswalks, glm::vec2 viewer, const Seen& seen);
    std::span<const Car> cars() const;               // Um por City::vehicles, na mesma ordem.
    // Nenhum carro passa por a–b nos próximos `seconds`, considerando os que vão parar.
    bool clear(glm::vec2 a, glm::vec2 b, float seconds) const;
    // Faixa livre do veículo físico agora e na aproximação imediata, usando os círculos do mesmo chassi.
    static bool vehicleClear(glm::vec2 a, glm::vec2 b, float seconds, std::span<const Mover> vehicle);
    void solids(std::vector<Body>& out) const;       // Caixas dos ativos, para o jogador e os pedestres.
    void poses(float hour, float alpha, std::vector<ModelPose>& out) const; // Interpola entre os dois últimos passos.
    float idle() const;                              // Maior tempo, em s, que um carro ativo está parado agora (para o teste).
    nlohmann::json save() const;  void restore(const nlohmann::json& state);

private:
    struct Impl;
    std::shared_ptr<Impl> impl;
};
} // namespace venn
