#pragma once

#include "session.hpp"
#include "vehicle_profile.hpp"
#include "../audio/audio.hpp"
#include "../blueprint/nodes/veiculo.hpp"
#include "../physics/vehicle.hpp"
#include "../world/room_geometry.hpp"

#include <nlohmann/json_fwd.hpp>

#include <array>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace venn {
struct Movement;
struct Mover;
struct Room;
struct Stance;
struct StreetVehicle;
struct Systems;
struct View;
class Exploration;

enum class VehicleSeat : uint8_t { None, Driver, Passenger };
enum class VehicleCamera : uint8_t { Cabin, Chase, Shoulder };

struct DriveControls {
    float throttle = 0, brake = 0, steer = 0; // 0..1, 0..1, -1..1 (positivo para a direita).
    bool handbrake = false, horn = false;
};

// O veículo dirigível da partida: uma só identidade, com ocorrência ou sem ela. Os comandos devolvem vazio quando
// valem, ou a causa da recusa, pronta para a tela e para os blueprints.
class Driving final : public VehicleControl, public VehicleSave {
public:
    // Ações de case_actions.hpp que o veículo atende.
    static constexpr std::array<std::string_view, 12> actions{
        "cab", "ignition", "headlights", "camera-view", "wipers", "hazard", "radio", "recover",
        "load-creature", "shift-down", "shift-up", "cabin-rest"};
    // As seguradas, que ao volante são só dele.
    static constexpr std::array<std::string_view, 6> held{
        "accelerate", "brake", "steer-left", "steer-right", "handbrake", "horn"};

    Driving(const VehicleProfile& profile, const Room& room, Exploration& player, View& view, Systems& systems);
    ~Driving() override;
    Driving(const Driving&) = delete;
    Driving& operator=(const Driving&) = delete;

    const VehicleProfile& profile() const { return profile_; }
    VehicleSeat seat() const { return seat_; }
    bool riding() const override { return seat_ != VehicleSeat::None; }
    bool transitioning() const { return passage_.has_value(); }
    bool engine() const override { return engine_; }
    bool handbrake() const { return handbrake_; }
    bool resting() const { return resting_; }
    bool headlights() const { return headlights_; }
    bool wipers() const { return wipers_; }
    bool hazard() const { return hazard_; }
    bool radio() const { return radio_; }
    bool horn() const { return horn_; }
    VehicleCamera camera() const { return camera_; }
    float speed() const override; // m/s; negativo de ré.
    float rpm() const;
    int gear() const;
    int direction() const { return direction_; }
    float steering() const { return steering_; } // -1..1.
    bool upright() const;
    glm::vec3 position() const override; // Origem do modelo, local.
    glm::vec3 seatPosition() const override { return local(seat_ == VehicleSeat::Passenger ? profile_.passenger : profile_.seat); }
    glm::vec3 cargoPosition() const { return local(profile_.cargo); }
    float yaw() const;          // Radianos de +X para +Z.
    const std::string& cargo() const { return cargo_; } // ID da criatura no compartimento; vazio: nada.
    const std::array<VehiclePhysics::Wheel,4>& wheels() const;
    bool autopilot() const { return goal_.has_value(); }
    // Contadores para quem reage a acontecimentos.
    unsigned boardings() const override { return boardings_; }
    unsigned exits() const override { return exits_; }
    unsigned parkings() const override { return parkings_; }
    unsigned impacts() const override { return impacts_; }
    float lastImpact() const override { return lastImpact_; } // m/s.

    bool nearDoor(bool passenger) const; // O jogador a pé alcança a porta.
    std::string board(bool passenger) override;
    std::string leave() override;
    std::string ignition(bool on) override;
    std::string shift(int delta); // Só no câmbio manual.
    std::string recover();
    bool transportSupported() const; // Usa apoio e colisão do estacionamento sem mover nem acordar o veículo.
    std::string park(glm::dvec3 global, float yaw); // Recusa sem mover quando não há chão, volume ou saída.
    std::string parkHome() { return park(glm::dvec3(profile_.origin),0); } // A vaga de origem do pacote.
    std::string loadCreature();                      // Carrega a criatura presa ou morta ao lado da caçamba, ou descarrega.
    std::string drive(glm::vec3 destination, float speedLimit) override; // Piloto automático até o ponto local.
    void stop() { goal_.reset(); }
    void setHeadlights(bool on) { headlights_ = on; }
    void setWipers(bool on) { wipers_ = on; }
    void setHazard(bool on) { hazard_ = on; }
    void setRadio(bool on) { radio_ = on; }
    void setHandbrake(bool on) { latched_ = on; handbrake_ = on; }
    void setCamera(VehicleCamera camera) { camera_ = camera; }
    void setSway(float sway) { sway_ = sway; } // 1: a cabine segue o balanço inteiro; 0: olhos firmes.
    void honk(float seconds) { honk_ = seconds; }

