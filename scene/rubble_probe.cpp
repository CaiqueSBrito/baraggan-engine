// Banco de prova dos escombros sobre peças que uma regra move ou esconde: Rubble e Room de verdade, com o Jolt e sem GPU.
// Roteiro JSON pela entrada padrão; sai uma lista com a resposta de cada passo. Compilado e conferido por test_rubble.py.
#include "../venn/exploration.hpp"
#include "../venn/rubble.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <iostream>

namespace {
using namespace venn;
using Json = nlohmann::json;
constexpr int bodies = 6, table = 4, shelf = 5; // Os quatro primeiros são mesa, poltrona, tapete e radiola.

// Terreno plano com duas peças da Biblioteca: a mesa em x = 0 e a estante em x = 6, com tampo a 1 m.
Room build() {
    Room room;
    room.hasNavigation = true;
    for (int i = 0; i < table; ++i) room.bodies.push_back({{20+3*i,20},{.2f,.2f},{1,0},0,.5f});
    room.bodies.push_back({{0,0},{.8f,.8f},{1,0},0,1});
    room.bodies.push_back({{6,0},{.8f,.8f},{1,0},0,1});
    room.removed.assign(bodies,0);
    for (const int i : {table,shelf}) {
        Thing piece;
        piece.id = i == table ? "A/instance/mesa" : "A/instance/estante";
        piece.kind = Target::Kind::Object;
        piece.body = i;
        piece.bodies = 1;
        piece.placed = true;
        room.things.push_back(piece);
    }
    room.reindex();
    return room;
}

struct Bench {
    Json play(const std::string& verb, const Json& with) {
        if (verb == "cair") { // Uma pedra de 20 cm sobre cada x pedido.
            std::vector<Fragment> stones;
            for (const auto& x : with) stones.push_back({{{{x.get<float>(),1.3f,0},{.2f,.2f,.2f},0}},{}});
            rubble.collapse(stones);
            return {};
        }
        if (verb == "mover") { // Como SceneTargets::apply.
            room.bodies[with[0]].center.x = with[1];
            room.reindex();
            ++room.shifted;
            return {};
        }
        if (verb == "esconder") {
            room.removed[with[0]] = with[1].get<bool>();
            ++room.shifted;
            return {};
        }
        if (verb == "passar") { // Segundos, na ordem de Incident::advance.
            for (int i = 0; i < int(with.get<float>()*60); ++i) {
                rubble.follow(room);
                rubble.advance(1/60.f);
                rubble.sync(room);
            }
            return {};
        }
        if (verb == "seguir") return rubble.follow(room), Json();
        if (verb == "romper") { // Como Incident::rebuild: a casa volta de `original`, com o que as regras mudaram.
            original.follow(room);
            room = original;
            rubble.replaceRoom(room);
            return {};
        }
        if (verb == "pedras") {
            Json out = Json::array();
            for (const auto& pose : rubble.snapshot().poses)
                out.push_back({{"x",pose.position.x},{"y",pose.position.y},{"parada",!pose.active}});
            return out;
        }
        if (verb == "repouso") return int(room.bodies.size())-bodies; // Colisores que os escombros parados deram à casa.
        throw std::runtime_error("passo desconhecido: " + verb);
    }

    Room room = build(), original = room;
    Rubble rubble{room};
};
} // namespace

int main() try {
    const Json plan = Json::parse(std::cin);
    Json out = Json::array();
    Bench bench;
    for (const auto& step : plan) out.push_back(bench.play(step.begin().key(),step.begin().value()));
    std::cout << out << '\n';
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
