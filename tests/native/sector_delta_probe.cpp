#include "../../src/world/height_grid.hpp"
#include "../../src/world/sectors.hpp"
#include <cassert>
#include <chrono>
#include <cstring>
#include <fstream>
#include <iterator>
#include <mutex>
#include <set>
#include <thread>

using namespace venn;

static std::span<const std::byte> raw(const std::vector<float>& values) { return std::as_bytes(std::span(values)); }

static std::vector<std::byte> bytes(const std::filesystem::path& path) {
    std::ifstream in(path,std::ios::binary);
    const std::vector<char> raw{std::istreambuf_iterator<char>(in),{}};
    std::vector<std::byte> out(raw.size());
    std::memcpy(out.data(),raw.data(),raw.size());
    return out;
}

// Os blocos pelo conteúdo: setor, nível e a marca no X do primeiro vértice.
static std::set<std::tuple<SectorKey,uint32_t,float>> content(Sectors& s) {
    std::set<std::tuple<SectorKey,uint32_t,float>> out;
    for (size_t i = 0; i < s.chunks.size(); ++i) {
        const auto& c = s.chunks[i];
        float x = 0;
        if (s.states[i].source) std::memcpy(&x,s.states[i].source.get(),sizeof(x));
        else {
            s.direct.seekg(std::streamoff(c.offset));
            s.direct.read(reinterpret_cast<char*>(&x),sizeof(x));
            assert(s.direct);
        }
        out.emplace(s.keys[c.sector],c.kind,x);
    }
    return out;
}

static int find(const Sectors& s, SectorKey key, uint32_t kind) {
    for (size_t i = 0; i < s.chunks.size(); ++i)
        if (s.keys[s.chunks[i].sector] == key && s.chunks[i].kind == kind) return int(i);
    return -1;
}

static void sectors(const std::filesystem::path& folder) {
    const SectorKey kept{0,0,1}, edited{-1,0,1}, added{2,3,1};
    const auto delta = bytes(folder/"delta.sectors"), undo = bytes(folder/"undo.sectors");
    Sectors s;
    s.open(folder/"base.sectors",7);
    const auto original = content(s);
    s.capacity = 1000;
    const VmaVirtualBlockCreateInfo info{.size = s.capacity};
    check(vmaCreateVirtualBlock(&info,&s.block));
    for (uint32_t i = 0; i < s.chunks.size(); ++i) {
        assert(s.allocate(i));
        s.states[i].place = Sectors::Place::Resident;
    }
    const uint64_t address = s.states[find(s,kept,0)].base;

    bool refused = false;
    try { s.apply(std::span(delta).first(delta.size()-4),{}); } catch (const std::exception&) { refused = true; }
    assert(refused && content(s) == original && s.changed.empty());

    // Uma leitura pendente de quem sai não pode ser copiada; a de quem fica acompanha o número novo.
    s.pieces[0].chunk = uint32_t(find(s,edited,0));
    s.pieces[1].chunk = uint32_t(find(s,kept,0));
    s.pieces[0].status = s.pieces[1].status = Sectors::Piece::Status::Ready;
    s.loading = find(s,edited,0);
    const auto remap = s.apply(delta,{});
    assert(remap.size() == 2 && s.loading == -1);
    assert(s.pieces[0].chunk == Sectors::dead && s.pieces[1].chunk == uint32_t(find(s,kept,0)));
    assert(s.chunks.size() == 3 && find(s,added,0) >= 0);
    assert(s.states[find(s,kept,0)].base == address && s.resident(find(s,kept,0)));
    assert(!s.resident(find(s,edited,0)) && s.occupied == s.chunks[find(s,kept,0)].units());
    assert(content(s).contains({edited,0,5.f}) && !content(s).contains({edited,0,2.f}));
    assert(!s.changed.empty() && s.bounds.center.x+s.bounds.half.x > 5.f);
    for (auto& piece : s.pieces) piece.status = Sectors::Piece::Status::Free;

    // Descartar não perde o que foi trocado.
    const int now = find(s,edited,0);
    assert(s.allocate(now));
    s.states[now].place = Sectors::Place::Resident;
    s.release(now);
    assert(s.states[now].source && content(s).contains({edited,0,5.f}));

    // Desfazer: a família antiga volta e a acrescentada sai.
    const std::array removed{added};
    s.apply(undo,removed);
    assert(content(s) == original);
    s.apply({},std::array{kept,edited});
    assert(!s.active() && !s.occupied);

    Sectors empty;
    empty.open(folder/"missing.sectors",7);
    assert(!empty.active());
    empty.apply(delta,{});
    assert(empty.active() && empty.chunks.size() == 2);
}

