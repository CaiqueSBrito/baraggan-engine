#include "dust.hpp"
#include "light.slang"
#include "geometry.slang"

[[vk::binding(2)]] Sampler2DShadow sunMap;
[[vk::binding(4)]] Sampler2DShadow beamMap;
[[vk::binding(8)]] Sampler2D<float4> depthMap;

[shader("fragment")]
float4 main(Geometry g) : SV_Target0 {
    float3 world = g.axis;
    if (geometryDebug == 1) {
        return float4(1.,0.,0.,0.); // Uma unidade por fragmento rasterizado.
    }
    float z = depthMap.Load(int3(int2(g.position.xy),0)).r;
    if (geometryDebug == 2) {
        // Manter os volumes ocultos legíveis sem confundi-los com a face visível.
        return float4(world * (g.position.z <= z + .0002 ? 1. : .38),1.);
    }
    float gap = linearDepth(z) - 1./g.position.w;
    float edge = max(0.,1.-dot(g.uv,g.uv));
    float4 source = effectiveLamp();
    float3 lamp = source.xyz - world;
    float3 light = frame.lampColor.rgb * (.046 * source.w / (.23 + dot(lamp,lamp)));
    if (frame.sun.w > 0.) {
        float3 coord = sunCoord(world);
        light += directLight() * (.115*sunMap.SampleCmp(coord.xy,coord.z));
    }
    if (frame.beam.w > 0.) {
        float4 c = mul(frame.flashVP, float4(world,1.));
        if (c.z > 0.) {
            float3 q = c.xyz/c.w;
            float cone = 1.-smoothstep(.06,1.,dot(q.xy,q.xy));
            float visibility = frame.sun.w == 0. ? 1. : beamMap.SampleCmp(q.xy*.5+.5,q.z);
            light += float3(.38,.46,.54)*visibility*cone/(.8+c.w*c.w);
        }
    }
    float soft = smoothstep(0.,.045,gap);
    if (g.weight < 0.) {
        // Puffs da fratura em alpha-blend (Pass::DustCloud): cor iluminada e
        // alfa da Poeira.shader (tinta * fade * borda² * breakup).
        float packed = -g.weight;
        bool mineral = packed >= DUST_MINERAL_FLAG;
        float fade = packed - (mineral ? DUST_MINERAL_FLAG : 0.);
        float2 d = g.uv;
        float breakup = .66 + .15*sin(d.x*10. + d.y*7.) + .12*sin(d.y*17. - d.x*9.);
        float3 base = mineral ? float3(.47,.42,.36) : float3(.56,.43,.31);
        float tintAlpha = mineral ? .30 : .24;
        float alpha = tintAlpha * fade * edge * edge * breakup * soft;
        return float4(light * base,alpha);
    }
    float weight = g.weight;
    bool portable = false;
    if (weight >= DUST_PORTABLE_FLAG) {
        weight -= DUST_PORTABLE_FLAG;
        portable = true;
    }
    float3 result = light * (weight * edge * edge * soft);
    if (portable) result *= float3(1.,.92,.8);
    return float4(result,0.);
}
