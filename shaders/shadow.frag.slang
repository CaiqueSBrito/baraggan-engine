#include "light.slang"
#include "surface_families.slang"

[[vk::binding(1)]] Sampler2DArray<float4> normalMap;
[[vk::binding(20)]] Sampler2DArray<float4> smallNormal;
[[vk::binding(21)]] Sampler2DArray<float4> modelColor;
[[vk::binding(22)]] Sampler2DArray<float4> modelNormal;

[shader("fragment")]
void main([[vk::location(0)]] float2 uv,
          [[vk::location(1)]] nointerpolation float layer,
          [[vk::location(2)]] nointerpolation float family, float4 position : SV_Position) {
    if (family != leafFamily && family >= 0.) return;
    int source = int(round(layer));
    float2 dx = ddx(uv), dy = ddy(uv);
    if (family < 0.) {
        float3 at = cardAddress(-1. - family,uv,dx,dy,position.xy,frame.screen.z);
        if (modelColor.SampleLevel(float3(at.xy,source - modelBase),at.z).a < cardCutoff) discard;
        return;
    }
    if (source >= modelBase) {
        float model = modelNormal.SampleGrad(float3(uv,source - modelBase),dx,dy).a;
        if (leafCoverage(model,dx,dy,256.) < leafCutoff) discard;
        return;
    }
    int page = atlasTable[source].x;
    float alpha = page < 0 ? smallNormal.SampleGrad(float3(uv,-page-1),dx,dy).a :
                             normalMap.SampleGrad(float3(uv,page),dx,dy).a;
    if (alpha < leafCutoff) discard;
}
