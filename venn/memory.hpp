#pragma once
#include <vk_mem_alloc.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>

namespace venn {
enum class MemoryKind {
    SceneTextures, CharacterTextures, Geometry, CharacterGeometry, Destruction, Shadows, Lighting,
    Targets, Feeds, Interface, Upload, Other, Count
};

// Livro-caixa das alocações do VMA. Só muda ao criar ou destruir recursos; o quadro comum não paga nada.
// O pico é exato porque cada alocação o atualiza, inclusive as que nascem e morrem dentro de um quadro.
struct MemoryLedger {
    struct Row {
        uint64_t local{}, mapped{}, system{}; // mapped: parte de local que a CPU enxerga.
        uint64_t localPeak{}, systemPeak{}, atPeak{}; // atPeak: residência local no instante do pico total.
    };
    std::array<Row, size_t(MemoryKind::Count)> rows{};
    uint64_t local{}, localPeak{}, system{}, systemPeak{};
    uint64_t reserved{}, reservedPeak{}, reservedSystem{}; // Blocos pedidos ao driver, com o espaço livre deles.
    VkPhysicalDeviceMemoryProperties types{};
    std::optional<MemoryKind> scope; // Enquanto definido, tem prioridade sobre a classe do recurso.

    bool has(uint32_t type, VkMemoryPropertyFlags flag) const { return types.memoryTypes[type].propertyFlags & flag; }

    void add(MemoryKind kind, uint32_t type, uint64_t bytes) {
        auto& row = rows[size_t(kind)];
        if (!has(type,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
            row.systemPeak = std::max(row.systemPeak, row.system += bytes);
            systemPeak = std::max(systemPeak, system += bytes);
            return;
        }
        if (has(type,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) row.mapped += bytes;
        row.localPeak = std::max(row.localPeak, row.local += bytes);
        if ((local += bytes) <= localPeak) return;
        localPeak = local;
        for (auto& r : rows) r.atPeak = r.local;
    }
    void remove(MemoryKind kind, uint32_t type, uint64_t bytes) {
        auto& row = rows[size_t(kind)];
        if (!has(type,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
            row.system -= bytes;
            system -= bytes;
            return;
        }
        if (has(type,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) row.mapped -= bytes;
        row.local -= bytes;
        local -= bytes;
    }

    static void VKAPI_PTR blockAllocated(VmaAllocator, uint32_t type, VkDeviceMemory, VkDeviceSize bytes, void* self) {
        auto& m = *static_cast<MemoryLedger*>(self);
        if (m.has(type,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) m.reservedPeak = std::max(m.reservedPeak, m.reserved += bytes);
        else m.reservedSystem += bytes;
    }
    static void VKAPI_PTR blockFreed(VmaAllocator, uint32_t type, VkDeviceMemory, VkDeviceSize bytes, void* self) {
        auto& m = *static_cast<MemoryLedger*>(self);
        (m.has(type,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) ? m.reserved : m.reservedSystem) -= bytes;
    }
};

// Conta tudo o que for alocado no escopo em uma só classe.
struct MemoryScope {
    MemoryLedger& ledger;
    MemoryScope(MemoryLedger& target, MemoryKind kind) : ledger(target) { ledger.scope = kind; }
    MemoryScope(const MemoryScope&) = delete;
    ~MemoryScope() { ledger.scope.reset(); }
};

// Lançamento de um recurso, desfeito quando ele devolve a memória.
struct MemoryCharge {
    MemoryKind kind;
    MemoryKind sharedKind = MemoryKind::Other;
    uint32_t shared = 0, parts = 1; // Fração das camadas que pertence a sharedKind.
    MemoryLedger* ledger{};
    uint32_t type{};
    uint64_t bytes{}, sharedBytes{};

    void take(MemoryLedger& target, const VmaAllocationInfo& allocation) {
        ledger = &target;
        if (target.scope) kind = *target.scope;
        type = allocation.memoryType;
        sharedBytes = allocation.size * shared / parts;
        bytes = allocation.size - sharedBytes;
        ledger->add(kind,type,bytes);
        if (sharedBytes) ledger->add(sharedKind,type,sharedBytes);
    }
    void release() {
        ledger->remove(kind,type,bytes);
        if (sharedBytes) ledger->remove(sharedKind,type,sharedBytes);
    }
};

struct MemoryDriver {
    bool budget; // Sem VK_EXT_memory_budget, uso e orçamento são estimativas do VMA.
    uint64_t usage, usagePeak, budgetLow;
    uint64_t swapchain, interface; // Alocações conhecidas que não passam pelo VMA.
};
void printMemory(const MemoryLedger& ledger, VmaAllocator allocator, const MemoryDriver& driver);
}