    void enter(bool passenger) { goal_.reset(); sit(passenger); } // Chegada já embarcada.
    void migrateSeat() override;
    void advanceTailgate(float dt, bool open);
    void swingDoor(bool passenger) { doorClock_[passenger] = 0; }

    // A tecla de uma das `actions`. nullopt: o veículo não a quer agora e ela segue para o resto do jogo.
    std::optional<std::string> press(std::string_view action);

    // Um passo do quadro. `moving`: trânsito e gente, sem o próprio veículo nem o jogador.
    void advance(float dt, DriveControls controls, float wetness, std::span<const Body> moving,
                 VehicleFrameMeasure* measured = nullptr);
    // Depois de o jogador andar: assento, olhos e câmera.
    void follow(float dt);
    void present(View& view) const;
    void stance(Stance& pose) const;
    VehicleSound sound() const;

    // O corpo que os outros não atravessam, e o mesmo como círculos para o trânsito e os pedestres.
    Body footprint() const;
    std::array<Mover,3> movers() const;
    StreetVehicle streetVehicle() const;
    // Um ponto da planta junto à vaga original acompanha o veículo.
    bool attached(glm::vec3 rest) const;
    glm::vec3 carried(glm::vec3 rest) const;

    nlohmann::json save() const override;
    void check(const nlohmann::json& in) const override;
    void load(const nlohmann::json& in) override;
    void translate(glm::vec3 d);

private:
    enum class PassageKind { Board, Leave, Return };
    struct Passage { PassageKind kind; float elapsed; glm::vec3 foot, eye; };
    struct Pose { glm::vec3 position; glm::quat rotation; };
    glm::vec3 local(glm::vec3 point) const;   // Ponto do chassi no mundo.
    glm::vec3 restOrigin() const;
    bool fits(const VehiclePhysics::Pose& pose) const;
    // Pose apoiada nas quatro rodas em `at` (XZ e altura pedida); nulo sem apoio ou com o chão torcido.
    std::optional<VehiclePhysics::Pose> rest(glm::vec3 at, float yaw) const;
    std::optional<glm::vec3> exitSpot() const;
    bool exitClear(glm::vec3 spot) const;
    float seating() const;
    float doorOpening(bool passenger) const;
    void sit(bool passenger);

    const VehicleProfile profile_;
    const Room& room_;
    Exploration& player_;
    View& view_;
    Systems& systems_;
    std::unique_ptr<VehiclePhysics> physics_;
    VehicleSeat seat_ = VehicleSeat::None;
    VehicleCamera camera_ = VehicleCamera::Cabin;
    bool engine_ = false, handbrake_ = true, latched_ = true, headlights_ = false, wipers_ = false, hazard_ = false,
         radio_ = false, horn_ = false, throttleHeld_ = false, brakeHeld_ = false;
    bool resting_ = false;
    float restPose_ = 0.f;
    int direction_ = 1, gear_ = 1;
    float steering_ = 0, honk_ = 0, clock_ = 0, noiseClock_ = 0, shifting_ = 1;
    float lastImpact_ = 0, moved_ = 0, seatedYaw_ = 0;
    std::array<float,2> doorClock_{1.1f,1.1f};
    float tailgate_ = 0, tailgateHold_ = 0;
    std::string cargo_;
    float cargoMass_ = 0;
    std::optional<Passage> passage_;
    std::optional<glm::vec3> goal_;
    float goalSpeed_ = 0;
    unsigned boardings_ = 0, exits_ = 0, parkings_ = 0, impacts_ = 0;
    uint64_t hornSerial_{};
    glm::dvec3 hornSource_{};
    DriveControls applied_;
    float sway_ = 1, steadyHeight_ = 0;
};

} // namespace venn
