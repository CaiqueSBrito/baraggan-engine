#pragma once

#include "atlas.hpp"
#include "finishes.hpp"
#include "high_textures.hpp"
#include <cfloat>
#include <span>

namespace venn {
// Residência do atlas de casa. O ID lógico não muda; a vaga física, sim, e a tabela na GPU traduz um no outro.
// As camadas até `resident` ficam inteiras na GPU; as demais têm uma miniatura permanente e disputam as vagas.
struct TextureStream {
    static constexpr uint32_t least = 32, most = 96;
    static constexpr vk::Extent2D pageSize{atlasSide,atlasSide}, smallSize{thumbnailSide,thumbnailSide};
    static constexpr size_t pairBytes = atlasPairBytes(atlasSide);
    static constexpr size_t smallBytes = chainBytes(thumbnailSide,thumbnailSide);
    static constexpr uint32_t tableEntries = atlasLayerLimit+soilRegionLimit;

    struct Layer {
        std::shared_ptr<AtlasSource> source; // Nulo: residente original, já na GPU.
        uint64_t offset{};                   // Par 1024 dentro de `source`.
        AtlasDigest digest{};                // Zero: original do pacote.
        uint32_t detail{};                   // Como AtlasRow::detail.
    };

    std::array<Buffer,2> staging{Buffer(MemoryKind::Upload),Buffer(MemoryKind::Upload)};
    // Uma linha por ID lógico (x: camada residente ou -(miniatura+1); y: alta; z: auxiliar+1) e as regiões de solo.
    Buffer table{MemoryKind::Other};
    std::vector<uint32_t> slots; // Página em cada vaga; zero é vaga livre.
    std::vector<Layer> layers;   // Por ID lógico.
    uint32_t resident{}, uploads{}, evictions{};

    ~TextureStream() {
        if (reader.joinable()) {
            reader.request_stop();
            wake.release();
        }
    }

    // Vagas para as páginas que o pacote pode pedir, até `most` e um oitavo do vídeo livre.
    static uint32_t capacity(const GPU& gpu, uint32_t streamed) {
        const auto room = uint32_t(std::min<uint64_t>(freeVideo(gpu)/8/pairBytes,most));
        return std::min(streamed,std::max(least,room));
    }

    uint32_t total() const { return uint32_t(layers.size()); }
    // Linhas das camadas: HighTextures escreve a coluna y antes de `publish`.
    std::span<glm::ivec4> rows() { return {entries.data(),atlasLayerLimit}; }

    // `base` tem os pares das camadas [first,count), na ordem. O leitor começa parado.
    void open(const GPU& gpu, std::shared_ptr<AtlasSource> base, uint32_t first, uint32_t count) {
        resident = first;
        layers.assign(count,{});
        for (uint32_t i = first; i < count; ++i) layers[i] = {base,(i-first)*pairBytes};
        entries.assign(tableEntries,glm::ivec4(0));
        sent.assign(atlasLayerLimit,glm::ivec4(INT32_MIN));
        for (uint32_t i = 0; i < count; ++i) entries[i] = entry(i);
        table.create(gpu,tableEntries*sizeof(glm::ivec4),
                     vk::BufferUsageFlagBits::eStorageBuffer | vk::BufferUsageFlagBits::eTransferDst);
        for (auto& b : staging)
            b.create(gpu,pairBytes,vk::BufferUsageFlagBits::eTransferSrc,
                     VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);
        reader = std::jthread([this](std::stop_token stop) {
            for (;;) {
                wake.acquire();
                if (stop.stop_requested()) return;
                const bool read = job.source->read(job.offset,staging[buffer].mapped,pairBytes);
                status.store(read ? Status::Ready : Status::Failed,std::memory_order_release);
            }
        });
    }

    // Miniaturas das camadas sob demanda; `count` pode reservar lugar para as que ainda vão surgir.
    static void createSmall(const GPU& gpu, Image& color, Image& normal, uint32_t count) {
        constexpr auto usage = Usage::eSampled | Usage::eTransferDst;
        color.create(gpu,smallSize,Format::eBc7SrgbBlock,usage,std::bit_width(thumbnailSide),count,false,1,true);
        normal.create(gpu,smallSize,Format::eBc7UnormBlock,usage,std::bit_width(thumbnailSide),count,false,1,true);
    }

