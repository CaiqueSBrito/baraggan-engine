#include "light.slang"
[[vk::binding(0)]] Sampler2DArray<float4> colorMap;
[[vk::binding(1)]] Sampler2DArray<float4> normalMap;
[[vk::binding(2)]] Sampler2DShadow depthMap;
[[vk::binding(3)]] SamplerCubeShadow lampMap;
[[vk::binding(4)]] Sampler2DShadow beamMap;
[[vk::binding(19)]] Sampler2DArray<float4> smallColor;
[[vk::binding(20)]] Sampler2DArray<float4> smallNormal;
[[vk::binding(21)]] Sampler2DArray<float4> modelColor;
[[vk::binding(22)]] Sampler2DArray<float4> modelNormal;

#include "room.slang"
#include "penumbra.slang"
#ifndef PROBE
#include "grain.slang"
#endif

struct Targets {
    float4 color : SV_Target0;
#ifndef PROBE
    float4 normalRough : SV_Target1;
    float4 baseMetal : SV_Target2;
#endif
};

float3 surfaceNormal(Surface s, float3 detail) {
    float3 N = normalize(s.n);
    float3 a = cross(ddy(s.world), N), b = cross(N, ddx(s.world));
    float2 dx = ddx(s.tex.xy), dy = ddy(s.tex.xy);
    float3 t = a * dx.x + b * dy.x, v = a * dx.y + b * dy.y;
    float scale = rsqrt(max(max(dot(t,t), dot(v,v)), 1e-18));
    scale *= sign(dot(a, ddx(s.world)));
    return normalize((detail.x * t + detail.y * v) * scale + detail.z * N);
}

// Distribuição GGX, visibilidade de Smith e Fresnel de Schlick.
float3 shade(float3 N, float3 V, float3 L, float3 base, float rough, float metal) {
    float3 H = normalize(V + L);
    float nl = max(dot(N,L), 0.), nv = max(dot(N,V), .001);
    float nh = max(dot(N,H), 0.), vh = max(dot(V,H), 0.);
    float a = max(.045, rough * rough);
    float denom = nh * nh * (a*a - 1.) + 1.;
    float d = a*a / (denom * denom);
    float g = .5 / lerp(2. * nl * nv, nl + nv, a);
    float3 f0 = lerp(float3(.04), base, metal);
    float3 f = f0 + (1. - f0) * pow(1. - min(vh,1.), 5.);
    return nl * ((1. - metal) * (1. - f) * base + f * (d*g));
}

