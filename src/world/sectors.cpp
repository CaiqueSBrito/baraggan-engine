#include "sectors.hpp"
#include <algorithm>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <nlohmann/json.hpp>
#include <map>
#include <new>
#include <numeric>
#include <set>
#include <tuple>
#include <ranges>

namespace venn {
namespace {
constexpr float fadeSeconds = .4f;
constexpr float swapSlack = 2.f;    // m de folga entre trocar para o detalhe e voltar
constexpr float prefetch = 14.f;    // m antes da troca em que o bloco já é pedido
constexpr uint32_t opaque = 8;
constexpr size_t wallLimit = 64;

// A classificação lê a memória recém-escrita, antes do envio; pedir memória com cache de CPU.
constexpr auto stagingAccess = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT;

[[noreturn]] void refuse(const char* why) {
    throw std::runtime_error(std::string("Exterior do bairro ")+why+
        ". Refaça o preparo: ./engine/run works occurrence prepare <id>");
}
glm::vec3 prediction(glm::vec3 movement, float dt, bool cut) {
    return !cut && dt > 0 ? movement / std::max(dt,glm::length(movement)/32.f) : glm::vec3{};
}

float projected(const Occluder& wall) {
    const auto size = wall.high-wall.low;
    return size.x*size.y;
}
}

Sectors::~Sectors() {
    if (reader.joinable()) {
        reader.request_stop();
        wake.release();
        reader.join();
    }
    if (simplifier.joinable()) {
        simplifier.request_stop();
        // Quem está trabalhando troca Working por Done e vê a parada na volta.
        int idle = slimming.Idle;
        if (!slimming.phase.compare_exchange_strong(idle,slimming.Closing)) {
            slimming.phase.wait(slimming.Working);
            slimming.phase = slimming.Closing;
        }
        slimming.phase.notify_all();
        simplifier.join();
    }
    states.clear();
    if (slimBlock) vmaDestroyVirtualBlock(slimBlock);
    if (block) {
        vmaClearVirtualBlock(block);
        vmaDestroyVirtualBlock(block);
    }
}

template<class Read>
Sectors::Table Sectors::parse(Read&& read, uint64_t size, uint64_t package) {
    struct {
        char magic[4];
        uint32_t chunks, batches, vertex, families;
        uint32_t package[2]; // u64 sem alinhamento extra.
    } head{};
    static_assert(sizeof(head) == 28);
    if (!read(&head,sizeof(head)) || head.vertex != sizeof(Vertex)) refuse("em formato desconhecido");
    const std::string_view magic(head.magic,4);
    const bool modern = magic == "SEC2";
    if ((!modern && magic != "SEC1") || (modern ? (!head.families || head.families > head.chunks) : head.families != 0))
        refuse("em formato desconhecido");
    if ((uint64_t(head.package[1]) << 32 | head.package[0]) != package) refuse("de outro preparo do pacote");
    struct Record { int32_t x,z; uint32_t domain,reserved; };
    static_assert(sizeof(Record) == 16);
    const uint64_t tables = sizeof(head)+uint64_t(head.families)*sizeof(Record)+uint64_t(head.chunks)*sizeof(Chunk)+uint64_t(head.batches)*sizeof(Batch);
    if (tables > size) refuse("truncado");
    Table out;
    std::set<SectorKey> unique;
    for (uint32_t i = 0; i < head.families; ++i) {
        Record one{};
        if (!read(&one,sizeof(one))) refuse("truncado");
        const SectorKey key{one.x,one.z,one.domain};
        if (one.domain > houseDomain || one.reserved || !unique.insert(key).second) refuse("com família inválida ou repetida");
        out.keys.push_back(key);
    }
    out.chunks.resize(head.chunks);
    out.states.resize(head.chunks);
    out.batches.resize(head.batches);
    if (!read(out.chunks.data(),out.chunks.size()*sizeof(Chunk)) ||
        !read(out.batches.data(),out.batches.size()*sizeof(Batch))) refuse("truncado");
    uint32_t next = 0;
    for (uint32_t i = 0; i < head.chunks; ++i) {
        const auto& c = out.chunks[i];
        auto& s = out.states[i];
        if ((modern && c.sector >= out.keys.size()) || c.kind >= KindCount || !c.vertices || !c.indices || c.indices%3 ||
            c.offset < tables || c.offset > size || c.bytes() > size-c.offset) refuse("com bloco inválido");
        s.batch = next;
        for (uint32_t end = 0; end != c.indices; ++next) {
            if (next == out.batches.size() || out.batches[next].end <= end || out.batches[next].end > c.indices ||
                out.batches[next].end%3) refuse("com lote inválido");
            end = out.batches[next].end;
        }
        s.count = next-s.batch;
        for (uint32_t b = s.batch; b < next; ++b)
            if (const auto slot = out.batches[b].motion;
                slot && (!modern || (slot > windSlot && !out.batches[b].rigged()) || out.keys[c.sector].domain != houseDomain))
                refuse("com movimento inválido");
    }
    // SEC2 anterior começa a geometria logo após os lotes, sem RDG1.
    if (modern && !out.chunks.empty() && out.chunks.front().offset > tables) {
        struct Directory { char magic[4]; uint32_t count; } header{};
        const uint64_t first = out.chunks.front().offset;
        if (!read(&header,sizeof(header)) ||
            std::string_view(header.magic,4) != "RDG1" || header.count > 28ull*out.chunks.size() ||
            tables+sizeof(header)+uint64_t(header.count)*sizeof(Ridge) != first ||
            std::ranges::any_of(out.chunks,[&](const auto& c){ return c.offset < first; }))
            refuse("com diretório de cristas inválido");
        out.ridges.resize(header.count);
        if (!read(out.ridges.data(),out.ridges.size()*sizeof(Ridge)) ||
            !std::ranges::is_sorted(out.ridges,{},&Ridge::chunk)) refuse("com cristas truncadas ou fora de ordem");
        uint32_t index = 0;
        for (const auto& r : out.ridges) {
            if (r.chunk >= out.chunks.size() || (r.axis != 0 && r.axis != 2)) refuse("com eixo de crista inválido");
            const auto& c = out.chunks[r.chunk];
            auto& s = out.states[r.chunk];
            if (!s.ridgeCount++) s.firstRidge = index;
            ++index;
            const auto tolerance = glm::abs(c.center)*.000001f+glm::vec3(.001f);
            const auto l = c.center-c.half-tolerance, h = c.center+c.half+tolerance;
            if (out.keys[c.sector].domain != 1 || s.count != 1 || (out.batches[s.batch].flags & 0xffffu) ||
                !(l[r.axis] <= r.front && r.front <= h[r.axis] && l[r.axis] <= r.back && r.back <= h[r.axis] &&
                  r.front != r.back && l[2-r.axis] <= r.left && r.left < r.right && r.right <= h[2-r.axis] &&
                  l.y <= r.ceiling && r.ceiling < r.floor && r.floor <= h.y)) refuse("com faixa de crista inválida");
        }
    }
    if (!modern) { // SEC1 guarda o setor empacotado no próprio bloco.
        std::map<uint32_t,uint32_t> packed;
        for (auto& c : out.chunks) {
            const auto [at,first] = packed.emplace(c.sector,uint32_t(out.keys.size()));
            if (first) out.keys.push_back({int16_t(c.sector & 0xffffu),int16_t(c.sector >> 16),0});
            c.sector = at->second;
        }
    }
    return out;
}

void Sectors::link(Table table) {
    std::vector<Family> next(table.keys.size());
    std::map<uint32_t,uint32_t> detail;
    glm::vec3 low(FLT_MAX), high(-FLT_MAX);
    for (uint32_t i = 0; i < table.chunks.size(); ++i) {
        const auto& c = table.chunks[i];
        auto& s = table.states[i];
        s.family = s.pair = -1;
        s.moving = s.wind = false;
        for (uint32_t b = s.batch; b < s.batch+s.count; ++b) {
            s.moving |= table.batches[b].motion && table.batches[b].motion < windSlot;
            s.wind |= table.batches[b].motion == windSlot;
        }
        low = glm::min(low,c.center-c.half);
        high = glm::max(high,c.center+c.half);
        if (table.keys[c.sector].domain != 0) {
            auto& f = next[c.sector];
            f.house = table.keys[c.sector].domain == houseDomain;
            f.ground = table.keys[c.sector].domain == groundDomain;
            const auto l = c.center-c.half, h = c.center+c.half;
            if (std::ranges::all_of(f.levels, [](int one) { return one < 0; })) f.box = c.box();
            else {
                const auto a = glm::min(l,f.box.center-f.box.half), b = glm::max(h,f.box.center+f.box.half);
                f.box = {(a+b)*.5f,(b-a)*.5f};
            }
            if (f.levels[c.kind] >= 0 || !std::isfinite(c.near) || !std::isfinite(c.far) || c.near < 0 || c.far < 0)
                refuse("com nível inválido ou repetido");
            f.levels[c.kind] = int(i);
            s.family = int(c.sector);
            continue;
        }
        if (c.kind > Far) refuse("com nível inválido");
        if (c.kind == Base) continue;
        if (const auto [other,first] = detail.emplace(c.sector,i); !first) {
            s.pair = int(other->second);
            table.states[other->second].pair = int(i);
        }
    }
    for (uint32_t i = 0; i < table.keys.size(); ++i) {
        if (table.keys[i].domain == 0) continue;
        const auto& f = next[i];
        float edge = 0.f;
        const bool base = f.levels[Base] >= 0;
        bool cut = false, found = false;
        for (uint32_t k = Base; k < KindCount; ++k) {
            if (k == Base && !base) continue;
            const int idx = f.levels[k];
            if (idx < 0) { cut = true; continue; }
            const auto& c = table.chunks[idx];
            if ((base && k != Base) || cut || (found && edge == 0.f) || c.near != edge || (c.far != 0.f && c.far <= edge))
                refuse("com cadeia de níveis inválida");
            edge = c.far;
            found = true;
        }
        if (!found || edge != 0.f) refuse("com cadeia de níveis incompleta");
    }
    bounds = table.chunks.empty() ? Bounds{glm::vec3(0),glm::vec3(0)} : Bounds{(low+high)*.5f,(high-low)*.5f};
    keys = std::move(table.keys);
    chunks = std::move(table.chunks);
    states = std::move(table.states);
    batches = std::move(table.batches);
    ridges = std::move(table.ridges);
    families = std::move(next);
}

void Sectors::open(const std::filesystem::path& path, uint64_t bytes) {
    direct.open(path,std::ios::binary | std::ios::ate);
    if (!direct) return;
    const uint64_t size = uint64_t(direct.tellg());
    direct.seekg(0);
    link(parse([&](void* out, size_t n) { return bool(direct.read(static_cast<char*>(out),std::streamsize(n))); },size,bytes));
    background.open(path,std::ios::binary);
    third.open(path,std::ios::binary);
    if (!background || !third) refuse("ausente");
}

std::vector<int32_t> Sectors::apply(std::span<const std::byte> delta, std::span<const SectorKey> removed) {
    Table fresh;
    if (!delta.empty()) {
        size_t at = 0;
        fresh = parse([&](void* out, size_t n) {
            if (n > delta.size()-at) return false;
            if (n) std::memcpy(out,delta.data()+at,n);
            at += n;
            return true;
        },delta.size(),0);
        for (size_t i = 0; i < fresh.chunks.size(); ++i) {
            auto& c = fresh.chunks[i];
            std::shared_ptr<std::byte[]> own(new std::byte[c.bytes()]);
            std::memcpy(own.get(),delta.data()+c.offset,c.bytes());
            fresh.states[i].source = std::move(own);
            c.offset = 0;
        }
    }
    std::set<SectorKey> gone(removed.begin(),removed.end());
    gone.insert(fresh.keys.begin(),fresh.keys.end());

    Table next;
    const auto add = [&](const Chunk& c, State s, const std::vector<Batch>& lots, const std::vector<Ridge>& crests) {
        const auto first = lots.begin()+s.batch;
        s.batch = uint32_t(next.batches.size());
        next.batches.insert(next.batches.end(),first,first+s.count);
        const uint32_t from = s.firstRidge;
        s.firstRidge = uint32_t(next.ridges.size());
        for (uint32_t i = 0; i < s.ridgeCount; ++i) {
            auto r = crests[from+i];
            r.chunk = uint32_t(next.chunks.size());
            next.ridges.push_back(r);
        }
        next.chunks.push_back(c);
        next.states.push_back(std::move(s));
    };
    std::vector<uint32_t> moved(keys.size(),dead);
    std::vector<int32_t> remap(chunks.size(),-1);
    for (size_t i = 0; i < chunks.size(); ++i) {
        auto c = chunks[i];
        if (gone.contains(keys[c.sector])) continue;
        auto& key = moved[c.sector];
        if (key == dead) {
            key = uint32_t(next.keys.size());
            next.keys.push_back(keys[c.sector]);
        }
        c.sector = key;
        remap[i] = int32_t(next.chunks.size());
        add(c,states[i],batches,ridges);
    }
    const size_t kept = next.chunks.size();
    const uint32_t base = uint32_t(next.keys.size());
    next.keys.insert(next.keys.end(),fresh.keys.begin(),fresh.keys.end());
    for (size_t i = 0; i < fresh.chunks.size(); ++i) {
        auto c = fresh.chunks[i];
        c.sector += base;
        add(c,std::move(fresh.states[i]),fresh.batches,fresh.ridges);
    }

    struct Left { VmaVirtualAllocation memory; uint64_t units; Bounds box; };
    std::vector<Left> left;
    for (size_t i = 0; i < chunks.size(); ++i)
        if (remap[i] < 0)
            left.push_back({states[i].place == Place::Absent ? VmaVirtualAllocation{} : states[i].memory,
                            chunks[i].units(),chunks[i].box()});
    link(std::move(next)); // Recusa antes de mexer em reserva, peças ou avisos.
    for (const auto& one : left) {
        // A cópia que reaproveitar a faixa espera os quadros em voo; ver receive.
        if (one.memory) {
            vmaVirtualFree(block,one.memory);
            occupied -= one.units;
        }
        changed.push_back(one.box);
    }
    for (size_t i = kept; i < chunks.size(); ++i) changed.push_back(chunks[i].box());
    for (auto& piece : pieces)
        if (piece.status.load(std::memory_order_acquire) != Piece::Status::Free && piece.chunk != dead)
            piece.chunk = remap[piece.chunk] < 0 ? dead : uint32_t(remap[piece.chunk]);
    if (loading >= 0) loading = remap[loading];
    order.clear();
    seen.clear();
    trimCursor = 0;
    // Só as famílias que entraram mudam aqui, e elas ainda não estão residentes: a numeração devolvida vale.
    if (!concealed.empty()) applyConcealed();
    return remap;
}

std::array<int,Sectors::KindCount> Sectors::residency(SectorKey key) const {
    std::array<int,KindCount> result;
    result.fill(-1);
    for (size_t i = 0; i < chunks.size(); ++i)
        if (keys[chunks[i].sector] == key) {
            switch (states[i].place) {
            case Place::Absent: result[chunks[i].kind] = 0; break;
            case Place::Loading: result[chunks[i].kind] = 1; break;
            case Place::Resident: result[chunks[i].kind] = 2; break;
            }
        }
    return result;
}

int Sectors::benchmark(const char* input) {
    using Json = nlohmann::json;
    using Clock = std::chrono::steady_clock;
    namespace fs = std::filesystem;
    const auto elapsed = [](Clock::time_point start) {
        return std::chrono::duration<double,std::milli>(Clock::now()-start).count();
    };
    const auto fail = [](const char* message) -> void { throw std::runtime_error(message); };
    std::ifstream source(fs::u8path(input),std::ios::binary);
    if (!source) fail("Não foi possível abrir a entrada do benchmark de setores");
    Json data = Json::parse(source);
    if (!data.is_object()) fail("Entrada do benchmark deve ser objeto");
    const auto path = [&](const Json& value) {
        if (!value.is_string() || value.get_ref<const std::string&>().empty() ||
            value.get_ref<const std::string&>().find('\0') != std::string::npos)
            fail("Caminho inválido no benchmark de setores");
        return fs::u8path(value.get_ref<const std::string&>());
    };
    const auto natural = [&](const Json& value) -> uint64_t {
        if (!value.is_number_integer() || (value.is_number_unsigned() ? false : value.get<int64_t>() < 0))
            fail("Inteiro não negativo inválido no benchmark de setores");
        return value.get<uint64_t>();
    };
    const auto number = [&](const Json& value, double low, double high) -> double {
        if (!value.is_number()) fail("Número inválido no benchmark de setores");
        const double n = value.get<double>();
        if (!std::isfinite(n) || n < low || n > high) fail("Número fora da faixa no benchmark de setores");
        return n;
    };
    const auto mode = data.at("mode").get<std::string>();
    if (mode != "streaming" && mode != "world") fail("Modo desconhecido no benchmark de setores");
    const fs::path base = path(data.at("base"));
    const uint64_t package = natural(data.at("package_bytes"));
    std::vector<SectorKey> removed;
    if (data.contains("removed")) {
        const auto& list = data.at("removed");
        if (!list.is_array()) fail("Famílias removidas inválidas");
        for (const auto& item : list) {
            if (!item.is_array() || item.size() != 3 || !item[0].is_number_integer() || !item[1].is_number_integer())
                fail("Família removida inválida");
            const auto coord = [&](const Json& v) -> int32_t {
                const double n = number(v,INT32_MIN,INT32_MAX);
                return static_cast<int32_t>(n);
            };
            const auto domain = natural(item[2]);
            if (domain > houseDomain) fail("Domínio removido inválido");
            removed.push_back({coord(item[0]),coord(item[1]),uint32_t(domain)});
        }
    }
    ExteriorRange exterior;
    if (data.contains("exterior")) {
        const auto& e = data.at("exterior");
        if (!e.is_object()) fail("Alcance exterior inválido");
        if (e.contains("view")) exterior.view = float(number(e.at("view"),60,400));
        if (e.contains("detail")) exterior.detail = float(number(e.at("detail"),.25,4));
        if (e.contains("budget")) {
            const auto budget = natural(e.at("budget"));
            if (budget < 64 || budget > 1024) fail("Orçamento exterior inválido");
            exterior.budget = uint32_t(budget);
        }
        if (e.contains("small")) exterior.small = float(number(e.at("small"),0,180));
    }
    std::vector<glm::vec3> route;
    float interval = 0;
    if (mode == "streaming") {
        const auto& points = data.at("route");
        if (!points.is_array() || points.size() < 2 || points.size() > 256) fail("Percurso inválido");
        const double limit = std::sqrt(double(std::numeric_limits<float>::max()))/128;
        for (const auto& p : points) {
            if (!p.is_array() || p.size() != 3) fail("Ponto de percurso inválido");
            route.emplace_back(float(number(p[0],-limit,limit)),float(number(p[1],-limit,limit)),
                               float(number(p[2],-limit,limit)));
        }
        interval = float(number(data.at("interval_s"),std::numeric_limits<float>::min(),limit));
    }
    const auto indexStart = Clock::now();
    Sectors sectors;
    if (!fs::is_regular_file(base)) fail("Arquivo base de setores ausente");
    sectors.open(base,package);
    if (!sectors.direct) fail("Arquivo base de setores inacessível");
    const bool hasDelta = data.contains("delta") && !data.at("delta").is_null();
    const uint64_t offset = data.contains("delta_offset") ? natural(data.at("delta_offset")) : 0;
    const uint64_t size = data.contains("delta_size") ? natural(data.at("delta_size")) : 0;
    std::vector<std::byte> delta;
    if (hasDelta) {
        const auto overlay = path(data.at("delta"));
        std::ifstream file(overlay,std::ios::binary | std::ios::ate);
        if (!file || file.tellg() < 0) fail("Arquivo delta inacessível");
        const uint64_t length = uint64_t(file.tellg());
        if (offset > length || size > length-offset || offset > uint64_t(std::numeric_limits<std::streamoff>::max()) ||
            size > uint64_t(std::numeric_limits<std::streamsize>::max()) || size > delta.max_size())
            fail("Faixa delta inválida");
        delta.resize(size_t(size));
        file.seekg(std::streamoff(offset));
        if (!file || (size && !file.read(reinterpret_cast<char*>(delta.data()),std::streamsize(size))))
            fail("Falha lendo delta de setores");
    } else if (offset || size) fail("Faixa delta sem arquivo");
    if (hasDelta || !removed.empty()) sectors.apply(delta,removed);
    const double indexMs = elapsed(indexStart);
    sectors.reach = exterior;
    uint64_t whole = 0, largest = 0;
    for (const auto& chunk : sectors.chunks) {
        whole += chunk.units();
        largest = std::max(largest,chunk.bytes());
    }
    sectors.capacity = std::min(whole,(uint64_t(exterior.budget) << 20)/unit);
    std::vector<std::byte> scratch(size_t(largest),std::byte{});
    Json result = {{"index_ms",indexMs}};
    if (mode == "world") {
        std::vector<uint32_t> terrain;
        for (uint32_t i = 0; i < sectors.chunks.size(); ++i)
            if (sectors.keys[sectors.chunks[i].sector].domain == groundDomain) terrain.push_back(i);
        std::ranges::sort(terrain,[&](uint32_t a, uint32_t b) {
            return sectors.keys[sectors.chunks[a].sector] < sectors.keys[sectors.chunks[b].sector];
        });
        Json regions = Json::array();
        for (size_t begin = 0; begin < terrain.size();) {
            const SectorKey key = sectors.keys[sectors.chunks[terrain[begin]].sector];
            size_t end = begin;
            uint64_t vertices = 0, indices = 0, fileBytes = 0, memoryBytes = 0;
            while (end < terrain.size() && sectors.keys[sectors.chunks[terrain[end]].sector] == key) {
                const auto i = terrain[end++];
                const auto& c = sectors.chunks[i];
                vertices += c.vertices;
                indices += c.indices;
                (sectors.states[i].source ? memoryBytes : fileBytes) += c.bytes();
            }
            const auto start = Clock::now();
            for (size_t i = begin; i < end; ++i) sectors.read(terrain[i],scratch.data());
            const double readMs = elapsed(start);
            regions.push_back({{"chunk",{key.x,key.z,key.domain}},{"levels",end-begin},
                {"vertices",vertices},{"indices",indices},{"file_bytes",fileBytes},
                {"delta_memory_bytes",memoryBytes},{"read_ms",readMs}});
            begin = end;
        }
        result["regions"] = std::move(regions);
    } else {
        Json steps = Json::array();
        std::vector<uint8_t> previous(sectors.chunks.size()), current(sectors.chunks.size());
        for (size_t step = 0; step < route.size(); ++step) {
            const auto eye = route[step];
            const auto ahead = prediction(step ? eye-route[step-1] : glm::vec3{},interval,step == 0);
            const auto rankStart = Clock::now();
            sectors.rank(eye,exterior.detail,nullptr,ahead);
            const double rankMs = elapsed(rankStart);
            std::fill(current.begin(),current.end(),0);
            for (const auto i : sectors.order) current[i] = 1;
            uint64_t entered = 0, departed = 0, fileBytes = 0, memoryBytes = 0;
            for (size_t i = 0; i < current.size(); ++i) departed += previous[i] && !current[i];
            const auto readStart = Clock::now();
            for (const auto i : sectors.order) if (!previous[i]) {
                ++entered;
                const auto bytes = sectors.chunks[i].bytes();
                (sectors.states[i].source ? memoryBytes : fileBytes) += bytes;
                sectors.read(i,scratch.data());
            }
            const double readMs = elapsed(readStart);
            steps.push_back({{"eye",{eye.x,eye.y,eye.z}},{"t_ms",double(step)*double(interval)*1000},
                {"rank_ms",rankMs},{"read_ms",readMs},{"admitted",sectors.order.size()},
                {"entered",entered},{"departed",departed},{"file_bytes",fileBytes},{"delta_memory_bytes",memoryBytes}});
            previous.swap(current);
        }
        result["steps"] = std::move(steps);
    }
    std::printf("%s\n",result.dump().c_str());
    return 0;
}

void Sectors::read(uint32_t n, std::byte* out) {
    const auto& chunk = chunks[n];
    if (const auto* memory = states[n].source.get()) std::memcpy(out,memory,chunk.bytes());
    else {
        direct.seekg(std::streamoff(chunk.offset));
        if (!direct.read(reinterpret_cast<char*>(out),std::streamsize(chunk.bytes())))
            throw std::runtime_error("Falha lendo o exterior do bairro");
    }
}

std::vector<int32_t> Sectors::conceal(std::span<const SectorLot> lots) {
    concealed.assign(lots.begin(),lots.end());
    return applyConcealed();
}

std::vector<int32_t> Sectors::applyConcealed() {
    std::vector<int32_t> remap;
    for (uint32_t n = 0; n < chunks.size(); ++n) {
        auto& chunk = chunks[n];
        auto& s = states[n];
        const auto& key = keys[chunk.sector];
        if (key.domain != houseDomain) continue;
        const auto gone = [&](uint32_t b) { return std::ranges::contains(concealed,SectorLot{key,b-s.batch}); };
        bool any = false, differs = false;
        for (uint32_t b = s.batch; b < s.batch+s.count; ++b) {
            const bool hidden = gone(b);
            any |= hidden;
            differs |= hidden != batches[b].removed();
        }
        if (!differs) continue;
        if (remap.empty()) {
            remap.resize(chunks.size());
            std::iota(remap.begin(),remap.end(),0);
        }
        invalidate(n);
        if (s.concealed) {
            s.source = std::move(s.whole);
            chunk.offset = s.wholeOffset;
            s.concealed = false;
        }
        // Índices zerados viram triângulos sem área: também os raios, que leem o bloco inteiro, deixam de ver o lote.
        std::shared_ptr<std::byte[]> own;
        if (any) {
            own.reset(new std::byte[chunk.bytes()]);
            read(n,own.get());
        }
        for (uint32_t b = s.batch, from = 0; b < s.batch+s.count; from = batches[b].end, ++b) {
            const bool hidden = gone(b);
            batches[b].flags = hidden ? batches[b].flags | Batch::Removed : batches[b].flags & ~uint32_t(Batch::Removed);
            if (hidden)
                std::memset(own.get()+chunk.vertices*unit+from*sizeof(uint32_t),0,(batches[b].end-from)*sizeof(uint32_t));
        }
        if (own) {
            s.whole = std::move(s.source);
            s.wholeOffset = chunk.offset;
            s.source = std::move(own);
            chunk.offset = 0;
            s.concealed = true;
        }
        remap[n] = -1;
        changed.push_back(chunk.box());
    }
    return remap;
}

Bounds Sectors::place(uint32_t i) const {
    const auto& b = batches[i];
    Bounds box{b.center,b.reach()};
    if (b.motion && b.motion < windSlot) box.place(b,poses[b.motion-1]);
    return box;
}

void Sectors::pose(std::span<const glm::vec4> slots) {
    std::bitset<windSlot-1> turned;
    const size_t count = std::min(slots.size(),poses.size());
    for (size_t i = 0; i < count; ++i) turned[i] = slots[i] != poses[i];
    if (turned.none()) return;
    for (uint32_t n = 0; n < chunks.size(); ++n) {
        const auto& s = states[n];
        if (!s.moving || s.place != Place::Resident) continue;
        for (uint32_t i = s.batch; i < s.batch+s.count; ++i) {
            const auto slot = batches[i].motion;
            if (!slot || slot >= windSlot || !turned[slot-1]) continue;
            changed.push_back(place(i));
            Bounds after{};
            after.place(batches[i],slots[slot-1]);
            changed.push_back(after);
        }
    }
    std::copy_n(slots.begin(),count,poses.begin());
}

void Sectors::invalidate(uint32_t n) {
    if (states[n].place == Place::Absent) return;
    for (auto& piece : pieces)
        if (piece.status.load(std::memory_order_acquire) != Piece::Status::Free && piece.chunk == n) piece.chunk = dead;
    if (loading == int(n)) loading = -1;
    release(n);
}

std::vector<int32_t> Sectors::revertSculpt() {
    if (originals.empty()) return {};
    std::vector<int32_t> remap(chunks.size());
    std::iota(remap.begin(),remap.end(),0);
    // Níveis da mesma família ampliaram uma caixa compartilhada, daí a ordem inversa.
    for (auto& old : originals | std::views::reverse) {
        const auto n = old.index;
        invalidate(n);
        auto& s = states[n];
        chunks[n] = old.chunk;
        s.source = std::move(old.source);
        s.ridgeCount = old.ridgeCount;
        if (s.family >= 0) families[s.family].box = old.family;
        std::copy(old.batches.begin(),old.batches.end(),batches.begin()+s.batch);
        remap[n] = -1;
        changed.push_back(old.chunk.box());
    }
    originals.clear();
    bounds = originalBounds;
    return remap;
}

std::vector<int32_t> Sectors::sculpt(const HeightGrid& grid, const HeightRect& r, std::span<const float> before) {
    std::vector<int32_t> same(chunks.size());
    std::iota(same.begin(),same.end(),0);
    const double step = grid.spacing;
    // O anel em volta do recorte muda de normal.
    const glm::dvec2 low = grid.origin+glm::dvec2(double(r.x)-1,double(r.z)-1)*step;
    const glm::dvec2 high = grid.origin+glm::dvec2(double(r.x)+r.width,double(r.z)+r.depth)*step;
    for (uint32_t n = 0; n < chunks.size(); ++n) {
        auto& chunk = chunks[n];
        auto& s = states[n];
        if (keys[chunk.sector].domain != groundDomain ||
            chunk.center.x+chunk.half.x < low.x || chunk.center.x-chunk.half.x > high.x ||
            chunk.center.z+chunk.half.z < low.y || chunk.center.z-chunk.half.z > high.y) continue;
        // Cópia nova: a leitora pode estar lendo a anterior.
        std::shared_ptr<std::byte[]> own(new std::byte[chunk.bytes()]);
        read(n,own.get());
        bool touched = false;
        float bottom = chunk.center.y-chunk.half.y, top = chunk.center.y+chunk.half.y;
        for (auto& v : std::span(reinterpret_cast<Vertex*>(own.get()),chunk.vertices)) {
            const double fx = (v.position.x-grid.origin.x)/step, fz = (v.position.z-grid.origin.y)/step;
            const long i = std::lround(fx), j = std::lround(fz);
            if (i < 0 || j < 0 || i > long(grid.nx) || j > long(grid.nz) || std::abs(fx-i) > .01 || std::abs(fz-j) > .01) continue;
            const long x = i-long(r.x), z = j-long(r.z);
            if (x < -1 || z < -1 || x > long(r.width) || z > long(r.depth)) continue;
            if (x >= 0 && z >= 0 && x < long(r.width) && z < long(r.depth)) {
                // Soma a diferença: o rebaixo sob vias e pisos continua.
                if (!r.heights.empty())
                    v.position.y += grid.rawHeight(uint32_t(i),uint32_t(j))-before[size_t(z)*r.width+size_t(x)];
                if (!r.paint.empty() && (v.day >> 24) == 240) { // Solo pintado: os pesos vão nas UV.
                    // A fração da camada é a linha da região; os canais seguem os materiais dela.
                    const auto row = size_t(std::lround((v.layer-std::floor(v.layer))*8192.f));
                    const auto& p = grid.paint[size_t(j)*(size_t(grid.nx)+1)+size_t(i)];
                    std::array<uint32_t,6> w{};
                    if (row < grid.slots.size())
                        for (size_t k = 0; k < p.ids.size(); ++k)
                            for (size_t c = 0; p.weights[k] && c < w.size(); ++c)
                                if (grid.slots[row][c] == p.ids[k]) w[c] = p.weights[k];
                    v.uv = {float(w[0]+256*w[1]+65536*w[2]),float(w[3]+256*w[4]+65536*w[5])};
                }
            }
            if (!r.heights.empty()) {
                const uint32_t west = uint32_t(std::max(i-1,0l)), east = uint32_t(std::min(i+1,long(grid.nx)));
                const uint32_t north = uint32_t(std::max(j-1,0l)), south = uint32_t(std::min(j+1,long(grid.nz)));
                const double dx = (grid.rawHeight(east,uint32_t(j))-grid.rawHeight(west,uint32_t(j)))/((east-west)*step);
                const double dz = (grid.rawHeight(uint32_t(i),south)-grid.rawHeight(uint32_t(i),north))/((south-north)*step);
                v.normal = glm::vec3(glm::normalize(glm::dvec3(-dx,1,-dz)));
            }
            bottom = std::min(bottom,v.position.y);
            top = std::max(top,v.position.y);
            touched = true;
        }
        if (!touched) continue;
        if (originals.empty()) originalBounds = bounds;
        if (std::ranges::find(originals,n,&Original::index) == originals.end()) {
            const auto first = batches.begin()+s.batch;
            originals.push_back({n,s.ridgeCount,chunk,s.family >= 0 ? families[s.family].box : Bounds{},
                                 s.source,{first,first+s.count}});
        }
        invalidate(n);
        const auto grow = [&](glm::vec3& center, glm::vec3& half) {
            const float floor = std::min(center.y-half.y,bottom), ceiling = std::max(center.y+half.y,top);
            center.y = (floor+ceiling)*.5f;
            half.y = (ceiling-floor)*.5f;
        };
        grow(chunk.center,chunk.half);
        for (uint32_t b = s.batch; b < s.batch+s.count; ++b) grow(batches[b].center,batches[b].half);
        if (s.family >= 0) grow(families[s.family].box.center,families[s.family].box.half);
        grow(bounds.center,bounds.half);
        s.ridgeCount = 0; // As cristas mediram a geometria anterior.
        s.source = std::move(own);
        chunk.offset = 0;
        same[n] = -1;
        changed.push_back(chunk.box());
    }
    return same;
}

void Sectors::limit(const GPU& gpu, const ExteriorRange& next) {
    const bool reserve = resized(next);
    reach = next;
    if (!active() || !reserve) return;
    // As peças em leitura pertencem à reserva anterior.
    for (auto& piece : pieces) {
        piece.status.wait(Piece::Status::Reading);
        piece.status = Piece::Status::Free;
        piece.sent = false;
    }
    // A leitora persiste e também avançou até next ao consumir as peças antigas.
    oldest = this->next;
    loading = -1;
    if (block) {
        vmaClearVirtualBlock(block);
        vmaDestroyVirtualBlock(block);
        block = {};
    }
    // A reserva muda a residência, não a identidade SEC2 de cada nível.
    for (auto& s : states) s = {.batch = s.batch, .count = s.count, .firstRidge = s.firstRidge,
                                .ridgeCount = s.ridgeCount, .family = s.family, .pair = s.pair,
                                .source = std::move(s.source), .moving = s.moving, .wind = s.wind,
                                .concealed = s.concealed, .whole = std::move(s.whole), .wholeOffset = s.wholeOffset};
    for (auto& f : families) {
        f.desired = f.from = f.to = -1;
        f.progress = 0;
    }
    occupied = 0;
    uint64_t whole = 0;
    for (const auto& c : chunks) whole += c.units();
    const uint64_t budget = (uint64_t(reach.budget) << 20)/unit;
    capacity = editable ? budget : std::min(whole,budget);
    buffer.reset();
    buffer = std::make_unique<Buffer>(MemoryKind::Geometry);
    buffer->create(gpu,capacity*unit,vk::BufferUsageFlagBits::eTransferDst | vk::BufferUsageFlagBits::eVertexBuffer |
                   vk::BufferUsageFlagBits::eIndexBuffer);
    const VmaVirtualBlockCreateInfo info{.size = capacity};
    check(vmaCreateVirtualBlock(&info,&block));
    openSlimmer(gpu);
    if (reader.joinable()) return;
    for (auto& piece : pieces)
        piece.staging.create(gpu,pieceBytes,vk::BufferUsageFlagBits::eTransferSrc,
                             stagingAccess | VMA_ALLOCATION_CREATE_MAPPED_BIT);
    reader = std::jthread([this,source = std::move(background)](std::stop_token stop) mutable {
        for (uint32_t i = 0;; i = (i+1)%pieces.size()) {
            wake.acquire();
            if (stop.stop_requested()) return;
            auto& piece = pieces[i];
            bool read = true;
            if (piece.memory) std::memcpy(piece.staging.mapped,piece.memory.get()+piece.source,piece.bytes);
            else {
                source.seekg(std::streamoff(piece.source));
                source.read(static_cast<char*>(piece.staging.mapped),std::streamsize(piece.bytes));
                read = bool(source);
            }
            piece.status.store(read ? Piece::Status::Ready : Piece::Status::Failed,std::memory_order_release);
            piece.status.notify_all();
        }
    });
}

int Sectors::coverage(const Family& f, bool coarse) const {
    if (!coarse) return f.progress >= .5f && resident(f.to) ? f.to : resident(f.from) ? f.from : -1;
    for (const int i : f.levels | std::views::reverse) if (resident(i)) return i;
    return -1;
}

bool Sectors::simplified(uint32_t i) const {
    const auto& s = states[i];
    const auto& near = chunks[i].kind == Near ? s : s.pair >= 0 ? states[s.pair] : s;
    return near.shown < .5f;
}

void Sectors::rank(glm::vec3 eye, float scale, const Frustum* lens, glm::vec3 ahead) {
    order.clear();
    const bool moving = ahead != glm::vec3(0);
    const auto approach = [&](const Bounds& box, float away) {
        return moving ? std::min(away,box.distance(eye+ahead)) : away;
    };
    const auto priority = [&](const Bounds& box, float distance) {
        return distance + (lens && !lens->sees(box) ? 32.f : 0.f);
    };
    const auto want = [&](int i, float score) {
        if (i < 0 || states[i].wanted) return;
        states[i].wanted = true;
        states[i].urgency = score;
        order.push_back(uint32_t(i));
    };
    for (uint32_t i = 0; i < chunks.size(); ++i) {
        const auto& c = chunks[i];
        auto& s = states[i];
        if (s.family >= 0) {
            s.wanted = false;
            s.essential = false;
            continue;
        }
        // O par troca junto: a caixa é a união dos dois níveis.
        float away = c.box().distance(eye);
        if (s.pair >= 0) away = std::min(away,chunks[s.pair].box().distance(eye));
        const float far = c.kind == Near && c.far > 0 ? c.far*scale : view();
        const float arriving = approach(c.box(),away);
        s.wanted = arriving < std::min(far+(c.kind == Near ? prefetch : 0.f),view());
        s.urgency = priority(c.box(),arriving) + (c.kind == Base ? 0.f : 24.f);
        s.beyondRetention = away >= view()+32.f; // Margem de 32 m além do alcance de desenho.
        s.essential = c.kind != Near && away < view();
        if (s.wanted) order.push_back(i);
        if (c.kind == Base) continue;
        const float swap = (c.kind == Near ? c.far : c.near)*scale;
        const bool detailed = away < swap + (simplified(i) ? -swapSlack : swapSlack);
        const auto& near = c.kind == Near ? s : s.pair >= 0 ? states[s.pair] : s;
        const bool ready = c.kind == Far && s.pair < 0 ? true : near.place == Place::Resident;
        s.target = detailed && ready ? 1.f : 0.f;
    }
    for (auto& f : families) {
        const float away = f.box.distance(eye), within = f.ground ? ground() : view();
        int least = -1;
        for (int i : f.levels) if (i >= 0) {
            auto& s = states[i];
            s.urgency = away;
            s.beyondRetention = away >= within+32.f;
            least = i;
        }
        f.desired = -1;
        if (least < 0) continue;
        const float arriving = approach(f.box,away);
        if (arriving >= within) continue;
        const float score = priority(f.box,arriving);
        // A previsão só antecipa leitura. Não troca LOD nem compete com a cobertura atual.
        if (away >= within) { want(least,score+32.f); continue; }
        f.desired = least;
        states[least].essential = away < (f.house ? houseEssential : view());
        want(least,score);
        for (int i : f.levels) if (i >= 0 && i != least) {
            const auto& c = chunks[i];
            const float edge = c.far*scale + (f.from == i ? swapSlack : -swapSlack);
            if (away < edge) { f.desired = i; break; }
            if (arriving < edge+prefetch) want(i,score+36.f);
        }
        want(f.desired,score+24.f);
        want(f.from,score+30.f);
        want(f.to,score+30.f);
    }
    // Admite a cobertura inteira antes das promoções. Um pedido não admitido
    // não pode expulsar quem acabou de chegar nem bloquear uma base distante.
    std::ranges::sort(order,{},[&](uint32_t i) {
        return std::tuple(!states[i].essential,states[i].urgency,i);
    });
    uint64_t room = capacity;
    std::erase_if(order,[&](uint32_t i) {
        const auto size = chunks[i].units();
        auto& s = states[i];
        if (size <= room) { room -= size; return false; }
        if (s.essential)
            throw std::runtime_error("Cobertura mínima do exterior excede a reserva de "+
                                     std::to_string(reach.budget)+" MiB");
        s.wanted = false;
        return true;
    });
    for (auto& f : families) {
        if (f.desired < 0) continue;
        if (!states[f.desired].wanted) {
            for (int i : f.levels | std::views::reverse)
                if (i >= 0) { f.desired = i; break; }
        }
        if ((f.from >= 0 && !states[f.from].wanted) || (f.to >= 0 && !states[f.to].wanted)) {
            changed.push_back(f.box);
            f.from = coverage(f,true);
            f.to = -1;
            f.progress = 0;
        }
    }
    missing = uint32_t(std::ranges::count_if(order,[&](uint32_t i) { return states[i].place != Place::Resident; }));
}

void Sectors::release(uint32_t i) {
    auto& s = states[i];
    vmaVirtualFree(block,s.memory);
    occupied -= chunks[i].units();
    s.memory = {};
    s.slim.reset();
    s.ticket = 0;
    s.place = Place::Absent;
    s.shown = s.target = 0;
    changed.push_back(chunks[i].box());
    ++evictions;
}

bool Sectors::allocate(uint32_t i) {
    const VmaVirtualAllocationCreateInfo info{.size = chunks[i].units()};
    auto& s = states[i];
    for (;;) {
        VkDeviceSize base;
        if (vmaVirtualAllocate(block,&info,&s.memory,&base) == VK_SUCCESS) {
            s.base = base;
            occupied += info.size;
            return true;
        }
        // Sai primeiro o que ninguém pede e está mais longe.
        int victim = -1;
        for (uint32_t k = 0; k < states.size(); ++k) {
            const auto& other = states[k];
            if (other.place != Place::Resident || other.wanted) continue;
            if (victim < 0 || other.urgency > states[victim].urgency) victim = int(k);
        }
        if (victim < 0) {
            // Nenhuma transferência pode mudar de endereço. Drene a fila antes
            // de recuperar a cauda fragmentada. O prefixo contíguo permanece.
            if (std::ranges::any_of(states,[](const State& one) { return one.place == Place::Loading; }))
                return false;
            const auto before = occupied;
            std::vector<uint32_t> live;
            for (uint32_t k : order) if (resident(k)) live.push_back(k);
            std::ranges::sort(live,{},[&](uint32_t k) { return states[k].base; });
            uint64_t end = 0;
            for (uint32_t k : live) {
                if (states[k].base == end) end += chunks[k].units();
                else release(k);
            }
            // O conjunto admitido cabe por construção. Recarregue a cauda
            // no mesmo ciclo, sem aguardar uma mudança de câmera.
            if (before == occupied)
                throw std::runtime_error("Falha ao reservar bloco do exterior");
            continue;
        }
        release(uint32_t(victim));
    }
}

void Sectors::request(uint32_t serial) {
    for (;;) {
        auto& piece = pieces[next];
        if (piece.status.load(std::memory_order_acquire) != Piece::Status::Free ||
            (piece.sent && serial-piece.used < framesInFlight)) return;
        if (loading < 0) {
            const auto found = std::ranges::find_if(order,[&](uint32_t i) { return states[i].place == Place::Absent; });
            if (found == order.end() || !allocate(*found)) return;
            loading = int(*found);
            loaded = 0;
            states[loading].place = Place::Loading;
        }
        const auto& c = chunks[loading];
        piece.chunk = uint32_t(loading);
        piece.source = c.offset+loaded;
        piece.memory = states[loading].source;
        piece.target = states[loading].base*unit+loaded;
        piece.bytes = std::min<uint64_t>(pieceBytes,c.bytes()-loaded);
        loaded += piece.bytes;
        piece.last = loaded == c.bytes();
        piece.sent = false;
        piece.status.store(Piece::Status::Reading,std::memory_order_release);
        wake.release();
        next = (next+1)%pieces.size();
        if (piece.last) loading = -1;
    }
}

// As peças começam em um vértice inteiro. Cada lote tem um só material (sectors.py: group), então basta guardar
// os materiais que recortam. Ver surface_families.slang e wind.slang.
void Sectors::classify(uint32_t i, const void* data, uint64_t offset, uint64_t bytes) {
    auto& s = states[i];
    if (!offset) {
        s.cutouts.reset();
        s.irregular = s.soil = false;
    }
    const uint64_t end = std::min(offset+bytes,chunks[i].vertices*unit);
    if (offset >= end) return;
    const bool house = keys[chunks[i].sector].domain == houseDomain;
    const auto* src = static_cast<const unsigned char*>(data);
    for (uint64_t at = 0; at < end-offset; at += unit) {
        const auto family = src[at+offsetof(Vertex,day)+3];
        s.soil |= family == 240;
        if (family == 10 || family == 11) {
            float layer;
            std::memcpy(&layer,src+at+offsetof(Vertex,layer),sizeof(layer));
            if (layer >= 0 && layer < float(s.cutouts.size())) s.cutouts.set(size_t(layer));
            else s.irregular = true;
        }
        // Nas casas, o movimento é do lote inteiro (Batch::motion); fora delas não deveria haver.
        if (!house && src[at+offsetof(Vertex,night)+3]) s.irregular = true;
    }
}

SectorPass::Lot Sectors::lot(uint32_t chunk, uint32_t batch) const {
    const auto& s = states[chunk];
    const auto& b = batches[batch];
    if (s.irregular || b.layer >= s.cutouts.size() || s.cutouts.test(b.layer)) return SectorPass::Cutout;
    // room.vert zera o setor das casas, e com ele o que as separa da casa do pacote.
    if (!b.motion) return keys[chunks[chunk].sector].domain == houseDomain ? SectorPass::Dwelling :
                          s.soil ? SectorPass::Solid : SectorPass::Plain;
    // A variante do móvel sombreia como a casa do pacote (OPAQUE_ATLAS), que a casca distante não faz.
    return chunks[chunk].kind < VeryFar ? SectorPass::Moving : SectorPass::Cutout;
}

void Sectors::receive(vk::CommandBuffer cmd, uint32_t serial, bool all) {
    bool copied = false;
    do {
        auto& piece = pieces[oldest];
        if (all && piece.status == Piece::Status::Reading) piece.status.wait(Piece::Status::Reading);
        const auto status = piece.status.load(std::memory_order_acquire);
        if (status == Piece::Status::Failed) throw std::runtime_error("Falha lendo o exterior do bairro");
        if (status != Piece::Status::Ready) break;
        if (piece.chunk == dead) {
            piece.status.store(Piece::Status::Free,std::memory_order_relaxed);
            oldest = (oldest+1)%pieces.size();
            continue;
        }
        classify(piece.chunk,piece.staging.mapped,piece.target-states[piece.chunk].base*unit,piece.bytes);
        check(vmaFlushAllocation(piece.staging.allocator,piece.staging.memory,0,piece.bytes));
        if (!copied) {
            // A região pode ter sido de um bloco que os quadros anteriores ainda leem.
            // O buffer fixo permanece alocado; proteger a faixa reutilizada cobre draws,
            // BLAS, compute e uploads anteriores sem espera da CPU.
            vk::MemoryBarrier2 wait{.srcStageMask = Stage::eAllCommands,
                .srcAccessMask = Access::eMemoryRead | Access::eMemoryWrite,
                .dstStageMask = Stage::eTransfer, .dstAccessMask = Access::eTransferWrite};
            cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &wait});
            copied = true;
        }
        cmd.copyBuffer(piece.staging.handle,buffer->handle,vk::BufferCopy{0,piece.target,piece.bytes});
        piece.used = serial;
        piece.sent = true;
        piece.status.store(Piece::Status::Free,std::memory_order_relaxed);
        oldest = (oldest+1)%pieces.size();
        if (piece.last) {
            states[piece.chunk].place = Place::Resident;
            changed.push_back(chunks[piece.chunk].box());
            ++uploads;
        }
    } while (all);
    if (!copied) return;
    vk::MemoryBarrier2 ready{.srcStageMask = Stage::eTransfer, .srcAccessMask = Access::eTransferWrite,
        .dstStageMask = Stage::eAllCommands, .dstAccessMask = Access::eMemoryRead};
    cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &ready});
}

