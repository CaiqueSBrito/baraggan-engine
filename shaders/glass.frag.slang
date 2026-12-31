#include "light.slang"
#include "rain.slang"
[[vk::binding(1)]] Sampler2DArray<float4> normalMap;
#define GLASS_PANE
#include "geometry.slang"

struct Glass {
    float4 normalRough : SV_Target0;
    float4 baseMetal : SV_Target1;
};

// Quanto da água as palhetas tiraram deste ponto (em repouso no pacote), de 0 a 1.
float wiped(float3 rest) {
    float cleared = 0.;
    for (int i = 0; i < 2; ++i) {
        const float4 pivot = frame.wiperPivot[i]; // W: comprimento; zero sem palheta.
        const float4 hinge = frame.wiperAxis[i];  // W: curso em radianos.
        if (pivot.w <= 0.) continue;
        float3 d = rest - pivot.xyz;
        const float off = dot(d,hinge.xyz);
        if (abs(off) > .08) continue; // Só o vidro em que a palheta corre.
        d -= hinge.xyz * off;
        // Como em wiperReach (room_contents.hpp).
        const float3 parked = normalize(cross(float3(0.,1.,0.),hinge.xyz));
        const float swept = atan2(dot(d,cross(hinge.xyz,parked)),dot(d,parked)) / hinge.w;
        const float radius = length(d), arc = abs(hinge.w) * radius; // Metros do curso neste raio.
        // O primeiro sexto é haste, sem borracha.
        const float cover = smoothstep(-.01,.01,radius - .16 * pivot.w) * smoothstep(-.01,.01,pivot.w - radius)
                          * smoothstep(-.01,.01,swept * arc) * smoothstep(-.01,.01,(1. - swept) * arc);
        if (cover <= 0.) continue;
        // Cursos desde a última passagem (0 a 2): a água volta atrás da borracha.
        const float blade = frame.cabin.x, at = saturate(swept);
        const float age = frame.cabin.y > 0. ? (at <= blade ? blade - at : blade + at)
                                             : (at >= blade ? at - blade : 2. - at - blade);
        cleared = max(cleared,cover * (1. - .35 * age));
    }
    return cleared * frame.cabin.z;
}

[shader("fragment")]
Glass main(Geometry g) {
    Glass result;
    float2 pane = g.uv;
    float3 axis = g.axis;
    float4 detail = normalMap.Sample(float3(pane,0.));
    float2 pixel = fwidth(pane);
    // U acompanha a parede e V aponta para o peitoril nos dois lados.
    float3 tangent = float3(axis.z,0.,-axis.x);
    float wind = frame.air.w;
    if (frame.localWind.w > 0.) {
        float2 flow = frame.localWind.xy;
        float speed = length(flow);
        wind = clamp(dot(flow,tangent.xz) / max(length(tangent),.01)
                     * (1. + .5 * frame.localWind.z / max(speed,1.)) / 12.,-1.5,1.5);
    }
    float4 water = float4(0.);
    if (frame.weather.x > 0.)
        water = rainOnPane(pane,pixel,frame.air.x,wind,frame.weather.x);
    const float dry = g.rest.w > 0. ? wiped(g.rest.xyz) : 0.;
    water *= 1. - dry;
    float wet = frame.weather.y * (1. - dry);
    float3 slope = lerp(float3(0.,0.,1.),2. * detail.xyz - 1.,wet * (1. - .72 * water.z));
    slope.xy += .82 * water.xy;
    float3 n = g.weight * normalize(axis * slope.z + tangent * slope.x - float3(0.,slope.y,0.));
    float film = clamp(wet * detail.a + .14 * frame.weather.x * (1. - dry) - .48 * water.z,0.,1.);
    result.normalRough = float4(encodeNormal(n),0.,.055 + .46 * film);
    result.baseMetal = float4(0.,0.,0.,water.w);
    if (frame.debug.x == 10)
        result.normalRough.rgb = mipColor(normalMap.CalculateLevelOfDetail(pane),false);
    return result;
}
