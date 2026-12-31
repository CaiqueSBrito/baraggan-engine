#include "solids.hpp"
#include "../world/room.hpp"
#include "../world/navigation.hpp"

#include <Jolt/Jolt.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/Memory.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/RegisterTypes.h>
#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <chrono>
#include <condition_variable>
#include <limits>
#include <mutex>
#include <thread>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>

namespace venn::solids {
namespace {
using glm::vec2;
using glm::vec3;

JPH::Vec3 toJolt(vec3 v) { return {v.x,v.y,v.z}; }

struct Rect { vec2 low, high; };

bool valid(Rect r) { return r.low.x < r.high.x && r.low.y < r.high.y; }

// Particiona apenas o retângulo original; as quatro faixas não se sobrepõem.
void subtract(Rect area, Rect hole, std::vector<Rect>& result) {
    const Rect overlap{glm::max(area.low,hole.low),glm::min(area.high,hole.high)};
    if (!valid(overlap)) {
        result.push_back(area);
        return;
    }
    for (Rect piece : {Rect{area.low,{overlap.low.x,area.high.y}},
                       Rect{{overlap.high.x,area.low.y},area.high},
                       Rect{{overlap.low.x,area.low.y},{overlap.high.x,overlap.low.y}},
                       Rect{{overlap.low.x,overlap.high.y},{overlap.high.x,area.high.y}}})
        if (valid(piece)) result.push_back(piece);
}

Rect footprint(const StairFlight& flight) {
    return {{flight.rect.x,flight.rect.z},{flight.rect.y,flight.rect.w}};
}

// Raio horizontal de volta do centro cobre qualquer yaw, então o teste não descarta colisor que toque a área.
bool touches(const FixedBox& box, const Area& area) {
    const vec2 p{box.center.x,box.center.z};
    const vec2 outside = glm::max(vec2{area.low.x,area.low.z} - p, 0.f) + glm::max(p - vec2{area.high.x,area.high.z}, 0.f);
    const float reach = glm::length(vec2{box.half.x,box.half.z});
    return glm::dot(outside,outside) <= reach*reach && box.center.y - box.half.y <= area.high.y &&
           box.center.y + box.half.y >= area.low.y;
}

} // namespace

JoltRuntime::JoltRuntime() {
    JPH::RegisterDefaultAllocator();
    JPH::Factory::sInstance = new JPH::Factory;
    JPH::RegisterTypes();
}

JoltRuntime::~JoltRuntime() {
    JPH::UnregisterTypes();
    delete JPH::Factory::sInstance;
    JPH::Factory::sInstance = nullptr;
}

std::shared_ptr<const JoltRuntime> joltRuntime() {
    static const auto runtime = std::make_shared<const JoltRuntime>();
    return runtime;
}

JPH::ShapeRefC boxShape(vec3 half) {
    // Recortes e detalhes finos podem ser menores que o raio padrão do Jolt.
    const float radius = std::min(.025f,.15f * std::min({half.x,half.y,half.z}));
    return new JPH::BoxShape(toJolt(half),radius);
}

FixedBox fixedBox(const Body& b) {
    return {{b.center.x,(b.bottom+b.top)*.5f,b.center.y},
            {b.half.x,(b.top-b.bottom)*.5f,b.half.y},-std::atan2(b.axis.y,b.axis.x)};
}

namespace {
// Malha de um bloco de células [x0,x1)x[z0,z1) da grade. Os vértices ficam nas bordas do bloco e blocos vizinhos
// compartilham só a linha de borda, sem sobrepor células.
JPH::ShapeRefC terrainBlock(const HeightGrid& grid, const OriginFrame& frame, uint32_t x0, uint32_t x1, uint32_t z0, uint32_t z1, bool fromFile) {
    const uint32_t width = x1 - x0 + 1;
    JPH::VertexList vertices;
    vertices.reserve(size_t(width) * (z1 - z0 + 1));
    // Largura de bloco é no máximo 129 vértices; a linha lida do disco fica nesta pilha, sem cópia da grade.
    std::array<float, 129> row{};
    for (uint32_t j = z0; j <= z1; ++j) {
        if (fromFile) grid.readHeightRow(x0, j, std::span<float>(row.data(), width));
        for (uint32_t i = x0; i <= x1; ++i) {
            const auto v = fromFile ? grid.supportVertex(i, j, row[i - x0]) : grid.supportVertex(i, j);
            const auto local = frame.toLocal(GlobalPoint{v}).value;
            vertices.emplace_back(local.x,local.y,local.z);
        }
    }
    JPH::IndexedTriangleList triangles;
    triangles.reserve(size_t(x1 - x0) * (z1 - z0) * 2);
    for (uint32_t j = z0; j < z1; ++j)
        for (uint32_t i = x0; i < x1; ++i) {
            const uint32_t a = (j - z0) * width + (i - x0);
            const uint32_t b = a + 1, c = a + width, d = c + 1;
            triangles.push_back(JPH::IndexedTriangle(a,c,b));
            triangles.push_back(JPH::IndexedTriangle(d,b,c));
        }
    JPH::MeshShapeSettings settings(std::move(vertices), std::move(triangles));
    JPH::Shape::ShapeResult result = settings.Create();
    if (result.HasError())
        throw std::runtime_error(std::string("Falha ao criar malha do terreno: ") + result.GetError().c_str());
    return result.Get();
}
} // namespace

void terrainCells(const HeightGrid& grid, const OriginFrame& frame, const Area& area, std::vector<uint64_t>& cells) {
    constexpr uint32_t block = 128;
    auto interval = [&](double low, double high, double origin, uint32_t count) {
        const double size = double(block)*grid.spacing;
        const double start = (low-origin)/size, end = (high-origin)/size;
        const double last = double((uint64_t(count)+block-1)/block)-1;
        if (last < 0 || end < 0 || start > last+1) return std::pair<int64_t,int64_t>{0,-1};
        const double first = std::floor(start);
        return std::pair<int64_t,int64_t>{
            int64_t(std::max(0.0, first-(start == first ? 1.0 : 0.0))),
            int64_t(std::min(last,std::floor(end)))};
    };
    const auto low = frame.toGlobal(LocalPoint{area.low}).value;
    const auto high = frame.toGlobal(LocalPoint{area.high}).value;
    const auto [xmin,xmax] = interval(low.x,high.x,grid.origin.x,grid.nx);
    const auto [zmin,zmax] = interval(low.z,high.z,grid.origin.y,grid.nz);
    for (int64_t z = zmin; z <= zmax; ++z)
        for (int64_t x = xmin; x <= xmax; ++x) {
            const uint32_t x0 = uint32_t(x)*block, z0 = uint32_t(z)*block;
            const uint32_t x1 = std::min(uint64_t(x0)+block,uint64_t(grid.nx));
            const uint32_t z1 = std::min(uint64_t(z0)+block,uint64_t(grid.nz));
            const double lowX = grid.origin.x+double(x0)*grid.spacing, highX = grid.origin.x+double(x1)*grid.spacing;
            const double lowZ = grid.origin.y+double(z0)*grid.spacing, highZ = grid.origin.y+double(z1)*grid.spacing;
            if (lowX <= high.x && highX >= low.x && lowZ <= high.z && highZ >= low.z)
                cells.push_back((uint64_t(z)<<32)|uint32_t(x));
        }
}

JPH::ShapeRefC terrainShape(const HeightGrid& grid, const OriginFrame& frame, uint64_t cell, bool fromFile) {
    constexpr uint32_t block = 128;
    const uint32_t x0 = uint32_t(cell)*block, z0 = uint32_t(cell >> 32)*block;
    const uint32_t x1 = std::min(uint64_t(x0)+block,uint64_t(grid.nx));
    const uint32_t z1 = std::min(uint64_t(z0)+block,uint64_t(grid.nz));
    return terrainBlock(grid,frame,x0,x1,z0,z1,fromFile);
}

struct TerrainCooker::Geometry {
    std::weak_ptr<const HeightGrid> owner;
    uint64_t revision;
    // Só dimensão, vias e descritor compartilhado. A altura continua no arquivo; a paleta não participa da malha.
    HeightGrid source;
};

struct TerrainCooker::Work {
    Input input;
    uint64_t cell;
    std::chrono::steady_clock::time_point submitted;
    std::optional<Prepared> ready;
};

struct TerrainCooker::State {
    // Mantém Jolt vivo até o worker terminar e os resultados serem destruídos.
    std::shared_ptr<const JoltRuntime> runtime = joltRuntime();
    mutable std::mutex mutex;
    std::condition_variable_any wake;
    std::vector<std::weak_ptr<const Geometry>> sources;
    std::vector<std::weak_ptr<Work>> jobs;
    std::vector<std::weak_ptr<Work>> queue;
    double latency = 0.;
    std::jthread worker;

