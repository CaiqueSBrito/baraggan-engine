#pragma once

#include "../render/view.hpp"
#include "../world/room_contents.hpp"
#include <algorithm>
#include <array>
#include <span>

namespace venn {
// Portas, tampa e direção do veículo sem perfil de condução, parado. Só apresentação: refeito da partida, sem entrar no
// arquivo salvo. O que anda é de gameplay/driving.hpp.
class VehicleRig {
public:
    void swing(VehiclePart::Kind door) { door_[door == VehiclePart::PassengerDoor] = 0; } // Abre e volta a fechar.
    void steer(float input, float dt) { steering_ = std::clamp(steering_+input*dt*1.6f,-1.f,1.f); } // Positivo: direita.
    float steering() const { return steering_; }
    void reset() { *this = {}; }
    void advance(std::span<const VehiclePart> parts, bool tailgate, float dt, View& view) {
        for (float& clock : door_) clock = std::min(cycle,clock+dt);
        tailgate_ = std::clamp(tailgate_+(tailgate ? dt : -dt)*1.6f,0.f,1.f);
        view.vehicle = {};
        view.vehicle.steeringWheel = steering_;
        view.vehicle.tailgate = tailgate_;
        for (size_t i = 0; i < door_.size(); ++i)
            view.vehicle.doors[i] = std::clamp(std::min(door_[i]/.45f,(cycle-door_[i])/.55f),0.f,1.f);
        for (const auto& part : parts)
            if (part.kind == VehiclePart::SteerWheel) view.vehicle.steer = steering_*part.angle;
    }
private:
    static constexpr float cycle = 1.6f; // Segundos de abrir, segurar e fechar uma porta.
    std::array<float,2> door_{cycle,cycle};
    float tailgate_{}, steering_{};
};
}