// Terreno e casa na mesma reserva: folha, fratura, descarte e troca da família.
static void houses(const std::filesystem::path& folder) {
    const SectorKey ground{0,0,1}, home{0,0,houseDomain};
    Sectors s;
    s.open(folder/"houses.sectors",7);
    s.capacity = 1000;
    const VmaVirtualBlockCreateInfo info{.size = s.capacity};
    check(vmaCreateVirtualBlock(&info,&s.block));
    for (uint32_t i = 0; i < s.chunks.size(); ++i) {
        assert(s.allocate(i));
        s.states[i].place = Sectors::Place::Resident;
    }
    const int dwelling = find(s,home,0), terrain = find(s,ground,0);
    assert(s.states[dwelling].moving && s.states[dwelling].wind && !s.states[terrain].moving);
    const uint32_t first = s.states[dwelling].batch;
    int curtains = 0;
    s.eachWind([&](const Bounds&) { ++curtains; });
    assert(curtains == 1);

    std::array<glm::vec4,128> poses;
    poses.fill({1,0,0,0});
    const float rest = s.place(first+1).center.x;
    poses[0] = {1,0,5,0};
    s.pose(poses);
    assert(s.place(first+1).center.x == rest+5 && s.place(first).center.x != rest+5 && s.changed.size() == 2);
    s.changed.clear();
    s.pose(poses);
    assert(s.changed.empty());

    const auto index = [&](int chunk, uint32_t at) {
        std::vector<std::byte> data(s.chunks[chunk].bytes());
        s.read(uint32_t(chunk),data.data());
        uint32_t out;
        std::memcpy(&out,data.data()+s.chunks[chunk].vertices*sizeof(Vertex)+at*sizeof(uint32_t),sizeof(out));
        return out;
    };
    const uint64_t offset = s.chunks[dwelling].offset;
    const std::array wall{SectorLot{home,0}};
    const auto remap = s.conceal(wall);
    assert(remap[dwelling] == -1 && remap[terrain] == terrain && !s.resident(dwelling) && s.resident(terrain));
    assert(s.batches[first].removed() && !s.batches[first+1].removed());
    assert(index(dwelling,1) == 0 && index(dwelling,4) == 4 && s.conceal(wall).empty());

    // Descartar e voltar não devolve a parede partida.
    assert(s.allocate(dwelling));
    s.states[dwelling].place = Sectors::Place::Resident;
    s.release(dwelling);
    assert(index(dwelling,1) == 0);

    s.conceal({});
    assert(!s.batches[first].removed() && s.chunks[dwelling].offset == offset && !s.states[dwelling].source &&
           index(dwelling,1) == 1);

    // A família trocada chega já sem o lote; o terreno não muda de lugar.
    s.conceal(wall);
    const uint64_t address = s.states[terrain].base;
    s.apply(bytes(folder/"house.sectors"),{});
    const int now = find(s,home,0);
    assert(s.batches[s.states[now].batch].removed() && index(now,1) == 0 && index(now,4) == 4);
    assert(s.states[find(s,ground,0)].base == address);
    s.conceal({});
    assert(index(now,1) == 1 && s.states[now].source);
    s.apply({},std::array{home});
    assert(find(s,home,0) < 0 && s.occupied == s.chunks[find(s,ground,0)].units());
}

static void corridor(const std::filesystem::path& folder) {
    constexpr uint32_t nx = 20 * 128, nz = 16 * 128;
    const glm::dvec2 origin{1200000., -8000000.};
    constexpr double spacing = .5;
    const auto path = folder/"corridor.bin";
    {
        std::ofstream out(path,std::ios::binary);
        const std::vector<float> row(nx+1,2.f);
        for (uint32_t j = 0; j <= nz; ++j)
            out.write(reinterpret_cast<const char*>(row.data()),std::streamsize(row.size()*sizeof(float)));
        assert(out);
    }
    const auto point = [&](int i, int j) {
        return origin + glm::dvec2((double(i)*128.+64.)*spacing,(double(j)*128.+64.)*spacing);
    };
    const auto wait = [](HeightGrid::FileSource& source) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (source.stats().busy && std::chrono::steady_clock::now() < deadline) {
            assert(source.stats().blockingMisses == 0);
            std::this_thread::yield();
        }
        const auto stats = source.stats();
        assert(!stats.busy && stats.blockingMisses == 0);
    };
    for (int route = 0; route < 2; ++route) {
        HeightGrid grid{origin,spacing,nx,nz,{},"terra"};
        grid.fileSource = std::make_shared<HeightGrid::FileSource>();
        auto& source = *grid.fileSource;
        source.file.open(path,std::ios::binary);
        assert(source.file);
        const std::array outside{point(-4,7),point(-2,7)};
        grid.prefetchCorridor(outside,4.);
        assert(source.stats().loads == 0 && !source.stats().busy);
        if (route == 0) {
            const std::array curve{point(8,7),point(13,7),point(13,10)};
            {
                std::lock_guard guard(source.io);
                grid.prefetch(point(18,13));
                grid.prefetchCorridor(curve,4.);
            }
            wait(source);
            {
                std::lock_guard guard(source.lock);
                assert(!source.pages.empty() && source.pages.front().key == HeightGrid::FileSource::keyOf(8,7));
            }
            assert(grid.availability(point(11,7)) == HeightGrid::Availability::Ready);
            assert(grid.availability(point(13,9)) == HeightGrid::Availability::Ready);
            assert(grid.availability(point(8,11)) == HeightGrid::Availability::Failed);
            assert(grid.availability(point(5,7)) == HeightGrid::Availability::Failed);
            assert(grid.availability(point(18,13)) == HeightGrid::Availability::Ready);
        } else {
            const std::array reverse{point(5,7),point(2,7),point(-2,7)};
            grid.prefetchCorridor(reverse,4.);
            wait(source);
            assert(grid.availability(point(4,7)) == HeightGrid::Availability::Ready);
            assert(grid.availability(point(0,7)) == HeightGrid::Availability::Ready);
            assert(grid.availability(point(7,7)) == HeightGrid::Availability::Failed);
            assert(grid.sample(point(0,7))->height == 2.f);
        }
        assert(source.stats().blockingMisses == 0 && source.stats().preloads > 0);
        assert(grid.prefetchLatencySeconds() > 0.);
    }

    // Uma leitura recusada só é retomada quando o mesmo corredor volta a ser pedido.
    HeightGrid grid{origin,spacing,nx,nz,{},"terra"};
    grid.fileSource = std::make_shared<HeightGrid::FileSource>();
    auto& source = *grid.fileSource;
    const std::array route{point(8,7),point(9,7)};
    grid.prefetchCorridor(route,4.);
    wait(source);
    assert(grid.availability(point(8,7)) == HeightGrid::Availability::Failed);
    assert(source.stats().loads == 0);
    source.file.open(path,std::ios::binary);
    assert(source.file);
    grid.prefetchCorridor(route,4.);
    wait(source);
    assert(grid.availability(point(8,7)) == HeightGrid::Availability::Ready);
    assert(source.stats().preloads > 0 && source.stats().blockingMisses == 0);
}

