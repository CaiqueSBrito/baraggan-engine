#pragma once

#include "../render/gpu.hpp"
#include "atlas.hpp"
#include "visibility.hpp"
#include "page_slots.hpp"
#include <array>
#include <atomic>
#include <bit>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <span>
#include <nlohmann/json.hpp>
#include <semaphore>
#include <thread>

namespace venn {
// Memória de vídeo ainda livre no maior heap local, segundo o driver.
inline uint64_t freeVideo(const GPU& gpu) {
    const auto memory = gpu.physical.getMemoryProperties();
    std::array<VmaBudget,VK_MAX_MEMORY_HEAPS> budgets{};
    vmaGetHeapBudgets(gpu.allocator.get(),budgets.data());
    uint64_t bytes = 0;
    for (uint32_t i = 0; i < memory.memoryHeapCount; ++i)
        if ((memory.memoryHeaps[i].flags & vk::MemoryHeapFlagBits::eDeviceLocal) && budgets[i].budget > budgets[i].usage)
            bytes = std::max(bytes,budgets[i].budget-budgets[i].usage);
    return bytes;
}

// Pares BC7 opcionais do pacote, por camada lógica. Nenhum slot é parte de um save.
class HighTextures {
    struct Page { uint32_t id, side; uint64_t offset, bytes; }; // Como no `.texhi`.
    struct Head { char magic[4]; uint32_t count; uint64_t bytes; char digest[128]; };
    static_assert(sizeof(Page) == 24 && sizeof(Head) == 144);
    static constexpr uint32_t empty = UINT32_MAX;
    static constexpr float invisible = 1e10f;
    enum class Status { Idle, Reading, Ready, Failed };
    struct Pool {
        Image color{MemoryKind::SceneTextures}, normal{MemoryKind::SceneTextures};
        PageSlots slots;
        uint32_t count{};
    };
    struct Entry { Page page; std::shared_ptr<AtlasSource> source; };
    std::array<Pool,2> pools;
    std::vector<Entry> entries;
    std::array<std::unique_ptr<Buffer>,2> staging;
    size_t stagingBytes{};
    uint64_t budget{};
    std::counting_semaphore<2> wake{0};
    std::atomic<Status> status{Status::Idle};
    Entry job;          // Só muda com o leitor parado.
    bool stale = false; // A leitura em curso é do conteúdo anterior.
    uint32_t buffer{};
    PageSlots::Ticket ticket{};
    std::jthread reader;

    static size_t tier(uint32_t side) { return side == 4096; }
    static int code(size_t t, uint32_t slot) { return int(1 + 4*t + slot); }
    static float requestDistance(size_t t) { return t ? 20.f : 48.f; }

    // Vagas e área de leitura para as entradas atuais. Verdadeiro: nasceram imagens novas. GPU ociosa.
    bool reserve(const GPU& gpu) {
        const auto properties = gpu.physical.getProperties();
        std::array<uint32_t,2> counts{};
        for (const auto& entry : entries) ++counts[tier(entry.page.side)];
        uint64_t left = budget;
        for (size_t t = 0; t < pools.size(); ++t) left -= std::min<uint64_t>(left,pools[t].count*atlasPairBytes(2048u << t));
        bool created = false;
        size_t largest = stagingBytes;
        for (size_t t = 0; t < pools.size(); ++t) {
            const uint32_t side = 2048u << t;
            const auto bytes = atlasPairBytes(side);
            if (side > properties.limits.maxImageDimension2D) continue;
            auto& pool = pools[t];
            const auto wanted = uint32_t(std::min<uint64_t>({counts[t],t ? 1u : 4u,pool.count+left/bytes}));
            if (wanted <= pool.count) continue;
            left -= (wanted-pool.count)*bytes;
            pool.count = wanted;
            pool.slots = PageSlots(pool.count);
            largest = std::max(largest,bytes);
            constexpr auto usage = Usage::eSampled | Usage::eTransferDst;
            pool.color.create(gpu,{side,side},Format::eBc7SrgbBlock,usage,std::bit_width(side),pool.count,false,1,true);
            pool.normal.create(gpu,{side,side},Format::eBc7UnormBlock,usage,std::bit_width(side),pool.count,false,1,true);
            created = true;
        }
        if (largest > stagingBytes) {
            status.wait(Status::Reading); // O leitor escreve na área antiga.
            if (status.load(std::memory_order_acquire) != Status::Idle) stale = true; // E o lido se vai com ela.
            stagingBytes = largest;
            for (auto& b : staging) {
                b = std::make_unique<Buffer>(MemoryKind::Upload);
                b->create(gpu,stagingBytes,vk::BufferUsageFlagBits::eTransferSrc,
                          VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT|VMA_ALLOCATION_CREATE_MAPPED_BIT);
            }
        }
        if (stagingBytes && !reader.joinable())
            reader = std::jthread([this](std::stop_token stop) {
                for (;;) {
                    wake.acquire();
                    if (stop.stop_requested()) return;
                    const bool read = job.source->read(job.page.offset,staging[buffer]->mapped,job.page.bytes);
                    status.store(read ? Status::Ready : Status::Failed,std::memory_order_release);
                    status.notify_one();
                }
            });
        return created;
    }

public:
    uint32_t uploads{}, evictions{};
    ~HighTextures() {
        if (reader.joinable()) { reader.request_stop(); wake.release(); }
    }
    const Image& color(size_t t) const { return pools[t].color; }
    const Image& normal(size_t t) const { return pools[t].normal; }
    PoolStats usage(size_t t) const { return pools[t].slots.usage(); }
    uint64_t used() const {
        uint64_t bytes = 0;
        for (size_t t = 0; t < pools.size(); ++t)
            for (uint32_t i = 0; i < pools[t].slots.size(); ++i)
                if (pools[t].slots[i] != empty) bytes += atlasPairBytes(2048u << t);
        return bytes;
    }

