#pragma once

#include "node.hpp"
#include <span>

namespace venn {

// Mesmos comandos da direção manual. Uma resposta não vazia é a causa da recusa.
struct VehicleControl {
    virtual ~VehicleControl() = default;
    virtual std::string board(bool passenger) = 0;
    virtual std::string leave() = 0;
    virtual std::string ignition(bool on) = 0;
    virtual std::string drive(glm::vec3 destination, float speedLimit) = 0;
    virtual float speed() const = 0;
    virtual bool engine() const = 0;
    virtual bool riding() const = 0;
    virtual glm::vec3 position() const = 0;
    // Ponto local da cena: banco ocupado ou motorista quando vazio.
    virtual glm::vec3 seatPosition() const = 0;
    virtual unsigned boardings() const = 0;
    virtual unsigned exits() const = 0;
    virtual unsigned parkings() const = 0;
    virtual unsigned impacts() const = 0;
    virtual float lastImpact() const = 0;
};

std::span<const NodeEntry> vehicleNodes();

} // namespace venn