static void heights(const std::filesystem::path& folder) {
    corridor(folder);
    const std::vector<float> flat(16,0.f), hill{2,2,2,2};
    const std::vector<float> back(4,0.f);
    const auto path = folder/"heights.bin";
    std::ofstream(path,std::ios::binary).write(reinterpret_cast<const char*>(flat.data()),std::streamsize(flat.size()*4));
    for (const bool paged : {false,true}) {
        HeightGrid grid{{0,0},1.,3,3,paged ? std::vector<float>{} : flat,"terra"};
        if (paged) {
            grid.fileSource = std::make_shared<HeightGrid::FileSource>();
            grid.fileSource->file.open(path,std::ios::binary);
            assert(grid.sample({1.5,1.5})->height == 0.f); // Página já no cache antes da mudança.
        }
        grid.patch({1,1,2,2,raw(hill),{}});
        assert(grid.sample({1.5,1.5})->height == 2.f && grid.sample({0.,0.})->height == 0.f);
        std::array<float,4> row{};
        grid.readHeightRow(0,2,row);
        assert((row == std::array<float,4>{0,2,2,0}));
        bool refused = false;
        try { grid.patch({3,3,2,2,raw(hill),{}}); } catch (const std::invalid_argument&) { refused = true; }
        assert(refused);
        grid.patch({1,1,2,2,raw(back),{}});
        assert(grid.sample({1.5,1.5})->height == 0.f);
    }
    HeightGrid painted{{0,0},1.,1,1,{0,0,0,0},"terra",{{"a","a",1,1},{"b","b",1,1}},std::vector<HeightGrid::Paint>(4)};
    const std::vector<HeightGrid::Paint> other(4,HeightGrid::Paint{{1},{255}});
    painted.patch({0,0,2,2,{},std::as_bytes(std::span(other))});
    assert(painted.sample({.5,.5})->material == "b");
}

static void sculpt(const std::filesystem::path& folder) {
    Sectors s;
    s.open(folder/"base.sectors",7);
    const int target = find(s,{0,0,1},0);
    const auto box = s.bounds;
    const auto offset = s.chunks[target].offset;
    HeightGrid grid{{0,0},1.,3,3,std::vector<float>(16,0.f),"terra"};
    const std::vector<float> hill(4,2.f), flat(4,0.f);
    const auto height = [&] { // Primeiro vértice: (1,0) na grade.
        Vertex v;
        std::memcpy(&v,s.states[target].source.get(),sizeof(v));
        return v.position.y;
    };
    const HeightRect up{1,0,2,2,raw(hill),{}}, down{1,0,2,2,raw(flat),{}};
    grid.patch(up);
    const auto remap = s.sculpt(grid,up,flat);
    assert(remap[target] == -1 && height() == 2.f);
    assert(s.chunks[target].center.y+s.chunks[target].half.y >= 2.f && !s.changed.empty());
    grid.patch(down);
    s.sculpt(grid,down,hill);
    assert(height() == 0.f);
    const auto restored = s.revertSculpt();
    assert(restored[target] == -1 && s.chunks[target].offset == offset && !s.states[target].source);
    assert(s.bounds.center == box.center && s.bounds.half == box.half && s.revertSculpt().empty());
}

int main(int, char** argv) {
    sectors(argv[1]);
    sculpt(argv[1]);
    houses(argv[1]);
    heights(argv[1]);
}
