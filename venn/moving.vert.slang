#include "light.slang"
#include "wind.slang"

struct Moved {
    float4 position : SV_Position;
    [[vk::location(0)]] float4 before;
};

#ifdef ACTOR
[shader("vertex")]
Moved main([[vk::location(0)]] float3 position, [[vk::location(1)]] float3 previous) {
    Moved o;
    o.position = mul(frame.viewProjection, float4(position,1.));
    o.before = mul(frame.previousVP, float4(previous,1.));
    return o;
}
#else
[shader("vertex")]
Moved main([[vk::location(0)]] float3 position, [[vk::location(3)]] float3 material,
           [[vk::location(6)]] float4 night, uint instance : SV_VulkanInstanceID) {
    float3 unused = float3(0.);
    Moved o;
    o.position = mul(frame.viewProjection, float4(deform(position,material.x,night.a,instance,unused),1.));
    o.before = mul(frame.previousVP, float4(deformBefore(position,material.x,night.a,instance),1.));
    return o;
}
#endif
