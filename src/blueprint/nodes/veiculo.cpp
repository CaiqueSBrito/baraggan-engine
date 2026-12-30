#include "veiculo.hpp"

#include <array>

namespace venn {
namespace {

void finish(NodeCall& call, std::string_view reason) {
    call.out(0,reason);
    call.go(reason.empty() ? 0 : 1);
}

VehicleControl* vehicle(NodeCall& call) {
    if (!call.systems.vehicle) finish(call,"Esta cena não tem veículo dirigível.");
    return call.systems.vehicle;
}

void embarcar(NodeCall& call) {
    if (auto* car = vehicle(call)) finish(call,car->board(call.flag(0)));
}

void sair(NodeCall& call) {
    if (auto* car = vehicle(call)) finish(call,car->leave());
}

void motor(NodeCall& call) {
    if (auto* car = vehicle(call)) finish(call,car->ignition(call.flag(0)));
}

void destino(NodeCall& call) {
    auto* car = vehicle(call);
    if (!car) return;
    const auto point = call.systems.targets->at(call.target(0));
    if (!point) return finish(call,"O alvo não tem posição no mundo.");
    finish(call,car->drive(*point,float(call.number(1,6))));
}

void estado(NodeCall& call) {
    const auto* car = call.systems.vehicle;
    if (!car) return call.stop("veiculo.estado: configure um veículo dirigível no projeto.");
    call.out(0,double(car->speed()));
    call.out(1,car->engine());
    call.out(2,car->riding());
}

constexpr auto entries = std::to_array<NodeEntry>({
    {"veiculo.embarcar",embarcar}, {"veiculo.sair",sair}, {"veiculo.motor",motor},
    {"veiculo.destino",destino}, {"veiculo.estado",estado},
});

} // namespace

std::span<const NodeEntry> vehicleNodes() { return entries; }

} // namespace venn