[shader("fragment")]
Targets main(Surface s) {
    Targets result;
    float3 world = s.world;
    float3 tex = s.tex;
    float3 diffuse = s.diffuse;
    float2 pixel = s.position.xy;
#ifdef PROBE
    float3 eye = frame.probeCenter.xyz;
#else
    float3 eye = frame.eyeExposure.xyz;
#endif
    float3 V = normalize(eye - world);
    int layer = int(round(tex.z));
    bool model = layer >= 64;
    int page = layer - 64;
    if (!model) page = frame.pages[layer/4][layer%4];
    float3 address = float3(tex.xy, page < 0 ? -page-1 : page);
    float2 dx = ddx(tex.xy), dy = ddy(tex.xy);
    float4 detail = model ? modelNormal.SampleGrad(address,dx,dy) :
                  page < 0 ? smallNormal.SampleGrad(address,dx,dy) : normalMap.SampleGrad(address,dx,dy);
    float4 albedo = model ? modelColor.SampleGrad(address,dx,dy) :
                  page < 0 ? smallColor.SampleGrad(address,dx,dy) : colorMap.SampleGrad(address,dx,dy);
#ifndef PROBE
    refine(albedo,detail,s,distance(eye,world));
#endif
    float3 sky = skyLight();
    float wet = frame.weather.y;
    if (diffuse.z * wet > 0.) {
        // Verniz úmido junto ao vidro: preservar o relevo das fibras.
        float coat = wet * diffuse.z * (.32 + .63 * max(s.n.y,0.));
        albedo.rgb *= 1. - .23 * coat;
        albedo.a = lerp(albedo.a,.105,coat);
        detail.xy = lerp(detail.xy,float2(.5),.55 * coat);
    }
    float3 N = surfaceNormal(s,2. * detail.xyz - 1.);
    float3 bias = .003 * normalize(s.n);
    float contact = frame.effects.y > 0. ? diffuse.x : 1.;
    float3 ambient = sky * (.006 + .002*N.y + diffuse.y) + frame.effects.x * s.indirect;
    float3 light = albedo.rgb * (1. - detail.a) * ambient * contact;
    float3 clear = float3(0.);
    if (dot(N,frame.sun.xyz) > 0.) {
        clear.r = visibility(s.shadow,pixel);
        light += shade(N,V,frame.sun.xyz,albedo.rgb,albedo.a,detail.a) * directLight() * clear.r;
    }
    if (tex.z < 1.5) {
        // O linho recebe também luz pelo avesso, com a trama ainda visível.
        light += albedo.rgb * sky * (.036 + .62*diffuse.y) * contact;
    }
    if (frame.lamp.w > 0.) {
        float3 delta = frame.lamp.xyz - world;
        float r2 = dot(delta,delta);
        float3 L = normalize(delta);
        float transmission = .32 + .68 * smoothstep(.32,.78,abs(L.y));
        if (dot(N,L) > 0.) {
            clear.g = lampVisibility(bias - delta,pixel);
            light += shade(N,V,L,albedo.rgb,albedo.a,detail.a) * tungsten *
                     (1.21 * transmission * clear.g / (.07 + r2));
        }
        // O tecido da cúpula difunde a luz por dentro, sem acender a haste de metal.
        float cloth = smoothstep(.12,.22,length(delta.xz)) * (1. - smoothstep(.375,.40,length(delta.xz)));
        light += tungsten * cloth * (1. - detail.a) * exp(-9. * delta.y * delta.y) * (.64 + 1.45 * albedo.rgb);
    }
    for (int i = 0; i < frame.debug.y; ++i) {
        float3 delta = frame.lights[i].xyz - world;
        float r2 = dot(delta,delta);
        if (r2 < 16. && dot(N,delta) > 0.) {
            float power = frame.lights[i].w * (1. - smoothstep(4.,16.,r2)) / (.08 + r2);
            light += shade(N,V,normalize(delta),albedo.rgb,albedo.a,detail.a) * tungsten * power;
        }
    }
#ifndef PROBE
    float beamLight = 0.;
    if (frame.beam.w > 0.) {
        float3 delta = frame.beam.xyz - world;
        float3 L = normalize(delta);
        if (dot(N,L) > 0.) {
            float intensity = 14. * flashlight(world + bias,pixel,clear.b) / (.24 + dot(delta,delta));
            light += shade(N,V,L,albedo.rgb,albedo.a,detail.a) * float3(.87,.935,1.) * intensity;
            beamLight = dot(N,L) * intensity * (1. - detail.a);
        }
    }
    result.normalRough = float4(encodeNormal(N),sqrt(min(1.,beamLight * .25)),albedo.a);
    result.baseMetal = float4(sqrt(albedo.rgb), detail.a);
    if (frame.debug.x == 5) light = clear;
    if (frame.debug.x == 6)
        light = albedo.rgb * (1. - detail.a) * (frame.effects.x * s.indirect) * contact;
    if (frame.debug.x == 10) {
        float mip = model ? modelColor.CalculateLevelOfDetail(tex.xy) :
                    page < 0 ? smallColor.CalculateLevelOfDetail(tex.xy) : colorMap.CalculateLevelOfDetail(tex.xy);
        light = mipColor(mip,page < 0);
    }
#endif
    result.color = float4(light,1.);
    return result;
}
