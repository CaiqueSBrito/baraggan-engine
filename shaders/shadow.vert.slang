#include "light.slang"
#include "wind.slang"

[[vk::constant_id(0)]] const int solidSector = 0;

struct DepthStage {
    float4 position : SV_Position;
    [[vk::location(0)]] float2 uv;
    [[vk::location(1)]] nointerpolation float layer;
    [[vk::location(2)]] nointerpolation float family;
};

[shader("vertex")]
DepthStage main([[vk::location(0)]] float3 position, [[vk::location(3)]] float3 material,
                [[vk::location(6)]] float4 night, [[vk::location(2)]] float2 uv,
                [[vk::location(4)]] float4 day, uint instance : SV_VulkanInstanceID) {
    float3 unused = float3(0.);
    DepthStage o;
    float3 p = solidSector != 0 ? position : deform(position,material.x,night,instance,unused);
#ifdef DEPTH_PREPASS
    o.position = projectWorld(p);
    o.position.z *= 1. - 4e-6;
#else
    o.position = mul(placement.vp,float4(p,1.));
#endif
    o.uv = uv;
    o.layer = material.x;
    o.family = instance == 0 || instance >= 8 ? round(day.w * 255.) : 0.;
    return o;
}
