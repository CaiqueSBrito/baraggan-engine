#pragma once

#include <bitset>
#include <cstddef>

namespace venn {

// Luzes de um mapa. Quantas o quadro desenha de uma vez está em ScreenLights.
constexpr std::size_t maxLights = 4096;
using LightMask = std::bitset<maxLights>; // Um bit por luz.
inline LightMask lightBit(std::size_t light) { return LightMask().set(light); }

} // namespace venn
