#pragma once

#include "room_geometry.hpp"

namespace venn {

namespace weather_cover {
using float3 = glm::vec3;
using float4 = glm::vec4;
#define WEATHER_COVER_INLINE inline
#include "weather_cover.inc"
#undef WEATHER_COVER_INLINE
}

inline bool weatherExposed(const RoomGeometry& room, glm::vec3 point) {
    const glm::vec2 plan{point.x,point.z};
    if (room.zonesAt(plan,[&](int i) {
        const auto& zone = room.zones[i];
        return weather_cover::weatherCoverContains(point,{zone.low,zone.high},zone.floor,false);
    })) return false;
    return !room.slabsAlong(plan,plan,0,[&](int i) {
        const auto& slab = room.slabs[i];
        return weather_cover::weatherCoverContains(point,{slab.low,slab.high},slab.bottom,true);
    });
}

} // namespace venn
