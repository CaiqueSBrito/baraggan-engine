// Corpo de NPC em camada oculta: sai dos índices do desenho e continua posado para o jogo.
#include "../../src/actors/actors.hpp"
#include "../../src/physics/ragdoll.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <iostream>
#include <stdexcept>

using namespace venn;

int main(int argc, char** argv) try {
    if (argc != 3) throw std::invalid_argument("uso: probe elenco.vig modelo");
    Actors actors(argv[1]);
    nlohmann::json out = nlohmann::json::array();
    // O primeiro é o mais perto: entra antes nos vértices, e os índices do segundo têm de pular os dele.
    for (const auto& [first, second] : {std::pair{false, false}, std::pair{true, false}, std::pair{true, true}}) {
        PlacedActor people[]{{"perto", argv[2], {0.f, 0.f, 2.f}, 0.f}, {"longe", argv[2], {1.f, 0.f, 3.f}, 0.f}};
        people[0].concealed = first;
        people[1].concealed = second;
        // Os primeiros quadros só carregam o modelo.
        for (int frame = 0; frame < 30; ++frame) actors.animate({0.f, 1.6f, 0.f}, 1.f / 60.f, {}, people);
        const auto indices = actors.indices();
        size_t parts = 0;
        for (const auto& body : actors.bodies()) parts += size_t(body.bands[0]) + body.bands[1] + body.bands[2];
        out.push_back({{"indices", indices.size()}, {"parts", parts}, {"bodies", actors.bodies().size()},
                       {"lowest", indices.empty() ? 0u : std::ranges::min(indices)},
                       {"vertices", actors.bodies().empty() ? 0u : actors.bodies().front().deformation.count},
                       {"solid", actors.figure("perto").has_value() && actors.figure("longe").has_value()}});
    }
    std::cout << out.dump() << '\n';
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
