#include "../src/render/dust.hpp"
#include "light.slang"
#include "geometry.slang"

#include "fog.slang"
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
        return float4(world * (g.position.z >= z - .0002 ? 1. : .38),1.);
    }
    float gap = linearDepth(z) - 1./g.position.w;
    float edge = max(0.,1.-dot(g.uv,g.uv));
    // A mesma luz do ar: a poeira só brilha onde a névoa também recebe luz, com um tom frio na lanterna.
    float4 mist = mistAt(g.position.xy / frame.screen.xy,1./g.position.w);
    // Na luz forte da janela o grão satura: sem isso a poeira parece neve.
    float3 light = mist.rgb * (25.6 / (1. + 30.*max(luminance(mist.rgb),0.))) + float3(.38,.46,.54)*(238.*max(mist.a,0.));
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
    float3 result = light * (.65 * weight * edge * edge * soft);
    if (portable) result *= float3(1.,.92,.8);
    return float4(result,0.);
}