void Sectors::fade(float dt, bool cut) {
    const float step = cut ? 1.f : dt/fadeSeconds;
    for (uint32_t i = 0; i < chunks.size(); ++i) {
        auto& s = states[i];
        if (s.family >= 0) continue;
        const float target = chunks[i].kind == Base ? float(s.place == Place::Resident) : s.target;
        s.shown = s.shown < target ? std::min(target,s.shown+step) : std::max(target,s.shown-step);
    }
    for (auto& f : families) {
        const int before = coverage(f,false);
        if (f.desired < 0) { f.from = f.to = -1; f.progress = 0; }
        else if (cut || !resident(f.from) || (f.to >= 0 && !resident(f.to))) {
            f.from = resident(f.desired) ? f.desired : coverage(f,true);
            f.to = -1;
            f.progress = 0;
        } else {
            if (f.to >= 0 && f.desired == f.from) {
                std::swap(f.from,f.to);
                f.progress = 1.f-f.progress;
            }
            if (f.to < 0 && f.desired != f.from && resident(f.desired)) {
                f.to = f.desired;
                f.progress = 0;
            }
            if (resident(f.to)) {
                f.progress += step;
                if (f.progress >= 1.f) { f.from = f.to; f.to = -1; f.progress = 0; }
            }
        }
        if (before != coverage(f,false)) changed.push_back(f.box);
    }
}

