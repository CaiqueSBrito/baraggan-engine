#pragma once
#include <Jolt/Jolt.h>
#include <Jolt/Physics/Collision/Shape/Shape.h>
#include <glm/vec3.hpp>
#include <chrono>
#include <cstdint>
#include <exception>
#include <optional>
#include <memory>
#include <vector>

namespace venn {
struct Body;
struct HeightGrid;
class OriginFrame;
struct Room;
struct View;
}

// Geometria sólida compartilhada pela casa e pelas quedas: colisores fixos e o runtime do Jolt.
namespace venn::solids {

// Registro global do Jolt. Um por processo; quem guarda o ponteiro mantém o registro vivo.
struct JoltRuntime {
    JoltRuntime();
    ~JoltRuntime();
    JoltRuntime(const JoltRuntime&) = delete;
    JoltRuntime& operator=(const JoltRuntime&) = delete;
};

std::shared_ptr<const JoltRuntime> joltRuntime();

struct FixedBox {
    glm::vec3 center, half;
    float yaw;
    int body = -1; // Em Room::bodies; -1: solo, laje ou degrau.
};
struct Area { glm::vec3 low, high; };

FixedBox fixedBox(const Body& body);

constexpr unsigned maxFixed = 8192;

// Sem relevo, o chão é um lote plano em volta das zonas da casa; só X e Z contam.
Area openLot(const Room& room);

JPH::ShapeRefC boxShape(glm::vec3 half);

// Malhas estáticas do relevo em coordenadas globais, uma por bloco de até 128x128 células. Sem grade, vazio.
// Com area, só entram os blocos que tocam a área em XZ.
void terrainCells(const HeightGrid& grid, const OriginFrame& frame, const Area& area, std::vector<uint64_t>& cells);
// fromFile true lê as alturas do descritor do pacote e só vale no worker; falha de I/O não cai em memória.
JPH::ShapeRefC terrainShape(const HeightGrid& grid, const OriginFrame& frame, uint64_t cell, bool fromFile = false);
std::vector<JPH::ShapeRefC> terrainShapes(const Room& room, const Area* area = nullptr);

// Uma fila curta para os mundos Jolt que preparam terreno. A malha é local ao bloco; o BodyID continua de cada mundo.
class TerrainCooker {
public:
    struct Geometry;
    struct Work;
    using Input = std::shared_ptr<const Geometry>;
    using Ticket = std::shared_ptr<Work>;
    struct Prepared {
        JPH::ShapeRefC shape;
        glm::dvec3 anchor;
        std::exception_ptr error;
        std::chrono::steady_clock::time_point finished;
        double prepareMs;
    };

    static TerrainCooker& shared();
    // Captura disposição e vias só quando a identidade/revisão muda. O worker nunca acessa a grade viva.
    Input geometry(const std::shared_ptr<const HeightGrid>& grid);
    // A fila não retém pedidos abandonados: mantenha o ticket enquanto o mesmo bloco for útil.
    Ticket request(const Input& source, uint64_t cell, bool* shared = nullptr);
    std::optional<Prepared> poll(const Ticket& ticket) const;
    double latencySeconds() const;
private:
    TerrainCooker();
    ~TerrainCooker();
    struct State;
    std::unique_ptr<State> state_;
};

// Colisores fixos da casa, em ordem estável. Com view, portas e móveis saem na pose exibida. Com area, só entram
// os que tocam a área; os de fora nem contam no limite.
std::vector<FixedBox> fixedBoxes(const Room& room, const View* view = nullptr, const Area* area = nullptr);

} // namespace venn::solids
