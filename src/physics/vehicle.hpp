#pragma once

#include "../gameplay/vehicle_profile.hpp"
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <array>
#include <cstdint>
#include <memory>
#include <span>

namespace venn {
struct Body;
struct Room;
struct View;

struct DriveInput {
    float throttle = 0, brake = 0, steer = 0; // 0..1, 0..1 e -1..1 (positivo para a direita, +Z do chassi).
    bool handbrake = false;
    int direction = 1; // 1 frente, -1 ré.
    int gear = 1;      // Só no câmbio manual: marcha de frente pedida.
};

// Medição opcional por quadro; nenhum contador participa das decisões físicas.
struct VehicleFrameMeasure {
    enum Reason : uint8_t { Free, CurrentPage, CurrentCollider, AheadPage, AheadCollider, Water, Outside, Count };
    bool sample{};
    double vehicleMs{}, joltMs{}, discardedSeconds{}, heldSeconds{}, prepareMs{}, publishMs{}, pageMs{};
    glm::dvec3 before{}, after{};
    glm::vec3 velocity{};
    uint64_t revision{}, supportKey = UINT64_MAX, gapKey = UINT64_MAX, publishedKey = UINT64_MAX;
    uint32_t steps{}, noStep{}, mask{}, minContacts = 4, zeroRun{}, maxZeroRun{};
    uint32_t corridors{}, pages{}, missingPages{}, replacedPages{}, obsoletePages{};
    uint32_t wanted{}, retained{}, requests{}, full{}, shared{}, prepared{}, inserted{}, removed{}, discarded{};
    float width{}, length{}, brake{}, gap = -1.f;
    Reason reason = Free;
    std::array<uint32_t,Count> reasons{};
};

// Chassi, suspensão e pneus no Jolt, em passos fixos de 1/120 s, nas coordenadas locais da casa (Room::frame). Só
// conhece o que está em volta: colisores fixos, relevo e o que anda por perto. A posição é a da origem do modelo.
class VehiclePhysics {
public:
    struct Pose { glm::vec3 position{}; glm::quat rotation{1,0,0,0}; };
    struct Wheel {
        float travel = 0, spin = 0, steer = 0; // m a partir do repouso, rad rodados e rad para a direita.
        float grip = 1, slip = 0;              // Atrito do piso e escorregamento (0: rola sem deslizar).
        float rollingResistance = 0, normalLoad = 0; // Coeficiente de resistência e carga normal em newtons.
        bool contact = false;
    };

    explicit VehiclePhysics(const VehicleProfile& profile);
    ~VehiclePhysics();
    VehiclePhysics(const VehiclePhysics&) = delete;
    VehiclePhysics& operator=(const VehiclePhysics&) = delete;

    void place(const Pose& pose, glm::vec3 velocity = {}, glm::vec3 angular = {});
    // Refaz o que mudou em volta: casa (com as portas de `view`), relevo e os volumes que andam.
    void surroundings(const Room& room, const View* view, std::span<const Body> moving);
    void load(float kg); // Carga somada à massa vazia no centro autorado do compartimento.
    void advance(const Room& room, float dt, const DriveInput& input, float wetness, VehicleFrameMeasure* measured = nullptr);

    Pose pose() const;  // Interpolada entre os dois últimos passos.
    Pose exact() const; // A do último passo; é a que se grava.
    glm::vec3 velocity() const;
    glm::vec3 angular() const;
    const std::array<Wheel,4>& wheels() const;
    float rpm() const;
    int gear() const;
    bool held() const;    // A borda do chão pronto (ou água funda) segura o veículo.
    float takeImpact();   // Maior variação brusca de velocidade desde a última consulta, em m/s.
    void translate(glm::vec3 d);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace venn
