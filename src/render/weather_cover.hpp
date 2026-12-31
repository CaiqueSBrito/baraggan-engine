#pragma once

#include "../world/room_geometry.hpp"
#include "../world/nearby.hpp"
#include <algorithm>
#include <bit>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace venn {
class WeatherCover {
public:
    void update(const RoomGeometry& room) {
        const glm::dvec3 nextBase(room.frame.global());
        const auto sameZone = [](const Zone& a, const Zone& b) {
            return a.low == b.low && a.high == b.high && a.floor == b.floor;
        };
        if (revision && base == nextBase && zones.size() == room.zones.size() &&
            slabs.size() == room.slabs.size() &&
            std::equal(zones.begin(),zones.end(),room.zones.begin(),sameZone) &&
            std::equal(slabs.begin(),slabs.end(),room.slabs.begin())) return;

        base = nextBase;
        zones = room.zones;
        slabs = room.slabs;
        ++revision;
        packed.clear();
        const size_t count = zones.size()+slabs.size();
        if (!count) return;

        const glm::vec3 floatBase(base);
        const glm::vec2 shift(floatBase.x,floatBase.z);
        const auto box = [&](size_t i) -> std::pair<glm::vec2,glm::vec2> {
            if (i < zones.size()) return {zones[i].low+shift,zones[i].high+shift};
            const auto& slab = slabs[i-zones.size()];
            return {slab.low+shift,slab.high+shift};
        };
        nearby.build(count,box);
        const auto offsets = nearby.offsets();
        const auto indices = nearby.indices();
        const auto size = nearby.gridSize();
        const auto origin = nearby.gridOrigin();
        const uint32_t idsAt = uint32_t(7+offsets.size());
        const uint32_t rectanglesAt = idsAt+uint32_t(indices.size());
        packed.reserve(size_t(rectanglesAt)+6*count);
        const auto bits = [](float value) { return std::bit_cast<uint32_t>(value); };
        packed.insert(packed.end(),{uint32_t(size.x),uint32_t(size.y),bits(origin.x),bits(origin.y),
                                    bits(nearby.gridSide()),idsAt,rectanglesAt});
        for (int offset : offsets) packed.push_back(uint32_t(offset));
        for (int index : indices) packed.push_back(uint32_t(index));
        for (size_t i = 0; i < count; ++i) {
            const auto [low,high] = box(i);
            const bool slab = i >= zones.size();
            const float y = slab ? slabs[i-zones.size()].bottom : zones[i].floor;
            packed.insert(packed.end(),{bits(low.x),bits(low.y),bits(high.x),bits(high.y),bits(y),uint32_t(slab)});
        }
    }

    std::span<const std::uint32_t> words() const { return packed; }
    std::uint64_t version() const { return revision; }

private:
    glm::dvec3 base{};
    std::vector<Zone> zones;
    std::vector<NavSlab> slabs;
    Nearby nearby;
    std::vector<std::uint32_t> packed;
    std::uint64_t revision = 0;
};
} // namespace venn
