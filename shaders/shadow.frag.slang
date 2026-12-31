#include "light.slang"
#include "surface_families.slang"

[[vk::binding(1)]] Sampler2DArray<float4> normalMap;
[[vk::binding(20)]] Sampler2DArray<float4> smallNormal;
[[vk::binding(21)]] Sampler2DArray<float4> modelColor;
[[vk::binding(22)]] Sampler2DArray<float4> modelNormal;

[shader("fragment")]
void main([[vk::location(0)]] float2 uv,
          [[vk::location(1)]] nointerpolation float layer,
          [[vk::location(2)]] nointerpolation float family,
#ifdef DEPTH_PREPASS
          [[vk::location(3)]] float shown,
#endif
          float4 position : SV_Position) {
#ifdef DEPTH_PREPASS
    // O pontilhado de room.frag.slang. A cor passa em eEqual e herda este recorte; as sombras não o têm.
    if (shown < .999 && frac(52.982 * frac(dot(position.xy,float2(.06711056,.00583715))) + frame.screen.z*.618034) >= shown) discard;
#endif
    if (family != leafFamily && family >= 0.) return;
    int source = int(round(layer));
    float2 dx = ddx(uv), dy = ddy(uv);
    if (family < 0.) {
#ifdef DEPTH_PREPASS
        float3 at = cardAddress(-1. - family,uv,dx,dy,position.xy,frame.screen.z);
#else
        // No mapa de sombra o sorteio fica preso ao cartão: a silhueta passa de uma vista a outra aos poucos e não
        // ferve quando o sol gira.
        float3 at = cardAddress(-1. - family,uv,dx,dy,floor(uv*float2(60.,120.)),0.);
#endif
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
