#pragma once
#include "gpu.hpp"
#include "../platform/parallel.hpp"
#include "../world/visibility.hpp"
#include "../../scene/vertex.hpp"
#include <array>
#include <cstring>
#include <limits>
#include <mutex>
#include <span>
#include <stdexcept>
#include <vector>

namespace venn {
// Até onde, em metros, quem se move na rua faz sombra.
constexpr float movingShadow = 60.f;

// Malha que muda fora da casa pronta: corpos deformados na GPU, entulho e paredes partidas.
// Cada corpo tem a própria caixa: uma sombra só redesenha quem ela alcança.
struct WorldMesh {
    enum Band : size_t { Opaque, Cutout, Loose, Bands }; // Loose: recorte que não projeta sombra.
    struct Part {
        std::array<uint32_t,Bands> first{}, count{};
        Bounds bounds{};
        std::array<uint32_t,Bands> unseen{}; // No fim de cada faixa: o que a câmera do próprio corpo não vê.
        bool own{};                          // Só a câmera do próprio corpo vê.
    };
    Buffer buffer;             // Índices em `offset`; na malha enviada pronta, os vértices vêm antes.
    vk::Buffer vertices;       // Onde estão os vértices: `buffer` ou a saída de Deform.
    size_t capacity{};
    vk::DeviceSize offset{};
    std::vector<Part> parts;

    // Os índices ficam em faixas, e cada faixa traz os corpos na mesma ordem. Devolve o total.
    uint32_t order() {
        uint32_t next = 0;
        for (size_t band = 0; band < Bands; ++band)
            for (auto& part : parts) {
                part.first[band] = next;
                next += part.count[band];
            }
        return next;
    }

    // Faixas de uma malha de um corpo só, com os índices já na ordem delas.
    // Busca binária O(log N) evita varrer centenas de milhares de triângulos.
    static std::array<uint32_t,Bands> bands(std::span<const Vertex> vertices, std::span<const uint32_t> indices) {
        const size_t tris = indices.size()/3;
        auto lampAt = [&](size_t t) { return vertices[indices[3*t]].lamp; };
        auto cutout = [&](size_t t) { return ((lampAt(t) >> 8u) & 0xFFu) > 0u; };
        auto shadowless = [&](size_t t) { return ((lampAt(t) >> 16u) & 0xFFu) == 0u; };
        auto first = [](size_t lo, size_t hi, auto test) {
            while (lo < hi) {
                const size_t mid = (lo+hi)/2;
                if (test(mid)) hi = mid;
                else lo = mid+1;
            }
            return lo;
        };
        if (!tris || !cutout(tris-1)) return {uint32_t(indices.size()),0,0};
        const size_t firstCutout = first(0,tris,cutout), firstLoose = first(firstCutout,tris,shadowless);
        // Valida fronteiras para não aceitar partição silenciosamente fora de ordem.
        if ((firstCutout > 0 && cutout(firstCutout-1)) || (firstLoose > firstCutout && shadowless(firstLoose-1)) ||
            (firstLoose < tris && !shadowless(firstLoose)))
            throw std::runtime_error("Índices cutout fora de ordem em WorldMesh::upload");
        return {uint32_t(firstCutout*3),uint32_t((firstLoose-firstCutout)*3),uint32_t((tris-firstLoose)*3)};
    }

    // Envia uma malha pronta, de um corpo só.
    void upload(const GPU& gpu, std::span<const Vertex> source, std::span<const uint32_t> indices,
                size_t maxVertices, size_t maxIndices, glm::vec3 base = {}) {
        parts.clear();
        if (indices.empty()) return;
        parts.push_back({{},bands(source,indices)});
        order();
        if (!buffer.handle) {
            capacity = maxVertices*sizeof(Vertex)+maxIndices*sizeof(uint32_t);
            buffer.create(gpu,capacity,vk::BufferUsageFlagBits::eVertexBuffer | vk::BufferUsageFlagBits::eIndexBuffer,
                          VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);
            vertices = buffer.handle;
        }
        offset = source.size_bytes();
        const auto bytes = offset+indices.size_bytes();
        if (bytes > capacity || source.empty()) throw std::runtime_error("Malha dinâmica incompatível");
        auto* dest = static_cast<std::byte*>(buffer.mapped);
        glm::vec3 low(std::numeric_limits<float>::max()), high(std::numeric_limits<float>::lowest());
        std::mutex merging;
        const bool shifted = base != glm::vec3{};
        frameWorkers().run(source.size(),8192,[&](size_t begin, size_t end) {
            if (shifted) {
                for (size_t i = begin; i < end; ++i) {
                    Vertex moved = source[i];
                    moved.position += base;
                    std::memcpy(dest+i*sizeof(Vertex),&moved,sizeof(Vertex));
                }
            } else {
                std::memcpy(dest+begin*sizeof(Vertex),source.data()+begin,(end-begin)*sizeof(Vertex));
            }
            auto from = source[begin].position, to = from;
            for (const auto& v : source.subspan(begin,end-begin)) {
                from = glm::min(from,v.position);
                to = glm::max(to,v.position);
            }
            std::scoped_lock lock(merging);
            low = glm::min(low,from);
            high = glm::max(high,to);
        });
        frameWorkers().run(indices.size(),131072,[&](size_t begin, size_t end) {
            std::memcpy(dest+offset+begin*sizeof(uint32_t),indices.data()+begin,(end-begin)*sizeof(uint32_t));
        });
        check(vmaFlushAllocation(buffer.allocator,buffer.memory,0,bytes));
        parts.front().bounds = {(low+high)*.5f+base,(high-low)*.5f};
    }

    // Desenha as faixas [low, high) dos corpos dentro da visão e não cobertas pelas paredes
    // de `from`, unindo os trechos vizinhos. `own` tira o que a câmera do próprio corpo não vê.
    // Devolve quantos índices desenhou.
    // Com `within`, só os corpos cujo centro está nessa caixa.
    uint32_t draw(vk::CommandBuffer cmd, uint32_t instance, size_t low, size_t high,
                  const Frustum& frustum, const Visibility* from, bool own = false,
                  const glm::vec3* near = nullptr, const Bounds* within = nullptr) const {
        uint32_t start = 0, end = 0, drawn = 0;
        bool mine = false; // O trecho em curso é do modelo de vista, que vai com a instância seguinte.
        auto flush = [&] {
            if (end == start) return;
            if (!drawn) {
                cmd.bindVertexBuffers(0,vertices,vk::DeviceSize(0));
                cmd.bindIndexBuffer(buffer.handle,offset,vk::IndexType::eUint32);
            }
            cmd.drawIndexed(end-start,1,start,0,instance+mine);
            drawn += end-start;
        };
        for (size_t band = low; band < high; ++band)
            for (const auto& part : parts) {
                const uint32_t count = own ? part.count[band]-part.unseen[band] : part.own ? 0 : part.count[band];
                if (!count || !frustum.sees(part.bounds) || (from && from->covers(part.bounds)) ||
                    (near && glm::distance(part.bounds.center,*near) > movingShadow) ||
                    (within && glm::any(glm::greaterThan(glm::abs(part.bounds.center-within->center),within->half)))) continue;
                if (part.first[band] != end || part.own != mine) {
                    flush();
                    start = part.first[band];
                    mine = part.own;
                }
                end = part.first[band]+count;
            }
        flush();
        return drawn;
    }
};
}
