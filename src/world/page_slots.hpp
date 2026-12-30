#pragma once
#include "../platform/pool_stats.hpp"
#include <array>
#include <cstdint>

namespace venn {
// As camadas físicas já existem. O leitor assíncrono não é dono da vaga solicitada.
class PageSlots {
public:
    static constexpr std::uint32_t empty = UINT32_MAX;
    struct Ticket { std::uint32_t slot{}; std::uint64_t generation{}; };
    explicit PageSlots(std::uint32_t limit = 0) : stats{0,0,limit < slots.size() ? limit : slots.size()} {}
    PoolStats usage() const { return stats; }
    std::uint32_t size() const { return std::uint32_t(stats.capacity); }
    std::uint32_t operator[](std::uint32_t i) const { return slots[i].page; }
    Ticket request(std::uint32_t i) const { return {i,i < stats.limit ? slots[i].generation : 0}; }
    void reset(std::uint32_t i) {
        if (slots[i].page == empty) return;
        slots[i].page = empty;
        ++slots[i].generation;
        --stats.active;
        ++stats.resets;
    }
    bool commit(Ticket ticket, std::uint32_t page) {
        const auto i = ticket.slot;
        if (i >= stats.limit || i > size() || slots[i].generation != ticket.generation) {
            ++stats.stale;
            return false;
        }
        for (std::uint32_t j = 0; j < size(); ++j) if (slots[j].page == page) return false;
        if (i == size()) {
            ++stats.capacity;
            ++stats.expansions;
        } else if (slots[i].page != empty) {
            ++stats.saturated;
            reset(i);
        }
        slots[i].page = page;
        ++slots[i].generation;
        ++stats.active;
        return true;
    }
private:
    struct Slot { std::uint32_t page = empty; std::uint64_t generation{}; };
    std::array<Slot,4> slots{};
    PoolStats stats;
};
}
