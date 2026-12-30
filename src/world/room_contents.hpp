#pragma once

#include "../actors/actors.hpp"
#include "placement.hpp"
#include "../gameplay/playable.hpp"
#include "../gameplay/vehicle_profile.hpp"
#include "../render/view.hpp"
#include "room_lights.hpp"
#include <glm/gtc/quaternion.hpp>
#include <cstdint>
#include <string>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace venn {
struct City;
// Peça articulada do veículo: gira em torno de `axis` no pivô, em coordenadas do pacote.
struct VehiclePart {
    // Na ordem de scene/vehicle.py: KINDS.
    enum Kind : uint8_t { DriverDoor, PassengerDoor, Tailgate, SteeringWheel, SteerWheel, Wheel,
                          SpeedNeedle, RevNeedle, Wiper, HeadLamp, BrakeLamp, ReverseLamp };
    std::string id;
    Kind kind;
    glm::vec3 pivot, axis;
    float angle; // Radianos do aberto, do esterço máximo ou do curso do ponteiro e da palheta.
};
// Espelho preso a uma fatia do rig (a peça, ou o chassi em parts.size() em diante), em repouso no pacote.
struct VehicleMirror { Mirror glass; uint32_t slot; };
struct RigPose { glm::vec4 turn{0,0,0,1}, at{}; }; // Quaternion xyzw e deslocamento, como em wind.slang.
inline constexpr float dialSpeed = 50.f, dialRevs = 6000.f; // Fundo de escala do painel: m/s (180 km/h) e rpm.
inline constexpr float lampRecess = .03f; // Metros que a lente apagada recua para trás da carroceria.

// Ângulo da peça em torno do eixo dela; a rolagem das rodas entra só em vehiclePose.
inline float partAngle(const VehiclePart& part, const VehicleView& v) {
    const auto share = [](float value) { return std::clamp(value,0.f,1.f); };
    switch (part.kind) {
    case VehiclePart::DriverDoor: return part.angle*v.doors[0];
    case VehiclePart::PassengerDoor: return part.angle*v.doors[1];
    case VehiclePart::Tailgate: return part.angle*v.tailgate;
    case VehiclePart::SteeringWheel: return -part.angle*v.steeringWheel; // Virar à direita é giro negativo.
    case VehiclePart::SteerWheel: return -v.steer;
    case VehiclePart::SpeedNeedle: return v.power ? part.angle*share(std::abs(v.speed)/dialSpeed) : 0.f;
    case VehiclePart::RevNeedle: return v.power ? part.angle*share(v.rpm/dialRevs) : 0.f;
    case VehiclePart::Wiper: return part.angle*v.wiper;
    default: return 0.f;
    }
}

// A palheta repousa na horizontal do vidro, no sentido de cross(cima,axis), e o curso positivo a levanta;
// repetido em glass.frag.slang. `low` e `high`: caixa em repouso da malha dela. Devolve o comprimento que varre.
inline float wiperReach(const VehiclePart& part, glm::vec3 low, glm::vec3 high) {
    const glm::vec3 parked = glm::normalize(glm::cross(glm::vec3(0,1,0),part.axis));
    const glm::vec3 reach = glm::max(parked*(low-part.pivot),parked*(high-part.pivot));
    return reach.x+reach.y+reach.z;
}

// Roda do perfil mais próxima do pivô da peça.
inline size_t wheelOf(const VehiclePart& part, const VehicleProfile& drive) {
    size_t best = 0;
    for (size_t i = 1; i < drive.wheels.size(); ++i)
        if (glm::distance(part.pivot,drive.origin+drive.wheels[i]) < glm::distance(part.pivot,drive.origin+drive.wheels[best]))
            best = i;
    return best;
}

// Pose da fatia `slot` do rig, em coordenadas do pacote: a peça, levada pelo chassi quando o veículo anda.
// Fatia sem peça é o próprio chassi.
inline RigPose vehiclePose(std::span<const VehiclePart> parts, const VehicleProfile* drive, size_t slot,
                           const VehicleView& v) {
    glm::quat turn{1,0,0,0};
    glm::vec3 at{0};
    if (slot < parts.size()) {
        const VehiclePart& part = parts[slot];
        turn = glm::angleAxis(partAngle(part,v),part.axis);
        glm::vec3 lift{0};
        if (drive && (part.kind == VehiclePart::SteerWheel || part.kind == VehiclePart::Wheel)) {
            const size_t wheel = wheelOf(part,*drive);
            turn = turn*glm::angleAxis(-v.spin[wheel],glm::vec3(0,0,1));
            lift.y = v.travel[wheel];
        }
        at = part.pivot-turn*part.pivot+lift;
        const bool lit = part.kind == VehiclePart::HeadLamp ? v.headlights :
                         part.kind == VehiclePart::BrakeLamp ? v.brake :
                         part.kind == VehiclePart::ReverseLamp ? v.reverse : true;
        if (!lit) at -= part.axis*lampRecess;
    }
    if (drive && v.present) {
        at = glm::vec3(v.position)+v.rotation*(at-drive->origin);
        turn = v.rotation*turn;
    }
    return {{turn.x,turn.y,turn.z,turn.w},glm::vec4(at,0)};
}
struct RoomContents {
    std::shared_ptr<const City> city; // Vida do bairro; nulo sem ela.
    std::vector<PlacedActor> npcs; // Os que têm modelo, como foram postos na planta.
    std::vector<MarkList> npcMarks; // Dono das listas que `npcs[i].marks` mostra; reservado antes de povoar.
    // Perfis de movimento desta cena, para Actors::setMotion; nulo, valem os do pacote.
    std::shared_ptr<const nlohmann::json> profiles;
    // Criaturas soltas desta cena e as fichas delas: {creatures, species}; nulo quando não há nenhuma.
    std::shared_ptr<const nlohmann::json> creatures;
    // Onde a partida livre começa; vazio, vale a câmera do pacote.
    struct Start { glm::vec3 eye, forward; };
    std::optional<Start> start;
    // Personagens jogáveis desta cena além do de sempre.
    std::vector<Playable> players;
    std::vector<ItemDef> items; // Os que existem nesta cena: os de fábrica e os dela.
    // `studio.treatments`: o que esta cena muda nos procedimentos de socorro; nulo, valem os de fábrica.
    std::shared_ptr<const nlohmann::json> treatments;
    std::vector<DevicePlacement> devices;
    std::vector<VehiclePart> vehicle; // Não acompanha translate(): fica nas coordenadas da malha.
    std::optional<VehicleProfile> drive; // Veículo que anda; vazio, fica onde o pacote o pôs.
    std::vector<VehicleMirror> vehicleMirrors;
    int vehicleLights = -1; // Primeiro dos dois faróis dele entre as luzes; -1 sem veículo que ande.
};
} // namespace venn