void Sectors::stream(vk::CommandBuffer cmd, glm::vec3 eye, float scale, float dt, uint32_t serial, bool cut,
                     const Frustum& lens, glm::vec3 movement) {
    if (!active()) return;
    receive(cmd,serial,false);
    // Até um segundo de percurso, limitado à margem de retenção. Um corte não é velocidade.
    const glm::vec3 ahead = prediction(movement,dt,cut);
    rank(eye,scale,&lens,ahead);
    if (loading >= 0 && !states[loading].wanted) invalidate(uint32_t(loading));
    const size_t checks = std::min<size_t>(128,states.size());
    for (size_t checked = 0, released = 0; checked < checks && released < 8; ++checked) {
        const uint32_t i = trimCursor;
        if (++trimCursor == states.size()) trimCursor = 0;
        const auto& s = states[i];
        if (s.place == Place::Resident && s.beyondRetention && !s.wanted) {
            release(i);
            ++released;
        }
    }
    request(serial);
    fade(dt,cut);
    slenderize(cmd,serial);
}

void Sectors::openSlimmer(const GPU& gpu) {
    device = &gpu;
    slimmer.reset();
    if (slimBlock) vmaDestroyVirtualBlock(slimBlock); // Os estados já devolveram as faixas.
    slimBlock = {};
    slimmer = std::make_unique<Buffer>(MemoryKind::Geometry);
    slimmer->create(gpu,slimLimit,vk::BufferUsageFlagBits::eTransferDst | vk::BufferUsageFlagBits::eIndexBuffer);
    const VmaVirtualBlockCreateInfo info{.size = slimLimit/sizeof(uint32_t)};
    check(vmaCreateVirtualBlock(&info,&slimBlock));
    if (simplifier.joinable()) return;
    simplifier = std::jthread([this,source = std::move(third)](std::stop_token stop) mutable {
        std::vector<std::byte> own;
        for (auto& job = slimming;;) {
            job.phase.wait(job.Idle);
            job.phase.wait(job.Done);
            const int phase = job.phase;
            if (phase == job.Closing) return;
            if (phase != job.Working) continue;
            job.result = {};
            const auto& c = job.chunk;
            const std::byte* data = job.memory.get();
            try {
                if (!data) {
                    own.resize(c.bytes());
                    source.clear();
                    source.seekg(std::streamoff(c.offset));
                    if (source.read(reinterpret_cast<char*>(own.data()),std::streamsize(own.size()))) data = own.data();
                }
                if (data) job.result = simplify({reinterpret_cast<const Vertex*>(data),c.vertices},
                    {reinterpret_cast<const uint32_t*>(data+c.vertices*unit),c.indices},job.lots,wideLightWeight,1,stop);
            } catch (const std::bad_alloc&) {} // Sem memória, o bloco segue inteiro.
            own = {};
            job.phase = job.Done;
            job.phase.notify_all();
        }
    });
}