    void open(const GPU& gpu, const std::filesystem::path& package, uint64_t packageBytes, uint32_t layers) {
        budget = std::min<uint64_t>(96ull<<20,freeVideo(gpu)/8);
        auto path = package;
        path.replace_extension(".texhi");
        std::ifstream file(path,std::ios::binary|std::ios::ate);
        if (!file) return;
        const uint64_t length = uint64_t(file.tellg());
        file.seekg(0);
        Head head{};
        auto manifest = package;
        manifest.replace_extension(".estrutura");
        std::ifstream structure(manifest);
        auto identity = structure ? nlohmann::json::parse(structure,nullptr,false) : nlohmann::json{};
        if (!file.read(reinterpret_cast<char*>(&head),sizeof(head)) || std::string_view(head.magic,4) != "TXH1" ||
            head.bytes != packageBytes || !head.count || head.count > layers || !identity.is_object() ||
            identity.value("package_bytes",uint64_t(0)) != packageBytes ||
            identity.value("package_digest",std::string{}) != std::string_view(head.digest,sizeof(head.digest)))
            throw std::runtime_error("Páginas de alta resolução inválidas ou pertencentes a outro pacote");
        std::vector<Page> pages(head.count);
        if (!file.read(reinterpret_cast<char*>(pages.data()),std::streamsize(pages.size()*sizeof(Page))))
            throw std::runtime_error("Diretório de páginas de alta resolução truncado");
        uint64_t pos = sizeof(Head)+pages.size()*sizeof(Page);
        uint32_t previous = empty;
        for (const auto& page : pages) {
            if (page.id >= layers || (previous != empty && page.id <= previous) ||
                (page.side != 2048 && page.side != 4096) || page.offset != pos ||
                page.bytes != atlasPairBytes(page.side) || pos > length || page.bytes > length-pos)
                throw std::runtime_error("Faixa BC7 de alta resolução inválida");
            pos += page.bytes;
            previous = page.id;
        }
        if (pos != length) throw std::runtime_error("Comprimento inválido das páginas de alta resolução");
        const auto source = std::make_shared<AtlasSource>(std::move(file),0,length);
        entries.reserve(pages.size());
        for (const auto& page : pages) entries.push_back({page,source});
        reserve(gpu);
    }

    // Troca as variantes altas das camadas do bloco; sem variante, a antiga sai. Exige GPU ociosa. Verdadeiro:
    // há imagens novas e os conjuntos de descritores precisam delas.
    bool replace(const GPU& gpu, const AtlasPatch& patch, const std::shared_ptr<AtlasSource>& source) {
        for (const auto& row : patch.rows) {
            std::erase_if(entries,[&](const Entry& entry) { return entry.page.id == row.id; });
            for (auto& pool : pools)
                for (uint32_t i = 0; i < pool.slots.size(); ++i)
                    if (pool.slots[i] == row.id) { pool.slots.reset(i); ++evictions; }
            if (job.page.id == row.id && status.load(std::memory_order_acquire) != Status::Idle) stale = true;
            if (row.high)
                entries.push_back({{row.id,row.high,row.offset+atlasPairBytes(atlasSide),atlasPairBytes(row.high)},source});
        }
        std::array<uint32_t,2> before{pools[0].count,pools[1].count};
        if (!reserve(gpu)) return false;
        auto cmd = gpu.allocate();
        cmd.begin({.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit});
        for (size_t t = 0; t < pools.size(); ++t)
            if (pools[t].count != before[t]) initialize(cmd,pools[t]);
        cmd.end();
        gpu.queue.submit(vk::SubmitInfo{.commandBufferCount = 1, .pCommandBuffers = &cmd});
        gpu.queue.waitIdle();
        gpu.device->freeCommandBuffers(*gpu.pool,cmd);
        return true;
    }