    void run(std::stop_token stop) {
        while (!stop.stop_requested()) {
            std::unique_lock lock(mutex);
            if (!wake.wait(lock,stop,[&] { return !queue.empty(); }) || stop.stop_requested()) return;
            auto work = queue.front().lock();
            queue.erase(queue.begin());
            if (!work) continue;
            lock.unlock();

            const HeightGrid& grid = work->input->source;
            constexpr uint32_t block = 128;
            const glm::dvec3 point{grid.origin.x + double(uint32_t(work->cell))*block*grid.spacing, 0.,
                                   grid.origin.y + double(uint32_t(work->cell >> 32))*block*grid.spacing};
            Prepared result{{},point,{},{},0.};
            try {
                const auto origin = OriginFrame{}.candidate(GlobalPoint{point},std::numeric_limits<double>::min());
                result.anchor = origin.global();
                result.shape = terrainShape(grid,origin,work->cell,true);
            } catch (...) {
                result.error = std::current_exception();
            }
            result.finished = std::chrono::steady_clock::now();
            const double elapsed = std::chrono::duration<double>(result.finished-work->submitted).count();
            result.prepareMs = elapsed*1000.;
            lock.lock();
            latency = std::max(elapsed,latency*.95);
            work->ready = std::move(result);
        }
    }
};

TerrainCooker::TerrainCooker() : state_(std::make_unique<State>()) {}
TerrainCooker::~TerrainCooker() = default;

TerrainCooker& TerrainCooker::shared() {
    static TerrainCooker instance;
    return instance;
}

TerrainCooker::Input TerrainCooker::geometry(const std::shared_ptr<const HeightGrid>& grid) {
    if (!grid || !grid->fileSource) return {};
    auto& s = *state_;
    const auto revision = grid->geometryRevision();
    std::lock_guard lock(s.mutex);
    std::erase_if(s.sources,[](const auto& weak) { return weak.expired(); });
    for (const auto& weak : s.sources)
        if (const auto input = weak.lock(); input && input->owner.lock() == grid && input->revision == revision) return input;
    Geometry next{grid,revision,HeightGrid{grid->origin,grid->spacing,grid->nx,grid->nz,{}, {}}};
    next.source.fileSource = grid->fileSource;
    next.source.roads = grid->roads;
    auto input = std::make_shared<const Geometry>(std::move(next));
    s.sources.emplace_back(input);
    return input;
}

TerrainCooker::Ticket TerrainCooker::request(const Input& source, uint64_t cell, bool* shared) {
    auto& s = *state_;
    std::lock_guard lock(s.mutex);
    std::erase_if(s.jobs,[](const auto& weak) { return weak.expired(); });
    for (const auto& weak : s.jobs)
        if (auto job = weak.lock(); job && job->input == source && job->cell == cell) {
            if (shared) *shared = true;
            return job;
        }
    std::erase_if(s.queue,[](const auto& weak) { return weak.expired(); });
    if (s.queue.size() == 12) return {};
    auto made = std::make_shared<Work>(Work{source,cell,std::chrono::steady_clock::now(),{}});
    s.jobs.emplace_back(made);
    s.queue.emplace_back(made);
    if (!s.worker.joinable()) s.worker = std::jthread([&s](std::stop_token stop) { s.run(stop); });
    s.wake.notify_one();
    return made;
}

std::optional<TerrainCooker::Prepared> TerrainCooker::poll(const Ticket& ticket) const {
    if (!ticket) return {};
    std::lock_guard lock(state_->mutex);
    return ticket->ready;
}

double TerrainCooker::latencySeconds() const {
    std::lock_guard lock(state_->mutex);
    return state_->latency;
}

std::vector<JPH::ShapeRefC> terrainShapes(const Room& room, const Area* area) {
    std::vector<JPH::ShapeRefC> shapes;
    const HeightGrid* grid = room.heightGrid.get();
    if (!grid) return shapes;
    std::vector<uint64_t> cells;
    if (area) terrainCells(*grid,room.frame,*area,cells);
    else {
        for (uint64_t z = 0; z*128 < grid->nz; ++z)
            for (uint64_t x = 0; x*128 < grid->nx; ++x)
                cells.push_back((z<<32)|x);
    }
    if (cells.size() > maxFixed) throw std::length_error("Limite de colisores fixos do Jolt excedido");
    shapes.reserve(cells.size());
    for (uint64_t cell : cells) shapes.push_back(terrainShape(*grid,room.frame,cell));
    return shapes;
}

Area openLot(const Room& room) {
    glm::vec2 low{-64.f}, high{64.f};
    for (const auto& zone : room.zones) {
        low = glm::min(low,zone.low-glm::vec2(32.f));
        high = glm::max(high,zone.high+glm::vec2(32.f));
    }
    return {{low.x,-1.f,low.y},{high.x,0.f,high.y}};
}

std::vector<FixedBox> fixedBoxes(const Room& room, const View* view, const Area* area) {
    if (!room.removed.empty() && room.removed.size() != room.bodies.size())
        throw std::invalid_argument("Máscara de colisores da casa incompatível");
    std::vector<FixedBox> result;
    result.reserve(room.bodies.size()+room.slabs.size()+room.flights.size()*36+1);
    auto add = [&](FixedBox box) {
        if (std::min({box.half.x,box.half.y,box.half.z}) <= 0.f) return;
        if (area && !touches(box,*area)) return;
        if (result.size() == maxFixed) throw std::length_error("Limite de colisores fixos do Jolt excedido");
        result.push_back(box);
    };
    auto prism = [&](Rect r, float bottom, float top) {
        const vec2 center = (r.low+r.high)*.5f, half = (r.high-r.low)*.5f;
        add({{center.x,(bottom+top)*.5f,center.y},{half.x,(top-bottom)*.5f,half.y},0.f});
    };
    // Blocks de parede/móveis e lajes vêm de listas diferentes no VG10.
    for (size_t i = 0; i < room.bodies.size(); ++i) {
        if (i == size_t(room.floorLayer()) || (!room.removed.empty() && room.removed[i])) continue;
        FixedBox box = fixedBox(view ? posed(room,*view,int(i)) : room.bodies[i]);
        box.body = int(i);
        add(box);
    }

    std::vector<Rect> pieces, next;
    if (!room.heightGrid) {
        // O solo exterior acompanha Exploration: nível zero fora do térreo e -12 cm sob ele.
        // Ele não usa Zone.floor para reconstruir nenhuma laje NAV1 removida.
        const Area open = openLot(room);
        const Rect lot{{open.low.x,open.low.z},{open.high.x,open.high.z}};
        prism(lot,-1.f,-.12f);
        pieces.assign(1,lot);
        for (const auto& zone : room.zones) {
            if (zone.floor != 0.f) continue;
            next.clear();
            for (Rect piece : pieces) subtract(piece,{zone.low,zone.high},next);
            pieces.swap(next);
        }
        for (Rect piece : pieces) prism(piece,-.12f,0.f);
    }

    if (room.hasNavigation) {
        for (const auto& slab : room.slabs) prism({slab.low,slab.high},slab.bottom,slab.top);
    } else {
        // Só no formato legado faltam as lajes. Não fechar o vão do patamar superior.
        for (const auto& zone : room.zones) {
            pieces.assign(1,{zone.low,zone.high});
            for (const auto& flight : room.flights) {
                if (zone.floor != flight.floor+3.f) continue;
                next.clear();
                for (Rect piece : pieces) subtract(piece,footprint(flight),next);
                pieces.swap(next);
            }
            for (Rect piece : pieces) prism(piece,zone.floor-(zone.floor == 0.f ? .12f : .06f),zone.floor);
        }
    }
    for (const auto& flight : room.flights) {
        const auto [left,right,first,last] = std::array{flight.rect.x,flight.rect.y,flight.rect.z,flight.rect.w};
        // Mesmos 18 espelhos e balanço de 18 mm da planta; não preencher o vão com uma rampa.
        constexpr int steps = StairFlight::steps;
        for (int i = 0; i < steps; ++i) {
            const float a = first+(last-first)*float(i)/steps;
            const float b = first+(last-first)*float(i+1)/steps;
            const float top = flight.floor+3.f*float(i+1)/steps;
            prism({{left,a},{right,b}},flight.floor,top-.04f);
            prism({{left,a-.018f},{right,b}},top-.04f,top);
        }
    }
    return result;
}

} // namespace venn::solids