void Sectors::slenderize(vk::CommandBuffer cmd, uint32_t serial) {
    if (!slimmer) return;
    if (sent && serial-sent->serial >= framesInFlight) sent.reset();
    auto& job = slimming;
    if (job.phase == job.Working || sent) return;
    if (job.phase == job.Done) {
        const auto owner = std::ranges::find(states,job.ticket,&State::ticket);
        const auto& indices = job.result.indices;
        // O bloco pode ter saído ou sido trocado enquanto isso.
        if (owner != states.end() && owner->place == Place::Resident && !indices.empty()) {
            auto slim = std::make_shared<Slim>(slimBlock);
            const VmaVirtualAllocationCreateInfo info{.size = indices.size()};
            VkDeviceSize base;
            if (vmaVirtualAllocate(slimBlock,&info,&slim->memory,&base) == VK_SUCCESS) {
                const auto bytes = indices.size()*sizeof(uint32_t);
                sent = std::make_unique<Sent>();
                sent->serial = serial;
                sent->staging.create(*device,bytes,vk::BufferUsageFlagBits::eTransferSrc,
                    VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);
                std::memcpy(sent->staging.mapped,indices.data(),bytes);
                check(vmaFlushAllocation(sent->staging.allocator,sent->staging.memory,0,bytes));
                // Os quadros em voo ainda podem ler a faixa de um bloco que saiu.
                vk::MemoryBarrier2 wait{.srcStageMask = Stage::eAllCommands, .srcAccessMask = Access::eMemoryRead,
                    .dstStageMask = Stage::eTransfer, .dstAccessMask = Access::eTransferWrite};
                cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &wait});
                cmd.copyBuffer(sent->staging.handle,slimmer->handle,vk::BufferCopy{0,base*sizeof(uint32_t),bytes});
                vk::MemoryBarrier2 ready{.srcStageMask = Stage::eTransfer, .srcAccessMask = Access::eTransferWrite,
                    .dstStageMask = Stage::eIndexInput, .dstAccessMask = Access::eIndexRead};
                cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &ready});
                slim->base = uint32_t(base);
                slim->lots = std::move(job.result.levels);
                owner->slim = std::move(slim);
            }
        }
        job.result = {};
        job.memory.reset();
        job.phase = job.Idle;
        job.phase.notify_all();
    }
    // O mais próximo primeiro. Só casas: nos fios e postes da rua a tolerância é maior que a espessura, e os blocos e o
    // terreno já vêm em níveis do preparo.
    int best = -1;
    for (uint32_t i = 0; i < chunks.size(); ++i) {
        const auto& s = states[i];
        if (s.ticket || s.place != Place::Resident || chunks[i].indices < 1024*3 ||
            keys[chunks[i].sector].domain != houseDomain || (best >= 0 && s.urgency >= states[best].urgency)) continue;
        best = int(i);
    }
    if (best < 0) return;
    auto& s = states[best];
    s.ticket = ++tickets ? tickets : ++tickets;
    job.lots.clear();
    bool any = false;
    for (uint32_t b = s.batch, from = 0; b < s.batch+s.count; from = batches[b].end, ++b) {
        const auto& lot = batches[b];
        // O tecido balança pela posição de cada vértice; folhas recortadas perderiam o contorno.
        const bool whole = lot.skipped() || lot.glass() || (lot.flags & Batch::Pane) || lot.motion == windSlot ||
                           this->lot(uint32_t(best),b) == SectorPass::Cutout;
        any |= !whole;
        job.lots.push_back({{from,lot.end-from},whole});
    }
    if (!any) return;
    job.ticket = s.ticket;
    job.chunk = chunks[best];
    job.memory = s.source;
    job.phase = job.Working;
    job.phase.notify_all();
}