    // Camadas novas e substituídas, já conferidas por parseAtlas. Exige GPU ociosa. Verdadeiro: as miniaturas
    // são outra imagem e os conjuntos de descritores precisam dela.
    bool patch(const GPU& gpu, const AtlasPatch& next, const std::shared_ptr<AtlasSource>& source,
               const Image& color, const Image& normal, Image& smallColor, Image& smallNormal) {
        const uint32_t before = total(), count = std::max(before,next.total);
        const bool grow = count-resident > smallColor.range.layerCount;
        layers.resize(count);
        constexpr uint32_t batch = 8;
        Buffer upload{MemoryKind::Upload};
        upload.create(gpu,batch*pairBytes,vk::BufferUsageFlagBits::eTransferSrc,
                      VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);
        auto cmd = gpu.allocate();
        uint32_t used = 0;
        const auto begin = [&] { cmd.begin({.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit}); };
        const auto submit = [&] {
            check(vmaFlushAllocation(upload.allocator,upload.memory,0,VK_WHOLE_SIZE));
            cmd.end();
            gpu.queue.submit(vk::SubmitInfo{.commandBufferCount = 1, .pCommandBuffers = &cmd});
            gpu.queue.waitIdle();
            used = 0;
        };
        // Deslocamento de um par livre na área de troca.
        const auto room = [&] {
            if (used == batch) {
                submit();
                begin();
            }
            return size_t(used++)*pairBytes;
        };
        const auto read = [&](AtlasSource& from, uint64_t at, size_t to, size_t bytes) {
            if (!from.read(at,static_cast<std::byte*>(upload.mapped)+to,bytes))
                throw std::runtime_error("Falha lendo textura do atlas");
        };
        // `color`/`normal` apontam os começos das duas cadeias de miniatura dentro da área de troca.
        const auto thumbnail = [&](uint32_t id, size_t colorAt, size_t normalAt) {
            uploadBlocks(cmd,smallColor,upload.handle,colorAt,smallSize,id-resident,1);
            uploadBlocks(cmd,smallNormal,upload.handle,normalAt,smallSize,id-resident,1);
        };
        begin();
        if (grow) {
            createSmall(gpu,smallColor,smallNormal,
                        std::min((count-resident+31)/32*32,atlasLayerLimit-resident));
            for (const Image* image : {&smallColor,&smallNormal})
                transition(cmd,image->handle,image->range,Layout::eUndefined,Layout::eShaderReadOnlyOptimal,
                           Stage::eNone,{},Stage::eFragmentShader,Access::eShaderSampledRead);
            for (uint32_t id = resident; id < before; ++id) {
                const size_t at = room();
                const auto& layer = layers[id];
                read(*layer.source,layer.offset+pairBytes/2-smallBytes,at,smallBytes);
                read(*layer.source,layer.offset+pairBytes-smallBytes,at+smallBytes,smallBytes);
                thumbnail(id,at,at+smallBytes);
            }
        }
        for (const auto& row : next.rows) {
            auto& layer = layers[row.id];
            layer.detail = row.detail;
            if (row.digest != AtlasDigest{} && row.digest == layer.digest) continue;
            layer = {source,row.offset,row.digest,row.detail};
            // A leitura em curso desta camada é do conteúdo anterior.
            if (row.id == pending && status.load(std::memory_order_acquire) != Status::Idle) stale = true;
            const auto slot = std::ranges::find(slots,row.id);
            const bool streamed = row.id >= resident;
            const size_t at = room();
            read(*source,row.offset,at,pairBytes);
            if (streamed) thumbnail(row.id,at+pairBytes/2-smallBytes,at+pairBytes-smallBytes);
            // A residente e a que ocupa uma vaga trocam no lugar, sem passar pela miniatura.
            if (!streamed || slot != slots.end()) {
                const uint32_t to = streamed ? resident+uint32_t(slot-slots.begin()) : row.id;
                uploadBlocks(cmd,color,upload.handle,at,pageSize,to,1);
                uploadBlocks(cmd,normal,upload.handle,at+pairBytes/2,pageSize,to,1);
            }
        }
        for (uint32_t i = 0; i < count; ++i) entries[i] = entry(i);
        for (size_t i = 0; i < slots.size(); ++i)
            if (slots[i]) entries[slots[i]].x = int(resident+i);
        publish(cmd);
        submit();
        gpu.device->freeCommandBuffers(*gpu.pool,cmd);
        return grow;
    }

