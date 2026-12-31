#include "../../src/render/weather_cover.hpp"
#include "../../src/world/weather_exposure.hpp"
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <span>
#include <stdexcept>

// compile_probe() liga com --wrap=_Znwm.
extern "C" void* __real__Znwm(std::size_t);
extern "C" void* __wrap__Znwm(std::size_t n) { return __real__Znwm(n); }

namespace {
using namespace venn;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

bool covered(std::span<const std::uint32_t> words, glm::vec3 world) {
    if (words.empty()) return false;
    constexpr std::size_t headerSize = 7;
    constexpr std::size_t rectangleSize = 6;
    require(words.size() >= headerSize, "payload: cabeçalho incompleto");
    const auto asFloat = [&](std::size_t i) { return std::bit_cast<float>(words[i]); };
    const auto width = words[0], height = words[1];
    const float originX = asFloat(2), originZ = asFloat(3), side = asFloat(4);
    require(width && height && std::isfinite(originX) && std::isfinite(originZ) &&
            std::isfinite(side) && side > 0, "payload: grade inválida");
    const float x = std::floor((world.x - originX) / side);
    const float z = std::floor((world.z - originZ) / side);
    if (!(x >= 0 && z >= 0 && double(x) < width && double(z) < height)) return false;

    const std::size_t idsAt = words[5], rectanglesAt = words[6];
    require(headerSize <= idsAt && idsAt <= rectanglesAt && rectanglesAt <= words.size(),
            "payload: seções fora de ordem ou de alcance");
    const std::uint64_t cell = std::uint64_t(x) + std::uint64_t(z) * width;
    require(cell + 1 < idsAt - headerSize, "payload: faltam offsets para a célula");
    const std::size_t offset = headerSize + std::size_t(cell);
    const std::size_t begin = words[offset], end = words[offset + 1];
    require(begin <= end && end <= rectanglesAt - idsAt, "payload: intervalo de IDs inválido");
    for (std::size_t i = begin; i < end; ++i) {
        const std::size_t id = words[idsAt + i];
        require(id < (words.size() - rectanglesAt) / rectangleSize, "payload: ID sem retângulo completo");
        const std::size_t rect = rectanglesAt + rectangleSize * id;
        if (weather_cover::weatherCoverContains(world,
                {asFloat(rect), asFloat(rect + 1), asFloat(rect + 2), asFloat(rect + 3)},
                asFloat(rect + 4), words[rect + 5] != 0)) return true;
    }
    return false;
}

struct Sample {
    GlobalPoint point;
    bool exposed;
};

void checkExposure(const RoomGeometry& room, std::span<const std::uint32_t> words,
                   const Sample& sample, const char* phase) try {
    const bool perceived = weatherExposed(room, room.frame.toLocal(sample.point).value);
    require(perceived == sample.exposed, perceived ? "percepção: exposto" : "percepção: coberto");
    const bool decoded = !covered(words, glm::vec3(sample.point.value));
    require(decoded == sample.exposed, decoded ? "payload: exposto" : "payload: coberto");
} catch (const std::runtime_error& error) {
    const auto& p = sample.point.value;
    std::fprintf(stderr, "%s, ponto (%g, %g, %g): esperado %s; %s\n",
                 phase, p.x, p.y, p.z, sample.exposed ? "exposto" : "coberto", error.what());
    std::exit(EXIT_FAILURE);
}
} // namespace

int main() try {
    RoomGeometry room;
    room.zones.push_back({{-8.f, -4.f}, {-4.f, 0.f}, 0.f, {}});
    // A laje fica fora da zona para isolar a cobertura pela geometria.
    room.slabs.push_back({{0.f, 1.f}, {4.f, 5.f}, 2.f, 2.2f});
    room.reindex();
    WeatherCover cover;
    cover.update(room);

    const GlobalPoint inZone{{-6., 1., -2.}};
    const GlobalPoint underSlab{{2., 1., 3.}};
    const Sample samples[] = {
        {inZone, false},
        {{{-8., 0., -4.}}, false},
        {{{-4., 1., -2.}}, true},
        {{{-6., 3., -2.}}, true},
        {{{-6., -.01, -2.}}, true},
        {{{-9., 1., -2.}}, true},
        {underSlab, false},
        {{{4., 1., 5.}}, false},
        {{{4.01, 1., 5.}}, true},
        {{{2., 1.99, 3.}}, true},
        {{{2., 2.01, 3.}}, true},
        {{{2., 1.97, 3.}}, false},
        {{{100., 1., 100.}}, true},
    };
    const auto checkTable = [&](const char* phase) {
        const auto words = cover.words();
        for (const auto& sample : samples) checkExposure(room, words, sample, phase);
    };
    checkTable("base inicial");

    const OriginFrame old = room.frame;
    const OriginFrame next = old.candidate(GlobalPoint{{64., 3., -32.}}, 1.);
    require(next.global() != old.global(), "rebase: a base não se deslocou");
    room.translateGeometry(glm::vec3(old.global() - next.global()));
    room.frame = next;
    cover.update(room);
    checkTable("após rebase");

    room.slabs.clear();
    room.reindex();
    cover.update(room);
    checkExposure(room, cover.words(), {underSlab, true}, "sem laje");
    checkExposure(room, cover.words(), {inZone, false}, "sem laje");

    room.zones.clear();
    room.reindex();
    cover.update(room);
    checkExposure(room, cover.words(), {underSlab, true}, "sem laje nem zona");
    checkExposure(room, cover.words(), {inZone, true}, "sem laje nem zona");
    require(cover.words().empty(), "sem laje nem zona: restou índice no payload");
    return EXIT_SUCCESS;
} catch (const std::runtime_error& error) {
    std::fprintf(stderr, "%s\n", error.what());
    return EXIT_FAILURE;
}