std::shared_ptr<void> Sectors::settle(const GPU& gpu, glm::vec3 eye, float scale, uint32_t serial,
                                      const Frustum* initial) {
    if (!active()) return {};
    struct Transfer {
        const GPU& gpu;
        vk::CommandBuffer cmd;
        Buffer staging{MemoryKind::Upload};
        explicit Transfer(const GPU& gpu) : gpu(gpu), cmd(gpu.allocate()) {}
        ~Transfer() { gpu.device->freeCommandBuffers(*gpu.pool,cmd); }
    };
    auto transfer = std::make_shared<Transfer>(gpu);
    const auto cmd = transfer->cmd;
    const auto begin = [&] { cmd.begin({.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit}); };
    begin();
    receive(cmd,serial,true);
    // O bloco lido pela metade só volta se a nova vista ainda o pedir.
    if (loading >= 0) invalidate(uint32_t(loading));
    std::vector<uint32_t> fresh;
    rank(eye,scale,initial);
    if (initial) {
        // O entorno imediato inclui o que projeta sombra fora do enquadramento.
        // A fila normal assume a retaguarda a partir do primeiro quadro.
        std::erase_if(order,[&](uint32_t i) {
            const auto& state = states[i];
            const auto box = state.family >= 0 ? families[state.family].box : chunks[i].box();
            return box.distance(eye) > 32.f && !initial->sees(box);
        });
    }
    // Primeiro todos os lugares: recuperar a cauda fragmentada pode mudar um bloco recém-posto.
    for (bool placed = true; placed;) {
        placed = false;
        for (uint32_t i : order) {
            if (states[i].place != Place::Absent) continue;
            if (!allocate(i)) throw std::runtime_error("Falha ao reservar bloco do exterior");
            states[i].place = Place::Resident;
            fresh.push_back(i);
            placed = true;
        }
    }
    std::ranges::sort(fresh,{},[&](uint32_t i) { return std::pair(chunks[i].offset,i); });
    fresh.erase(std::unique(fresh.begin(),fresh.end()),fresh.end());
    std::erase_if(fresh,[&](uint32_t i) { return states[i].place != Place::Resident; });
    uint64_t left = 0;
    for (uint32_t i : fresh) left += chunks[i].bytes();
    if (left) {
        const uint64_t size = std::min(left,settleBytes);
        auto& staging = transfer->staging;
        staging.create(gpu,size,vk::BufferUsageFlagBits::eTransferSrc,
                       stagingAccess | VMA_ALLOCATION_CREATE_MAPPED_BIT);
        std::vector<vk::BufferCopy> copies;
        uint64_t filled = 0;
        const auto flush = [&] {
            check(vmaFlushAllocation(staging.allocator,staging.memory,0,filled));
            // Os quadros em voo ainda podem ler as faixas reaproveitadas.
            vk::MemoryBarrier2 wait{.srcStageMask = Stage::eAllCommands,
                .srcAccessMask = Access::eMemoryRead | Access::eMemoryWrite,
                .dstStageMask = Stage::eTransfer, .dstAccessMask = Access::eTransferWrite};
            cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &wait});
            cmd.copyBuffer(staging.handle,buffer->handle,copies);
            vk::MemoryBarrier2 ready{.srcStageMask = Stage::eTransfer, .srcAccessMask = Access::eTransferWrite,
                .dstStageMask = Stage::eAllCommands, .dstAccessMask = Access::eMemoryRead};
            cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &ready});
            copies.clear();
            filled = 0;
        };
        for (uint32_t i : fresh) {
            const auto& c = chunks[i];
            for (uint64_t at = 0; at < c.bytes();) {
                uint64_t bytes = c.bytes()-at;
                if (bytes > size-filled) bytes = (size-filled)/unit*unit;
                if (!bytes) {
                    flush();
                    cmd.end();
                    gpu.queue.submit(vk::SubmitInfo{.commandBufferCount = 1, .pCommandBuffers = &cmd});
                    gpu.queue.waitIdle();
                    cmd.reset();
                    begin();
                    continue;
                }
                auto* to = static_cast<char*>(staging.mapped)+filled;
                if (const auto* memory = states[i].source.get()) std::memcpy(to,memory+at,bytes);
                else {
                    direct.seekg(std::streamoff(c.offset+at));
                    if (!direct.read(to,std::streamsize(bytes))) throw std::runtime_error("Falha lendo o exterior do bairro");
                }
                classify(i,to,at,bytes);
                copies.push_back({filled,states[i].base*unit+at,bytes});
                filled += bytes;
                at += bytes;
            }
            changed.push_back(c.box());
            ++uploads;
        }
        flush();
    }
    cmd.end();
    gpu.queue.submit(vk::SubmitInfo{.commandBufferCount = 1, .pCommandBuffers = &cmd});
    rank(eye,scale,initial);
    fade(0,true);
    return transfer;
}

