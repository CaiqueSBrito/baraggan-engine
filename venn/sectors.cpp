#include "sectors.hpp"
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <map>

namespace venn {
namespace {
constexpr float fadeSeconds = .4f;
constexpr float swapSlack = 2.f;    // m de folga entre trocar para o detalhe e voltar
constexpr float prefetch = 14.f;    // m antes da troca em que o bloco já é pedido
constexpr uint32_t opaque = 8;
constexpr size_t wallLimit = 64;
constexpr uint32_t refusal = 300;   // quadros até insistir num bloco que não coube

[[noreturn]] void refuse(const char* why) {
    throw std::runtime_error(std::string("Exterior do bairro ")+why+
        ". Refaça o preparo: ./engine/run works occurrence prepare <id>");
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
    if (block) {
        vmaClearVirtualBlock(block);
        vmaDestroyVirtualBlock(block);
    }
}

void Sectors::open(const std::filesystem::path& path, uint64_t bytes) {
    std::ifstream in(path,std::ios::binary | std::ios::ate);
    if (!in) return;
    const uint64_t size = uint64_t(in.tellg());
    in.seekg(0);
    struct {
        char magic[4];
        uint32_t chunks, batches, vertex, unused;
        uint32_t package[2]; // u64 sem alinhamento extra.
    } head{};
    static_assert(sizeof(head) == 28);
    if (!in.read(reinterpret_cast<char*>(&head),sizeof(head)) || std::string_view(head.magic,4) != "SEC1" ||
        head.vertex != sizeof(Vertex)) refuse("em formato desconhecido");
    if ((uint64_t(head.package[1]) << 32 | head.package[0]) != bytes) refuse("de outro preparo do pacote");
    const uint64_t tables = sizeof(head)+uint64_t(head.chunks)*sizeof(Chunk)+uint64_t(head.batches)*sizeof(Batch);
    if (tables > size) refuse("truncado");
    chunks.resize(head.chunks);
    batches.resize(head.batches);
    in.read(reinterpret_cast<char*>(chunks.data()),std::streamsize(chunks.size()*sizeof(Chunk)));
    in.read(reinterpret_cast<char*>(batches.data()),std::streamsize(batches.size()*sizeof(Batch)));
    if (!in) refuse("truncado");
    states = std::vector<State>(chunks.size());
    std::map<uint32_t,uint32_t> detail;
    glm::vec3 low(FLT_MAX), high(-FLT_MAX);
    uint32_t next = 0;
    for (uint32_t i = 0; i < chunks.size(); ++i) {
        const auto& c = chunks[i];
        auto& s = states[i];
        if (c.kind > Far || !c.vertices || !c.indices || c.indices%3 || c.offset < tables || c.offset > size ||
            c.bytes() > size-c.offset) refuse("com bloco inválido");
        s.batch = next;
        for (uint32_t end = 0; end != c.indices; ++next) {
            if (next == batches.size() || batches[next].end <= end || batches[next].end > c.indices || batches[next].end%3)
                refuse("com lote inválido");
            end = batches[next].end;
        }
        s.count = next-s.batch;
        low = glm::min(low,c.center-c.half);
        high = glm::max(high,c.center+c.half);
        if (c.kind == Base) continue;
        if (const auto [other,first] = detail.emplace(c.sector,i); !first) {
            s.pair = int(other->second);
            states[other->second].pair = int(i);
        }
    }
    bounds = {(low+high)*.5f,(high-low)*.5f};
    file = path;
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
    this->next = oldest = 0;
    loading = -1;
    if (block) {
        vmaClearVirtualBlock(block);
        vmaDestroyVirtualBlock(block);
        block = {};
    }
    for (auto& s : states) s = {.batch = s.batch, .count = s.count, .pair = s.pair};
    occupied = 0;
    uint64_t whole = 0;
    for (const auto& c : chunks) whole += (c.bytes()+unit-1)/unit;
    capacity = std::min(whole,(uint64_t(reach.budget) << 20)/unit);
    buffer.reset();
    buffer = std::make_unique<Buffer>(MemoryKind::Geometry);
    buffer->create(gpu,capacity*unit,vk::BufferUsageFlagBits::eTransferDst | vk::BufferUsageFlagBits::eVertexBuffer |
                   vk::BufferUsageFlagBits::eIndexBuffer);
    const VmaVirtualBlockCreateInfo info{.size = capacity};
    check(vmaCreateVirtualBlock(&info,&block));
    if (reader.joinable()) return;
    for (auto& piece : pieces)
        piece.staging.create(gpu,pieceBytes,vk::BufferUsageFlagBits::eTransferSrc,
                             VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);
    std::ifstream source(file,std::ios::binary);
    if (!source) refuse("ausente");
    reader = std::jthread([this,source = std::move(source)](std::stop_token stop) mutable {
        for (uint32_t i = 0;; i = (i+1)%pieces.size()) {
            wake.acquire();
            if (stop.stop_requested()) return;
            auto& piece = pieces[i];
            source.seekg(std::streamoff(piece.source));
            source.read(static_cast<char*>(piece.staging.mapped),std::streamsize(piece.bytes));
            piece.status.store(source ? Piece::Status::Ready : Piece::Status::Failed,std::memory_order_release);
            piece.status.notify_all();
        }
    });
}

bool Sectors::simplified(uint32_t i) const {
    const auto& s = states[i];
    const auto& near = chunks[i].kind == Near ? s : s.pair >= 0 ? states[s.pair] : s;
    return near.shown < .5f;
}

void Sectors::rank(glm::vec3 eye, float scale) {
    order.clear();
    for (uint32_t i = 0; i < chunks.size(); ++i) {
        const auto& c = chunks[i];
        auto& s = states[i];
        // O par troca junto: a caixa é a união dos dois níveis.
        float away = c.box().distance(eye);
        if (s.pair >= 0) away = std::min(away,chunks[s.pair].box().distance(eye));
        const float far = c.kind == Near && c.far > 0 ? c.far*scale : view();
        s.wanted = away < std::min(far+(c.kind == Near ? prefetch : 0.f),view());
        s.urgency = away + (c.kind == Base ? 0.f : 24.f);
        if (s.refused) --s.refused;
        if (s.wanted) order.push_back(i);
        if (c.kind == Base) continue;
        const float swap = (c.kind == Near ? c.far : c.near)*scale;
        const bool detailed = away < swap + (simplified(i) ? -swapSlack : swapSlack);
        const auto& near = c.kind == Near ? s : s.pair >= 0 ? states[s.pair] : s;
        const bool ready = c.kind == Far && s.pair < 0 ? true : near.place == Place::Resident;
        s.target = detailed && ready ? 1.f : 0.f;
    }
    std::ranges::sort(order,{},[&](uint32_t i) { return states[i].urgency; });
    missing = uint32_t(std::ranges::count_if(order,[&](uint32_t i) { return states[i].place != Place::Resident; }));
}

void Sectors::release(uint32_t i) {
    auto& s = states[i];
    vmaVirtualFree(block,s.memory);
    occupied -= (chunks[i].bytes()+unit-1)/unit;
    s.memory = {};
    s.place = Place::Absent;
    s.shown = 0;
    ++evictions;
}

bool Sectors::allocate(uint32_t i) {
    const VmaVirtualAllocationCreateInfo info{.size = (chunks[i].bytes()+unit-1)/unit};
    auto& s = states[i];
    // Sem a base e a versão de longe ficaria um buraco: elas não cedem ao detalhe, que cede a elas.
    const bool detail = chunks[i].kind == Near;
    const auto yields = [&](uint32_t k) {
        const auto& other = states[k];
        if (other.place != Place::Resident || !other.wanted) return other.place == Place::Resident;
        if (chunks[k].kind == Near && !detail) return other.urgency >= 40;
        return (chunks[k].kind == Near) == detail && other.urgency >= s.urgency+16;
    };
    uint64_t room = capacity-occupied;
    for (uint32_t k = 0; k < states.size(); ++k) if (yields(k)) room += (chunks[k].bytes()+unit-1)/unit;
    if (info.size > room) return false; // Não esvazia a reserva por um bloco que ainda assim não caberia.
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
            if (!yields(k)) continue;
            if (victim < 0 || std::pair(!other.wanted,other.urgency) >
                              std::pair(!states[victim].wanted,states[victim].urgency)) victim = int(k);
        }
        if (victim < 0) { // Cabe em bytes, mas não em sequência: tentar de novo só depois.
            s.refused = refusal;
            return false;
        }
        release(uint32_t(victim));
    }
}

