#include "light.slang"
#include "rain.slang"
[[vk::binding(1)]] Sampler2DArray<float4> normalMap;
#include "geometry.slang"

struct Glass {
    float4 normalRough : SV_Target0;
    float4 baseMetal : SV_Target1;
};

[shader("fragment")]
Glass main(Geometry g) {
    Glass result;
    float2 pane = g.uv;
    float3 axis = g.axis;
    float4 detail = normalMap.Sample(float3(pane,0.));
    float2 pixel = fwidth(pane);
    float4 water = float4(0.);
    if (frame.weather.x > 0.)
        water = rainOnPane(pane,pixel,frame.air.x,frame.air.w,frame.weather.x);
    float wet = frame.weather.y;
    float3 slope = lerp(float3(0.,0.,1.),2. * detail.xyz - 1.,wet * (1. - .72 * water.z));
    slope.xy += .82 * water.xy;
    // U acompanha a parede e V aponta para o peitoril nos dois lados.
    float3 tangent = float3(axis.z,0.,-axis.x);
    float3 n = g.weight * normalize(axis * slope.z + tangent * slope.x - float3(0.,slope.y,0.));
    float film = clamp(wet * detail.a + .14 * frame.weather.x - .48 * water.z,0.,1.);
    result.normalRough = float4(encodeNormal(n),0.,.055 + .46 * film);
    result.baseMetal = float4(0.,0.,0.,water.w);
    if (frame.debug.x == 10)
        result.normalRough.rgb = mipColor(normalMap.CalculateLevelOfDetail(pane),false);
    return result;
}
