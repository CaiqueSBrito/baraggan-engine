#include "light.slang"
#include "wind.slang"
#define GLASS_PANE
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
    g.rest = float4(0.);
    float3 p = v.position, n = v.normal;
    if (geometryDebug != 0) {
        if (geometryDebug == 1 && instance != 1) {
            float3 unused = float3(0.);
            p = deform(p,v.material.x,v.night,instance,unused);
        }
        g.uv = float2(0.);
        g.weight = 1.;
    } else {
        // O vidro do veículo acompanha a porta ou o chassi; o das casas fica onde está.
        const int part = rigIndex(v.night.a,instance);
        if (part >= 0) {
            g.rest = float4(p,1.);
            p = rigged(p,frame.rigTurn[part],frame.rigAt[part].xyz,n);
        }
        g.uv = v.uv;
        g.weight = dot(n,frame.eyeExposure.xyz - p) < 0. ? -1. : 1.;
    }
    g.axis = n;
    g.position = projectWorld(p);
    return g;
}
