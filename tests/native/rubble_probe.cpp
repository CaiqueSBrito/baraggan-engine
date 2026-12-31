// Banco de prova dos escombros sobre peças que uma regra move ou esconde: Rubble e Room de verdade, com o Jolt e sem GPU.
// Roteiro JSON pela entrada padrão; sai uma lista com a resposta de cada passo. Compilado e conferido por test_rubble.py.
#include "../../src/world/height_grid.hpp"
#include "../../src/world/vg10.hpp"
#include "../../src/gameplay/exploration.hpp"
#include "../../src/physics/rubble.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <chrono>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>

namespace {
using namespace venn;
using Json = nlohmann::json;
constexpr int bodies = 6, table = 4, shelf = 5; // Os quatro primeiros são mesa, poltrona, tapete e radiola.

// Terreno plano com duas peças da Biblioteca: a mesa em x = 0 e a estante em x = 6, com tampo a 1 m.
Room build() {
    Room room;
    vg10::layout(room);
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
        if (verb == "antecipar") { // Mesma grade do paginar, com a próxima página pedida ao worker antes de ser lida.
            const auto path = with.get<std::string>();
            auto source = std::make_shared<HeightGrid::FileSource>();
            source->file.open(path, std::ios::binary);
            if (!source->file) throw std::runtime_error("Falha ao abrir a grade de prova: " + path);
            source->heightOffset = 0;
            const HeightGrid grid{
                .origin = {0, 0}, .spacing = 1, .nx = 2047, .nz = 2047,
                .heights = {}, .material = "solo", .fileSource = source,
            };
            using Clock = std::chrono::steady_clock;
            const auto waitIdle = [&source] {
                const auto deadline = Clock::now() + std::chrono::seconds(10);
                while (source->stats().busy) {
                    if (Clock::now() > deadline) throw std::runtime_error("Pré-carga sem terminar em 10 s");
                    std::this_thread::yield();
                }
            };
            Json values = Json::array();
            using Rep = std::chrono::nanoseconds::rep;
            Rep worst = 0;
            const auto timed = [&](uint32_t i, uint32_t j) {
                const auto t0 = Clock::now();
                const float y = grid.vertex(i, j).y;
                worst = std::max(worst, std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - t0).count());
                return y;
            };
            (void)timed(0, 0); // Primeiro acesso: miss por demanda, fora dos valores.
            for (uint32_t pz = 0; pz < 10; ++pz)
                for (uint32_t px = 0; px < 10; ++px) {
                    grid.prefetch({double(px*128),double(pz*128)});
                    waitIdle();
                    values.push_back(timed(px*128, pz*128));
                }
            values.push_back(timed(0, 0)); // Volta à primeira, já descartada: miss por demanda.
            const auto s = source->stats();
            grid.prefetch({2047.0,2047.0}); // Pré-carga distante ainda pendente ao sair.
            return {{"valores",values},{"paginas",s.pages},{"cargas",s.loads},{"descartes",s.evictions},
                {"misses",s.blockingMisses},{"precargas",s.preloads},{"pior_ns",worst}};
        }
        if (verb == "paginar") { // Mais páginas do que o cache guarda e, no fim, a volta à primeira, já descartada.
            const auto path = with.get<std::string>();
            auto source = std::make_shared<HeightGrid::FileSource>();
            source->file.open(path, std::ios::binary);
            if (!source->file) throw std::runtime_error("Falha ao abrir a grade de prova: " + path);
            source->heightOffset = 0;
            const HeightGrid grid{
                .origin = {0, 0}, .spacing = 1, .nx = 2047, .nz = 2047,
                .heights = {}, .material = "solo", .fileSource = source,
            };
            Json values = Json::array();
            for (uint32_t pz = 0; pz < 10; ++pz)
                for (uint32_t px = 0; px < 10; ++px) values.push_back(grid.vertex(px*128, pz*128).y);
            values.push_back(grid.vertex(0, 0).y);
            return {{"valores",values},{"paginas",source->pages.size()},{"cargas",source->loads},{"descartes",source->evictions}};
        }
        if (verb == "grade" || verb == "grade-arquivo") {
            // Com arquivo, a cópia em RAM fica em -2 para denunciar quem não lê o disco.
            const bool fromFile = verb == "grade-arquivo";
            auto grid = std::make_shared<HeightGrid>(HeightGrid{
                .origin = {-128, -1}, .spacing = 1, .nx = 256, .nz = 2,
                .heights = std::vector<float>(257 * 3, fromFile ? -2.f : with.get<float>()), .material = "solo",
            });
            if (fromFile) {
                const auto path = with.get<std::string>();
                auto source = std::make_shared<HeightGrid::FileSource>();
                source->file.open(path, std::ios::binary);
                if (!source->file) throw std::runtime_error("Falha ao abrir a grade de prova: " + path);
                source->heightOffset = 16;
                grid->fileSource = std::move(source);
            }
            room.heightGrid = std::move(grid);
            rubble.replaceRoom(room);
            return {};
        }
        if (verb == "cair" || verb == "cair-grade") { // Uma pedra de 20 cm sobre cada x pedido.
            const float height = verb == "cair-grade" ? 3.3f : 1.3f;
            std::vector<Fragment> stones;
            for (const auto& x : with) stones.push_back({{{{x.get<float>(),height,0},{.2f,.2f,.2f},0}},{}});
            rubble.collapse(stones);
            return {};
        }
        if (verb == "estabilizar-grade") {
            for (int i = 0; i < 2500; ++i) {
                rubble.advance(1/60.f);
                const auto snapshot = rubble.snapshot();
                if (!snapshot.poses.empty() && std::ranges::none_of(snapshot.poses, [](const auto& pose) { return pose.active; }))
                    return true;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            return false;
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
        if (verb == "encher") { // Colisores longe das peças, como a mata em volta de uma casa.
            for (int i = 0; i < with.get<int>(); ++i)
                room.bodies.push_back({{40+i%100,40+i/100},{.2f,.2f},{1,0},0,1});
            room.removed.resize(room.bodies.size(),0);
            original = room;
            return rubble.replaceRoom(room), Json();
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