    // Linhas das regiões de solo, depois das camadas; substitui o conjunto. Só CPU.
    void regions(std::span<const glm::ivec4> next) {
        if (next.size() > soilRegionLimit) throw std::runtime_error("Regiões de solo além do limite da tabela");
        dirtyRegions = std::max(dirtyRegions,std::max(regionCount,uint32_t(next.size())));
        regionCount = uint32_t(next.size());
        const auto at = entries.begin()+atlasLayerLimit;
        std::fill(std::ranges::copy(next,at).out,at+dirtyRegions,glm::ivec4(0));
    }

    // Grava na GPU o que mudou na tabela. Fora de um passe.
    void publish(vk::CommandBuffer cmd) {
        size_t first = 0, last = total();
        while (first < last && entries[first] == sent[first]) ++first;
        while (last > first && entries[last-1] == sent[last-1]) --last;
        if (first == last && !dirtyRegions && primed) return;
        constexpr auto shaders = Stage::eFragmentShader | Stage::eComputeShader;
        const auto order = [&](vk::PipelineStageFlags2 from, vk::AccessFlags2 written,
                               vk::PipelineStageFlags2 to, vk::AccessFlags2 next) {
            vk::MemoryBarrier2 barrier{.srcStageMask = from, .srcAccessMask = written,
                                       .dstStageMask = to, .dstAccessMask = next};
            cmd.pipelineBarrier2({.memoryBarrierCount = 1, .pMemoryBarriers = &barrier});
        };
        order(shaders,{},Stage::eTransfer,Access::eTransferWrite);
        if (!primed) {
            cmd.fillBuffer(table.handle,0,VK_WHOLE_SIZE,0);
            order(Stage::eTransfer,Access::eTransferWrite,Stage::eTransfer,Access::eTransferWrite);
            primed = true;
        }
        const auto write = [&](size_t from, size_t to) {
            constexpr size_t most = 65536/sizeof(glm::ivec4); // Teto de vkCmdUpdateBuffer.
            for (size_t at = from; at < to; at += most)
                cmd.updateBuffer(table.handle,at*sizeof(glm::ivec4),std::min(most,to-at)*sizeof(glm::ivec4),
                                 entries.data()+at);
        };
        write(first,last);
        std::copy(entries.begin()+first,entries.begin()+last,sent.begin()+first);
        write(atlasLayerLimit,atlasLayerLimit+dirtyRegions);
        dirtyRegions = 0;
        order(Stage::eTransfer,Access::eTransferWrite,shaders,Access::eShaderStorageRead);
    }