uint32_t Sectors::instance(uint32_t i) const {
    const auto& c = chunks[i];
    const auto& s = states[i];
    if (s.family >= 0) {
        const auto& f = families[s.family];
        if (int(i) != f.from && int(i) != f.to) return 0;
        if (f.to < 0) return opaque;
        const uint32_t q = uint32_t(std::clamp(int(std::lround(f.progress*256.f)),1,255));
        return opaque + (int(i) == f.from ? 256u : 0u) + q;
    }
    // No par legado, os dois níveis recortam pixels complementares.
    const bool rest = c.kind == Far;
    const float detail = !rest ? s.shown : s.pair >= 0 ? states[s.pair].shown : s.shown;
    if (detail <= 0) return rest ? opaque : 0;
    if (detail >= 1) return rest ? 0 : opaque;
    const auto level = uint32_t(std::clamp(int(std::lround(detail*256)),1,255));
    return opaque + (rest ? 256 : 0) + level;
}

void Sectors::gather(const Frustum& frustum, Visibility& camera, float ground) {
    seen.clear();
    std::vector<Occluder>& walls = camera.walls;
    const size_t first = walls.size();
    for (uint32_t i = 0; i < chunks.size(); ++i) {
        if (states[i].place != Place::Resident) continue;
        const uint32_t code = instance(i);
        if (!code) continue;
        const auto box = chunks[i].box();
        const bool relief = states[i].family >= 0 && families[states[i].family].ground;
        if (box.distance(camera.eye) >= (relief ? this->ground() : view())) { ++camera.distantChunks; continue; }
        // Uma folha aberta pode sair da caixa de repouso do bloco: aí vale o teste por lote.
        if (!states[i].moving && !frustum.sees(box)) { ++camera.rejectedChunks; continue; }
        for (uint32_t b = states[i].batch, end = b+states[i].count; b < end; ++b) {
            if (batches[b].removed()) continue;
            const Bounds place = this->place(b);
            if (!frustum.sees(place)) { ++camera.rejectedFrustum; continue; }
            uint32_t draw = code;
            if (reach.small > 0.f && (batches[b].flags & Batch::Small)) {
                const float width = std::clamp(reach.small*.1f,1.f,8.f);
                const float fade = std::clamp((reach.small-place.distance(camera.eye))/width,0.f,1.f);
                if (fade <= 0.f) { ++camera.rejectedDistance; continue; }
                if (fade < 1.f) {
                    const uint32_t level = uint32_t(std::clamp(int(std::lround(fade*256.f)),1,255));
                    draw = draw == opaque ? opaque+level : std::min(draw,opaque+level);
                }
            }
            if (draw != opaque) ++camera.fading;
            seen.push_back({i,b,draw});
            if (batches[b].flags & Batch::Occludes && !batches[b].motion && draw == opaque && frustum.beyondNear(place))
                camera.add(place,.03f);
        }
    }
    if (walls.size()-first > wallLimit) {
        std::nth_element(walls.begin()+first,walls.begin()+first+wallLimit,walls.end(),
            [](const auto& a, const auto& b) { return projected(a) > projected(b); });
        walls.resize(first+wallLimit);
    }
    auto& horizon = camera.horizon;
    if (!horizon.enabled || ridges.empty()) return;
    const auto start = Horizon::Clock::now();
    // Somente o LOD residente que realmente vai ao passe opaco. O corte
    // posterior de paredes só pode retirar oclusores, nunca acrescentar.
    for (const auto& item : seen) {
        if (item.code != opaque) continue;
        const auto& state = states[item.chunk];
        if (!state.ridgeCount) continue;
        const auto& b = batches[item.batch];
        const Bounds box{b.center,b.half};
        // Só o nível mais fino segue a grade que mediu `ground`; a folga cobre o plano próximo.
        const auto off = glm::abs(camera.eye-b.center);
        const bool over = chunks[item.chunk].near == 0.f && camera.eye.y-ground >= .5f && off.x < b.half.x && off.z < b.half.z;
        if ((!over && !frustum.beyondNear(box)) || camera.covers(box)) continue;
        for (uint32_t j = 0; j < state.ridgeCount; ++j)
            horizon.add(ridges[state.firstRidge+j],camera.eye,over);
    }
    horizon.limit();
    horizon.cpu += Horizon::Clock::now()-start;
}

