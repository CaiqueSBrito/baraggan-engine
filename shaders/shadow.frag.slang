#include "light.slang"
#include "surface_families.slang"

[[vk::binding(1)]] Sampler2DArray<float4> normalMap;
[[vk::binding(20)]] Sampler2DArray<float4> smallNormal;

[shader("fragment")]
void main([[vk::location(0)]] float2 uv,
          [[vk::location(1)]] nointerpolation float layer,
          [[vk::location(2)]] nointerpolation float family) {
    if (family != leafFamily) return;
    int source = int(round(layer));
    int page = atlasTable[source].x;
    float2 dx = ddx(uv), dy = ddy(uv);
    float alpha = page < 0 ? smallNormal.SampleGrad(float3(uv,-page-1),dx,dy).a :
                             normalMap.SampleGrad(float3(uv,page),dx,dy).a;
    if (alpha < leafCutoff) discard;
}
