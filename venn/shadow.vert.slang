#include "light.slang"
#include "wind.slang"

[shader("vertex")]
float4 main([[vk::location(0)]] float3 position, [[vk::location(3)]] float3 material,
            [[vk::location(6)]] float4 night, uint instance : SV_VulkanInstanceID) : SV_Position {
    float3 unused = float3(0.);
    return mul(placement.vp, float4(deform(position,material.x,night.a,instance,unused),1.));
}
