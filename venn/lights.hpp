#pragma once

#include <cstddef>
#include <cstdint>

namespace venn {

// Teto de luzes de um pacote, repetido em light.slang e em neighborhood.py.
constexpr std::size_t maxLights = 64;
using LightMask = std::uint64_t; // Um bit por luz.
static_assert(maxLights <= sizeof(LightMask)*8);
constexpr LightMask lightBit(std::size_t light) { return LightMask(1) << light; }

} // namespace venn
