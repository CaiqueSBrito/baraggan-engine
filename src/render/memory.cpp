#include "memory.hpp"
#ifdef _WIN32
#include "../platform/windows_api.hpp"
#include <psapi.h>
#endif
#include <cinttypes>
#include <cstdio>

namespace venn {
void printMemory(const MemoryLedger& m, VmaAllocator allocator, const MemoryDriver& driver) {
    constexpr const char* names[] = {
        "Texturas da cena", "Texturas dos personagens", "Geometria", "Geometria deformada dos personagens",
        "Geometria de destruição", "Sombras", "Iluminação e reflexos", "Alvos e histórico", "Feeds de câmera",
        "Interface", "Reflexos por raios", "Uniformes e preparo", "Outros"};
    static_assert(std::size(names) == size_t(MemoryKind::Count));
    auto mib = [](auto bytes) { return double(bytes) / 1048576.; };
    uint64_t local = 0, mapped = 0, system = 0, atPeak = 0;
    for (size_t i = 0; i < m.rows.size(); ++i) {
        const auto& r = m.rows[i];
        std::printf("Memória | %s: VRAM %.2f MiB (visível à CPU %.2f) | pico %.2f | no pico total %.2f | "
                    "sistema %.2f | pico no sistema %.2f\n", names[i], mib(r.local), mib(r.mapped), mib(r.localPeak),
                    mib(r.atPeak), mib(r.system), mib(r.systemPeak));
        local += r.local;
        mapped += r.mapped;
        system += r.system;
        atPeak += r.atPeak;
    }
    VmaBudget heaps[VK_MAX_MEMORY_HEAPS];
    vmaGetHeapBudgets(allocator,heaps);
    int64_t localVma = 0, systemVma = 0;
    for (uint32_t i = 0; i < m.types.memoryHeapCount; ++i)
        (m.types.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT ? localVma : systemVma) +=
            int64_t(heaps[i].statistics.allocationBytes);
    std::printf("Memória | soma das classes: VRAM %.2f MiB (visível à CPU %.2f) | no pico %.2f de %.2f | sistema %.2f | "
                "pico no sistema %.2f | resíduo contra o VMA: VRAM %" PRId64 " bytes, sistema %" PRId64 " bytes\n",
                mib(local), mib(mapped), mib(atPeak), mib(m.localPeak), mib(system), mib(m.systemPeak),
                localVma-int64_t(local), systemVma-int64_t(system));
    std::printf("Memória | blocos do VMA na VRAM: %.2f MiB (livre dentro deles %.2f) | pico %.2f | blocos no sistema %.2f\n",
                mib(m.reserved), mib(m.reserved-m.local), mib(m.reservedPeak), mib(m.reservedSystem));
    std::printf("Memória | driver%s: uso do processo %.2f MiB | maior uso amostrado %.2f | menor orçamento %.2f | "
                "fora do VMA %.2f (apresentação ~%.2f, fonte do ImGui ~%.2f)\n",
                driver.budget ? "" : " (estimado)", mib(driver.usage), mib(driver.usagePeak), mib(driver.budgetLow),
                mib(int64_t(driver.usage)-int64_t(m.reserved)), mib(driver.swapchain), mib(driver.interface));

#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS process{};
    MEMORYSTATUSEX ram{sizeof(ram)};
    if (GetProcessMemoryInfo(GetCurrentProcess(),&process,sizeof(process)) && GlobalMemoryStatusEx(&ram))
        std::printf("Memória | RAM do processo: RSS %.1f MiB | pico %.1f | sistema: disponível %.1f MiB\n",
                    mib(process.WorkingSetSize), mib(process.PeakWorkingSetSize), mib(ram.ullAvailPhys));
#else
    // Uma chave ausente fica em zero; os valores do /proc estão em KiB.
    auto read = [](const char* path, auto&... field) {
        auto file = std::fopen(path,"r");
        if (!file) return;
        char line[256];
        while (std::fgets(line,sizeof(line),file)) (std::sscanf(line,field.format,&field.kib), ...);
        std::fclose(file);
    };
    struct Field { const char* format; unsigned long kib = 0; };
    Field rss{"VmRSS: %lu"}, peak{"VmHWM: %lu"}, anonymous{"RssAnon: %lu"}, swapped{"VmSwap: %lu"};
    Field available{"MemAvailable: %lu"}, swap{"SwapTotal: %lu"}, swapFree{"SwapFree: %lu"};
    read("/proc/self/status",rss,peak,anonymous,swapped);
    read("/proc/meminfo",available,swap,swapFree);
    std::printf("Memória | RAM do processo: RSS %.1f MiB (anônima %.1f) | pico %.1f | em swap %.1f | "
                "sistema: disponível %.1f, swap em uso %.1f\n", rss.kib/1024., anonymous.kib/1024., peak.kib/1024.,
                swapped.kib/1024., available.kib/1024., (swap.kib-swapFree.kib)/1024.);
#endif
}
}
