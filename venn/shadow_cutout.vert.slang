#include "light.slang"
#include "wind.slang"

struct ShadowStage {
    float4 position : SV_Position;
    [[vk::location(0)]] float2 uv;
    [[vk::location(1)]] nointerpolation float layer;
    [[vk::location(2)]] nointerpolation float cutoff;
};

[shader("vertex")]
ShadowStage main([[vk::location(0)]] float3 position,
                 [[vk::location(2)]] float2 uv,
                 [[vk::location(3)]] float3 material,
                 [[vk::location(6)]] float4 night,
                 [[vk::location(7)]] float4 bulb,
                 uint instance : SV_VulkanInstanceID) {
    float3 unused = float3(0.);
    ShadowStage o;
    o.position = mul(placement.vp, float4(deform(position, material.x, night.a, instance, unused), 1.));
    o.uv = uv;
    float offset = instance == 3 ? float(frame.debug.w) : 0.;
    o.layer = material.x + offset;
    o.cutoff = instance == 3 ? bulb.b : 0.;
    return o;
}