void Sectors::cull(Visibility& camera, float deviation) {
    levels.resize(batches.size());
    std::erase_if(seen,[&](const Seen& s) {
        const auto& b = batches[s.batch];
        const Bounds box = place(s.batch);
        // Nenhum emissor pode ser retirado por outra crista no mesmo quadro.
        const bool covered = camera.covers(box) || (!camera.horizon.cones.empty() &&
            !states[s.chunk].ridgeCount && camera.horizon.covers(box,camera.eye));
        if (covered) ++camera.hidden;
        return covered;
    });
    for (auto& s : seen) {
        const auto& state = states[s.chunk];
        const uint32_t from = s.batch == state.batch ? 0 : batches[s.batch-1].end;
        uint32_t count = batches[s.batch].end-from;
        if (state.slim) {
            s.level = levels[s.batch] = venn::settle(levels[s.batch],deviation*place(s.batch).distance(camera.eye));
            count = state.slim->lots[s.batch-state.batch][s.level].count;
        } else levels[s.batch] = 0;
        camera.triangles += count/3;
    }
}

void Sectors::bind(vk::CommandBuffer cmd) const {
    cmd.bindVertexBuffers(0,vk::Buffer(buffer->handle),vk::DeviceSize(0));
    cmd.bindIndexBuffer(buffer->handle,0,vk::IndexType::eUint32);
}