    // `visible` chama a função recebida com a camada e a caixa de cada lote à vista. Não publica a tabela.
    template<class Visible>
    void update(vk::CommandBuffer cmd, const FinishData& finish, glm::vec3 eye, const Image& color,
                const Image& normal, Visible&& visible) {
        const uint32_t count = total();
        constexpr float absent = 1e10f;
        cost.assign(count,absent);
        for (uint32_t i = 0; i < count; ++i) entries[i] = entry(i);
        const auto request = [&](uint32_t layer, float away) {
            if (layer >= count) return;
            uint32_t source = layer;
            if (layer >= 6 && layer < std::size(finish.materials) && finish.flags.x > 0) {
                const auto& material = finish.materials[layer];
                if (material.params.w > 0.f && material.tint.w != 0.f) {
                    const int selected = int(std::lround(std::abs(material.tint.w))) - 1;
                    if (selected >= 0 && selected < int(count)) source = uint32_t(selected);
                }
            }
            if (source >= resident) cost[source] = std::min(cost[source],away);
        };
        visible([&](uint32_t layer, const Bounds& box) {
            const auto d = glm::max(glm::abs(box.center-eye)-box.half,glm::vec3(0));
            const float away = glm::dot(d,d);
            request(layer,away);
            // Páginas declaradas pela própria camada, só de perto, como as que o lote pede.
            if (layer < count && away <= 64.f)
                for (uint32_t i = 0, first = layers[layer].detail & 0xffffu; i < layers[layer].detail >> 16; ++i)
                    request(first+i,away);
        });
        // Margem de troca: em movimento, não alternar texturas de móveis quase equidistantes.
        // Parado, vale só a ordem por distância e número: o conjunto não depende do caminho.
        const float slack = eye == seen ? 1.f : .8f;
        seen = eye;
        const auto before = [&](uint32_t a, uint32_t b) { return cost[a] < cost[b] || (cost[a] < absent && cost[a] == cost[b] && a < b); };
        const auto page = [&](uint32_t i) -> int& { return entries[i].x; };
        uint32_t victim = 0;
        for (uint32_t i = 0; i < slots.size(); ++i) {
            auto id = slots[i];
            if (!id) { victim = i; continue; }
            page(id) = int(resident+i);
            if (cost[id] < absent) cost[id] *= slack;
            if (slots[victim] && before(slots[victim],id)) victim = i;
        }
        auto state = status.load(std::memory_order_acquire);
        if (state == Status::Failed) throw std::runtime_error("Falha lendo página do atlas");
        if (state == Status::Reading || slots.empty()) return;
        auto& old = slots[victim];
        if (state == Status::Ready) {
            if (!std::exchange(stale,false) && before(pending,old)) {
                auto& b = staging[buffer];
                check(vmaFlushAllocation(b.allocator,b.memory,0,pairBytes));
                uploadBlocks(cmd,color,b.handle,0,pageSize,resident+victim,1);
                uploadBlocks(cmd,normal,b.handle,pairBytes/2,pageSize,resident+victim,1);
                if (old) {
                    page(old) = int(resident)-int(old)-1;
                    ++evictions;
                }
                old = pending;
                page(old) = int(resident+victim);
                ++uploads;
                // No máximo um envio por quadro. Com dois quadros em voo,
                // a cerca já liberou o outro buffer antes da próxima leitura.
                buffer ^= 1;
            }
            status.store(Status::Idle,std::memory_order_relaxed);
            return;
        }
        uint32_t best = count;
        for (uint32_t i = resident; i < count; ++i)
            if (page(i) < 0 && cost[i] < absent && (best == count || before(i,best))) best = i;
        if (best < count && before(best,old)) {
            pending = best;
            job = {layers[best].source,layers[best].offset};
            status.store(Status::Reading,std::memory_order_relaxed);
            wake.release();
        }
    }

private:
    enum class Status { Idle, Reading, Ready, Failed };
    struct Job { std::shared_ptr<AtlasSource> source; uint64_t offset{}; };

    // Sem vaga: a própria camada residente ou a miniatura.
    glm::ivec4 entry(uint32_t i) const {
        const uint32_t first = layers[i].detail & 0xffffu;
        return {i < resident ? int(i) : int(resident)-int(i)-1, 0, first ? int(first+1) : 0, 0};
    }

    std::vector<glm::ivec4> entries, sent; // `sent`: o que a GPU tem nas linhas das camadas.
    std::vector<float> cost;
    glm::vec3 seen{FLT_MAX};               // Olho do último pedido.
    uint32_t regionCount{}, dirtyRegions{};
    uint32_t pending{}, buffer{};
    bool primed = false, stale = false;
    Job job;                               // Só muda com o leitor parado.
    std::counting_semaphore<2> wake{0};
    std::atomic<Status> status{Status::Idle};
    std::jthread reader;
};
}