void Sectors::request(uint32_t serial, bool idle) {
    for (;;) {
        auto& piece = pieces[next];
        if (piece.status.load(std::memory_order_acquire) != Piece::Status::Free ||
            (piece.sent && !idle && serial-piece.used < framesInFlight)) return;
        if (loading < 0) {
            const auto found = std::ranges::find_if(order,[&](uint32_t i) { return states[i].place == Place::Absent && !states[i].refused && allocate(i); });
            if (found == order.end()) return;
            loading = int(*found);
            loaded = 0;
            states[loading].place = Place::Loading;
        }
        const auto& c = chunks[loading];
        piece.chunk = uint32_t(loading);
        piece.source = c.offset+loaded;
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

void Sectors::receive(vk::CommandBuffer cmd, uint32_t serial, bool all) {
    bool copied = false;
    do {
        auto& piece = pieces[oldest];
        if (all && piece.status == Piece::Status::Reading) piece.status.wait(Piece::Status::Reading);
        const auto status = piece.status.load(std::memory_order_acquire);
        if (status == Piece::Status::Failed) throw std::runtime_error("Falha lendo o exterior do bairro");
        if (status != Piece::Status::Ready) break;
        check(vmaFlushAllocation(piece.staging.allocator,piece.staging.memory,0,piece.bytes));
        if (!copied) {
            // A região pode ter sido de um bloco que os quadros anteriores ainda leem.
            vk::MemoryBarrier2 wait{.srcStageMask = Stage::eVertexInput,
                .srcAccessMask = Access::eIndexRead | Access::eVertexAttributeRead,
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
            arrived.push_back(chunks[piece.chunk].box());
            ++uploads;
        }
    } while (all);
    if (!copied) return;
    vk::MemoryBarrier2 ready{.srcStageMask = Stage::eTransfer, .srcAccessMask = Access::eTransferWrite,
        .dstStageMask = Stage::eVertexInput, .dstAccessMask = Access::eIndexRead | Access::eVertexAttributeRead};
    cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &ready});
}

void Sectors::fade(float dt, bool cut) {
    const float step = cut ? 1.f : dt/fadeSeconds;
    for (uint32_t i = 0; i < chunks.size(); ++i) {
        auto& s = states[i];
        const float target = chunks[i].kind == Base ? float(s.place == Place::Resident) : s.target;
        s.shown = s.shown < target ? std::min(target,s.shown+step) : std::max(target,s.shown-step);
    }
}

void Sectors::stream(vk::CommandBuffer cmd, glm::vec3 eye, float scale, float dt, uint32_t serial, bool cut) {
    if (!active()) return;
    receive(cmd,serial,false);
    rank(eye,scale);
    request(serial,false);
    fade(dt,cut);
}

void Sectors::settle(const GPU& gpu, glm::vec3 eye, float scale, uint32_t serial) {
    if (!active()) return;
    auto cmd = gpu.allocate();
    rank(eye,scale);
    for (;;) {
        request(serial,true);
        if (pieces[oldest].status == Piece::Status::Free) break;
        cmd.reset();
        cmd.begin({.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
        receive(cmd,serial,true);
        cmd.end();
        gpu.queue.submit(vk::SubmitInfo{.commandBufferCount = 1, .pCommandBuffers = &cmd});
        gpu.queue.waitIdle();
    }
    gpu.device->freeCommandBuffers(*gpu.pool,cmd);
    rank(eye,scale);
    fade(0,true);
}

uint32_t Sectors::instance(uint32_t i) const {
    const auto& c = chunks[i];
    const auto& s = states[i];
    // No par, os dois níveis recortam pixels complementares: nunca sobra buraco.
    const bool rest = c.kind == Far;
    const float detail = !rest ? s.shown : s.pair >= 0 ? states[s.pair].shown : s.shown;
    if (detail <= 0) return rest ? opaque : 0;
    if (detail >= 1) return rest ? 0 : opaque;
    const auto level = uint32_t(std::clamp(int(std::lround(detail*256)),1,255));
    return opaque + (rest ? 256 : 0) + level;
}

void Sectors::gather(const Frustum& frustum, Visibility& camera) {
    seen.clear();
    std::vector<Occluder>& walls = camera.walls;
    const size_t first = walls.size();
    for (uint32_t i = 0; i < chunks.size(); ++i) {
        if (states[i].place != Place::Resident || !instance(i)) continue;
        const auto box = chunks[i].box();
        if (box.distance(camera.eye) >= view() || !frustum.sees(box)) continue;
        for (uint32_t b = states[i].batch, end = b+states[i].count; b < end; ++b) {
            const Bounds place{batches[b].center,batches[b].half};
            if (!frustum.sees(place)) continue;
            seen.push_back({i,b});
            if (batches[b].flags & Batch::Occludes && states[i].shown >= 1) camera.add(place,.03f);
        }
    }
    if (walls.size()-first <= wallLimit) return;
    std::nth_element(walls.begin()+first,walls.begin()+first+wallLimit,walls.end(),
        [](const auto& a, const auto& b) { return projected(a) > projected(b); });
    walls.resize(first+wallLimit);
}

void Sectors::cull(Visibility& camera) {
    std::erase_if(seen,[&](const Seen& s) {
        const auto& b = batches[s.batch];
        const bool covered = camera.covers({b.center,b.half});
        if (covered) ++camera.hidden;
        else camera.triangles += (b.end-(s.batch == states[s.chunk].batch ? 0 : batches[s.batch-1].end))/3;
        return covered;
    });
}

void Sectors::bind(vk::CommandBuffer cmd) const {
    cmd.bindVertexBuffers(0,vk::Buffer(buffer->handle),vk::DeviceSize(0));
    cmd.bindIndexBuffer(buffer->handle,0,vk::IndexType::eUint32);
}

void Sectors::emit(vk::CommandBuffer cmd, uint32_t i, uint32_t first, uint32_t last, uint32_t instance) const {
    const auto& s = states[i];
    const uint32_t from = first == s.batch ? 0 : batches[first-1].end;
    constexpr uint32_t words = unit/sizeof(uint32_t);
    cmd.drawIndexed(batches[last-1].end-from,1,uint32_t((s.base+chunks[i].vertices)*words)+from,int32_t(s.base),instance);
}

void Sectors::near(glm::vec3 eye, float within, std::vector<Block>& out) const {
    out.clear();
    for (uint32_t i = 0; i < chunks.size(); ++i) {
        const auto& c = chunks[i];
        const auto& s = states[i];
        if (s.place != Place::Resident) continue;
        const bool simple = simplified(i);
        const bool paired = s.pair >= 0 && states[s.pair].place == Place::Resident;
        if ((c.kind == Near && simple) || (c.kind == Far && !simple && paired)) continue;
        const glm::vec3 gap = glm::max(glm::abs(eye-c.center)-c.half,glm::vec3(0));
        if (glm::length(gap) >= within) continue;
        out.push_back({i,s.base,c.vertices,c.indices});
    }
}

void Sectors::draw(vk::CommandBuffer cmd, bool depth) const {
    if (seen.empty()) return;
    bind(cmd);
    for (size_t k = 0; k < seen.size();) {
        const auto [chunk,first] = seen[k];
        uint32_t last = first+1;
        for (++k; k < seen.size() && seen[k].chunk == chunk && seen[k].batch == last; ++k) ++last;
        const auto code = instance(chunk);
        if (!depth || code == opaque) emit(cmd,chunk,first,last,code);
    }
}

void Sectors::cast(vk::CommandBuffer cmd, const Frustum& frustum, bool simple, float smallest,
                   const Visibility* from) const {
    bool bound = false;
    for (uint32_t i = 0; i < chunks.size(); ++i) {
        const auto& c = chunks[i];
        const auto& s = states[i];
        const auto ready = [&](int other) { return other >= 0 && states[other].place == Place::Resident; };
        if (s.place != Place::Resident || (c.kind == Near && simple) ||
            (c.kind == Far && !simple && ready(s.pair)) || !frustum.sees(c.box())) continue;
        if (!bound) bind(cmd);
        bound = true;
        uint32_t first = 0, last = 0;
        for (uint32_t b = s.batch, end = b+s.count; b < end; ++b) {
            const Bounds place{batches[b].center,batches[b].half};
            if (std::max({place.half.x,place.half.y,place.half.z}) < smallest || !frustum.sees(place) ||
                (from && from->covers(place))) continue;
            if (b != last) {
                if (last > first) emit(cmd,i,first,last,opaque);
                first = b;
            }
            last = b+1;
        }
        if (last > first) emit(cmd,i,first,last,opaque);
    }
}
}
