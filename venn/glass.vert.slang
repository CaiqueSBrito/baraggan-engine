#include "light.slang"
#include "wind.slang"
#include "geometry.slang"

struct Vertex {
    [[vk::location(0)]] float3 position;
    [[vk::location(1)]] float3 normal;
    [[vk::location(2)]] float2 uv;
    [[vk::location(3)]] float3 material;
    [[vk::location(6)]] float4 night;
};

[shader("vertex")]
Geometry main(Vertex v, uint instance : SV_VulkanInstanceID) {
    Geometry g;
    float3 p = v.position;
    g.axis = v.normal;
    if (geometryDebug != 0) {
        if (geometryDebug == 1 && instance != 1) {
            float3 unused = float3(0.);
            p = deform(p,v.material.x,v.night.a,instance,unused);
        }
        g.uv = float2(0.);
        g.weight = 1.;
    } else {
        g.uv = v.uv;
        g.weight = dot(v.normal,frame.eyeExposure.xyz - p) < 0. ? -1. : 1.;
    }
    g.position = mul(frame.viewProjection, float4(p,1.));
    return g;
}
