#pragma once
#include <cstddef>
#include <cstdint>

namespace venn {
struct PoolStats {
    std::size_t active{}, capacity{}, limit{};
    std::uint64_t expansions{}, resets{}, saturated{}, stale{};
};
}