    void initialize(vk::CommandBuffer cmd) const {
        for (const auto& pool : pools) initialize(cmd,pool);
    }

    // `mapped`: linhas da tabela por camada; a coluna y chega zerada.
    template<class Visible>
    void update(vk::CommandBuffer cmd, std::span<glm::ivec4> mapped, glm::vec3 eye, const Visible& visible) {
        if (!reader.joinable()) return;
        std::array<float,atlasLayerLimit> cost;
        cost.fill(invisible);
        const auto map = [&](uint32_t id) -> int& { return mapped[id].y; };
        visible([&](uint32_t id,const Bounds& box) {
            if (id >= atlasLayerLimit) return;
            const auto d = glm::max(glm::abs(box.center-eye)-box.half,glm::vec3(0));
            cost[id] = std::min(cost[id],glm::dot(d,d));
        });
        std::array<uint32_t,2> victim{};
        for (size_t t = 0; t < pools.size(); ++t) {
            auto& pool = pools[t];
            const float keep = requestDistance(t)*1.25f;
            for (uint32_t i = 0; i < pool.slots.size(); ++i) {
                auto id = pool.slots[i];
                if (id != empty && cost[id] > keep*keep) { pool.slots.reset(i); id = empty; ++evictions; }
                if (id == empty) { victim[t] = i; continue; }
                map(id) = code(t,i);
                cost[id] *= .64f;
                const uint32_t old = pool.slots[victim[t]];
                if (old != empty && cost[id] > cost[old]) victim[t] = i;
            }
            if (pool.slots.size() < pool.count && pool.slots[victim[t]] != empty)
                victim[t] = pool.slots.size();
        }
        const Status state = status.load(std::memory_order_acquire);
        if (state == Status::Reading) return;
        if (state == Status::Failed) {
            std::cerr << "Uma página de alta resolução falhou; mantendo o material base.\n";
            if (!std::exchange(stale,false))
                std::erase_if(entries,[&](const Entry& entry) { return entry.page.id == job.page.id; });
            status.store(Status::Idle,std::memory_order_relaxed);
            return;
        }
        const auto useful = [&](const Page& page) {
            if (map(page.id)) return false;
            const auto t = tier(page.side);
            const auto& pool = pools[t];
            if (!pool.count) return false;
            const float range = requestDistance(t);
            const uint32_t old = pool.slots[victim[t]];
            return cost[page.id] < range*range && (old == empty || cost[page.id] < cost[old]);
        };
        if (state == Status::Ready) {
            const auto& page = job.page;
            if (!std::exchange(stale,false) && useful(page)) {
                const auto t = tier(page.side);
                auto& pool = pools[t];
                const auto slot = victim[t];
                const auto old = pool.slots[slot];
                if (ticket.slot != slot || !pool.slots.commit(ticket,page.id)) {
                    status.store(Status::Idle,std::memory_order_relaxed);
                    return;
                }
                auto& b = *staging[buffer];
                check(vmaFlushAllocation(b.allocator,b.memory,0,page.bytes));
                const vk::Extent2D extent{page.side,page.side};
                uploadBlocks(cmd,pool.color,b.handle,0,extent,slot,1);
                uploadBlocks(cmd,pool.normal,b.handle,page.bytes/2,extent,slot,1);
                if (old != empty) { map(old) = 0; ++evictions; }
                map(page.id) = code(t,slot);
                ++uploads;
                buffer ^= 1;
            }
            status.store(Status::Idle,std::memory_order_relaxed);
            return;
        }
        const Entry* best = nullptr;
        for (const auto& entry : entries)
            if (useful(entry.page) && (!best || cost[entry.page.id] < cost[best->page.id])) best = &entry;
        if (best) {
            job = *best;
            ticket = pools[tier(job.page.side)].slots.request(victim[tier(job.page.side)]);
            status.store(Status::Reading,std::memory_order_relaxed);
            wake.release();
        }
    }

private:
    static void initialize(vk::CommandBuffer cmd, const Pool& pool) {
        for (const Image* image : {&pool.color,&pool.normal}) {
            if (!image->handle) continue;
            transition(cmd,image->handle,image->range,Layout::eUndefined,Layout::eShaderReadOnlyOptimal,
                       Stage::eNone,{},Stage::eFragmentShader,Access::eShaderSampledRead);
        }
    }
};
}