void Sectors::emit(vk::CommandBuffer cmd, uint32_t i, uint32_t first, uint32_t last, uint32_t instance, uint8_t level,
                   bool& slim) const {
    const auto& s = states[i];
    constexpr uint32_t words = unit/sizeof(uint32_t);
    const auto draw = [&](IndexRange range) {
        if (!range.count) return;
        const bool own = range.first >= chunks[i].indices;
        if (own != slim) {
            slim = own;
            cmd.bindIndexBuffer(own ? slimmer->handle : buffer->handle,0,vk::IndexType::eUint32);
        }
        const uint32_t at = own ? s.slim->base+range.first-chunks[i].indices : uint32_t((s.base+chunks[i].vertices)*words)+range.first;
        cmd.drawIndexed(range.count,1,at,int32_t(s.base),instance);
    };
    if (!level || !s.slim) {
        const uint32_t from = first == s.batch ? 0 : batches[first-1].end;
        return draw({from,batches[last-1].end-from});
    }
    IndexRange run{};
    for (uint32_t b = first; b < last; ++b) {
        const auto& range = s.slim->lots[b-s.batch][level];
        if (run.count && range.first == run.first+run.count) run.count += range.count;
        else {
            draw(run);
            run = range;
        }
    }
    draw(run);
}

void Sectors::near(glm::vec3 eye, float within, std::vector<Block>& out) const {
    out.clear();
    for (uint32_t i = 0; i < chunks.size(); ++i) {
        const auto& c = chunks[i];
        const auto& s = states[i];
        if (s.place != Place::Resident) continue;
        if (s.family >= 0) {
            if (coverage(families[s.family],false) != int(i)) continue;
        } else {
            const bool simple = simplified(i);
            const bool paired = resident(s.pair);
            if ((c.kind == Near && simple) || (c.kind == Far && !simple && paired)) continue;
        }
        const glm::vec3 gap = glm::max(glm::abs(eye-c.center)-c.half,glm::vec3(0));
        if (glm::length(gap) >= within) continue;
        out.push_back({i,s.base,c.vertices,c.indices});
    }
}

bool Sectors::glassVisible() const {
    return std::ranges::any_of(seen,[&](const Seen& item) {
        return batches[item.batch].glass() && !(batches[item.batch].flags & Batch::Pane);
    });
}

bool Sectors::panesVisible() const {
    return std::ranges::any_of(seen,[&](const Seen& item) { return batches[item.batch].flags & Batch::Pane; });
}

template<class Pick>
void Sectors::drawPicked(vk::CommandBuffer cmd, Pick&& pick) const {
    bool bound = false, slim = false;
    for (size_t k = 0; k < seen.size();) {
        const auto [chunk,first,code,level] = seen[k++];
        if (!pick(batches[first])) continue;
        uint32_t last = first+1;
        for (; k < seen.size() && seen[k].chunk == chunk && seen[k].batch == last &&
               seen[k].code == code && seen[k].level == level && pick(batches[last]); ++k) ++last;
        if (!bound) bind(cmd);
        bound = true;
        emit(cmd,chunk,first,last,code,level,slim);
    }
}

void Sectors::drawPanes(vk::CommandBuffer cmd) const {
    drawPicked(cmd,[](const Batch& b) { return bool(b.flags & Batch::Pane); });
}

void Sectors::drawMoving(vk::CommandBuffer cmd) const {
    drawPicked(cmd,[](const Batch& b) {
        return b.motion && (b.motion < windSlot || b.rigged()) && !(b.flags & (Batch::Pane | Batch::Glass));
    });
}

void Sectors::draw(vk::CommandBuffer cmd, bool depth, bool glass, const Frustum* closed, SectorPass pass) const {
    if (seen.empty()) return;
    bind(cmd);
    const auto culls = [&](uint32_t i) {
        return closed && (batches[i].flags & Batch::Closed) && closed->beyondNear(place(i));
    };
    // Os panos de janela têm o passe próprio.
    const auto wanted = [&](uint32_t i) { return batches[i].glass() == glass && !(batches[i].flags & Batch::Pane); };
    bool back = false, slim = false;
    for (size_t k = 0; k < seen.size();) {
        const auto [chunk,first,code,level] = seen[k++];
        if (!wanted(first)) continue;
        const bool cull = culls(first);
        const auto kind = code == opaque ? lot(chunk,first) : SectorPass::Transition;
        uint32_t last = first+1;
        for (; k < seen.size() && seen[k].chunk == chunk && seen[k].batch == last &&
               seen[k].code == code && seen[k].level == level && wanted(last) && culls(last) == cull &&
               (code != opaque || lot(chunk,last) == kind); ++k) ++last;
        if (depth && code != opaque) continue;
        pass.select(cmd,kind);
        if (back != cull) {
            back = cull;
            cmd.setCullMode(back ? vk::CullModeFlagBits::eBack : vk::CullModeFlagBits::eNone);
        }
        // A profundidade não lê material. Só os níveis mais distantes das famílias pedem a variante simples; a casa
        // sombreia como a do pacote, e não como fachada do bairro (room.vert).
        const uint32_t material = depth ? 0u : chunks[chunk].kind >= VeryFar ? (1u << 31u) :
                                  keys[chunks[chunk].sector].domain == houseDomain ? (1u << 30u) : 0u;
        emit(cmd,chunk,first,last,code | material,level,slim);
    }
    pass.select(cmd,SectorPass::Transition);
    if (back) cmd.setCullMode(vk::CullModeFlagBits::eNone);
}

bool Sectors::cast(vk::CommandBuffer cmd, const Frustum& frustum, bool simple, float smallest,
                   const Visibility* from, bool walls, SectorPass pass, Layer layer, float slender,
                   float deviation) const {
    bool bound = false, wind = false, slim = false;
    for (uint32_t i = 0; i < chunks.size(); ++i) {
        const auto& c = chunks[i];
        const auto& s = states[i];
        if (s.place != Place::Resident || (layer == Layer::Live && !s.wind) || layer == Layer::Moving ||
            (!s.moving && !frustum.sees(c.box()))) continue;
        if (s.family >= 0) {
            if (coverage(families[s.family],simple) != int(i)) continue;
        } else if ((c.kind == Near && simple) || (c.kind == Far && !simple && resident(s.pair))) continue;
        if (!bound) bind(cmd);
        bound = true;
        uint32_t first = 0, last = 0;
        uint8_t level = 0;
        auto kind = SectorPass::Transition;
        for (uint32_t b = s.batch, end = b+s.count; b < end; ++b) {
            const auto& lot = batches[b];
            if (!layered(layer,lot.motion == windSlot,false)) continue;
            const Bounds place = this->place(b);
            const float widest = std::max({place.half.x,place.half.y,place.half.z});
            if (lot.glass() || (lot.flags & (Batch::Pane | Batch::Removed)) || (walls && !(lot.flags & Batch::Occludes)) ||
                widest < smallest || !frustum.sees(place) || (slender > 0 && widest < slender*place.distance(from->eye)) ||
                (from && from->covers(place))) continue;
            wind |= lot.motion == windSlot;
            const auto next = this->lot(i,b);
            const uint8_t simpler = s.slim ? coarsest(from ? deviation*place.distance(from->eye) : deviation) : uint8_t(0);
            if (b != last || next != kind || simpler != level) {
                if (last > first) emit(cmd,i,first,last,opaque,level,slim);
                first = b;
                kind = next;
                level = simpler;
                pass.select(cmd,kind);
            }
            last = b+1;
        }
        if (last > first) emit(cmd,i,first,last,opaque,level,slim);
    }
    pass.select(cmd,SectorPass::Transition);
    return wind;
}
}
