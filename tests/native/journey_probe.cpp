// Banco de prova da campanha sem cena: andamento, arquivo e o que um contexto passa ao outro (test_journey.py).
#include "../../src/case/journey.hpp"
#include "../../src/case/journey_world.hpp"
#include "../../src/case/occurrence_spec.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <iostream>
#include <map>
#include <stdexcept>
#include <vector>

using nlohmann::json;
using namespace venn;

extern "C" void* __real__Znwm(std::size_t size);
extern "C" void* __wrap__Znwm(std::size_t size) { return __real__Znwm(size); }

int main() {
    const json input = json::parse(std::cin);
    const auto campaign = std::make_shared<CampaignSpec>(CampaignSpec::load(input.at("campanha").get<std::string>()));
    constexpr std::array<std::string_view, 7> states{"unknown", "offered", "accepted", "running", "suspended", "concluded", "abandoned"};
    std::map<std::string, Journey, std::less<>> journeys;
    json out = json::array();
    try {
        for (const json& step : input.at("passos")) {
            const std::string op = step.at(0);
            if (op == "abrir") {
                journeys.insert_or_assign(step.at(1).get<std::string>(), Journey(input.at("arquivo").get<std::string>(), campaign));
                out.push_back(true);
                continue;
            }
            if (op == "mundo") { // {contexto, cena, mundo, saber, corpos, npcs, vestigios, mesmaPlanta}
                json args = step.at(1);
                const std::string id = args.value("contexto", "");
                const auto bodies = args.value("corpos", std::vector<std::string>{}), npcs = args.value("npcs", std::vector<std::string>{}),
                           traces = args.value("vestigios", std::vector<std::string>{});
                const journey::Context context{id, [&](std::string_view one) { return std::ranges::contains(bodies, one); },
                                               [&](std::string_view one) { return std::ranges::contains(npcs, one); }, traces,
                                               args.value("primeiro", false)};
                json world = args.value("mundo", json::object()), knowledge = args.value("saber", json::object()), scene = args.at("cena");
                const bool withVehicle = args.contains("veiculo"); json vehicle = withVehicle ? args.at("veiculo") : json(); std::string refusal;
                try {
                    if (args.value("guardar", false)) {
                        if (withVehicle) journey::captureCargo(vehicle,scene,id);
                        journey::harvest(world, knowledge, scene, context);
                    } else {
                        journey::overlay(scene, world, knowledge, context, args.value("mesmaPlanta", true));
                        if (withVehicle) journey::restoreCargo(vehicle,scene);
                    }
                } catch (const std::invalid_argument& cause) {
                    if (!withVehicle) throw;
                    refusal = cause.what();
                }
                json result{{"cena",scene},{"mundo",world},{"saber",knowledge}};
                if (withVehicle) result.update({{"veiculo",vehicle},{"recusa",refusal}});
                out.push_back(std::move(result));
                continue;
            }
            if (op == "impactos" || op == "golpes") {
                json document = step.at(1), scene = json::object();
                if (op == "impactos") journey::impactsFromGolpes(document);
                else journey::golpesFromImpacts(document, scene);
                out.push_back(op == "impactos" ? document : scene);
                continue;
            }
            Journey& game = journeys.at(step.at(1).get<std::string>());
            if (op == "mover") {
                const auto found = std::ranges::find(states, step.at(3).get<std::string>());
                out.push_back(game.move(step.at(2).get<std::string>(), ContractState(found - states.begin())));
            } else if (op == "recibo") out.push_back(game.receipt(step.at(2).get<std::string>(), step.at(3).get<std::string>(), step.at(4)));
            else if (op == "salvar") out.push_back(game.save());
            else if (op == "carregar") out.push_back(game.reload());
            else if (op == "guardada") out.push_back(game.stored());
            else out.push_back(game.describe());
        }
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s", error.what());
        return 1;
    }
    std::cout << out.dump();
}
