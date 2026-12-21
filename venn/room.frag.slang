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

struct SurfaceFrame {
    float3 n, t, b;
    float area;
};

SurfaceFrame surfaceFrame(float3 n, float3 worldDx, float3 worldDy, float2 dx, float2 dy) {
    float3 a = cross(worldDy,n), b = cross(n,worldDx);
    SurfaceFrame basis = {n, a * dx.x + b * dy.x, a * dx.y + b * dy.y, dot(a,worldDx)};
    return basis;
}

float3 surfaceNormal(SurfaceFrame basis, float3 detail) {
    float scale = rsqrt(max(max(dot(basis.t,basis.t), dot(basis.b,basis.b)), 1e-18));
    scale *= sign(basis.area);
    return normalize((detail.x * basis.t + detail.y * basis.b) * scale + detail.z * basis.n);
}

float4 atlasNormal(float3 address, float2 dx, float2 dy, bool thumbnail) {
    return thumbnail ? smallNormal.SampleGrad(address,dx,dy) : normalMap.SampleGrad(address,dx,dy);
}

float2 reliefOffset(float3 address, float2 dx, float2 dy, bool thumbnail,
                    float2 slope, float gain, float uvScale, SurfaceFrame basis, float3 view) {
    float nv = dot(basis.n,view);
    if (abs(basis.area) < 1e-12 || nv <= 0.) return float2(0.);
    // O atlas guarda inclinações, não altura. A curvatura local é uma
    // aproximação de relevo; o A (metalicidade) não participa.
    const float2 axis = float2(.707107,.707107);
    float3 neighbor = address + float3(.002 * axis,0.);
    float2 otherSlope = atlasNormal(neighbor,dx,dy,thumbnail).xy;
    float lift = .0015 * gain * clamp(6. * dot(otherSlope - slope,axis),-.65,.65);
    float2 travel = float2(dot(basis.t,view),dot(basis.b,view)) * (uvScale / (basis.area * max(nv,.25)));
    return clamp(lift * travel,float2(-.004),float2(.004));
}

bool applyDecals(inout float4 albedo, float3 world, float3 normal, int count) {
    bool changed = false;
    for (int i = 0; i < count; ++i) {
        FinishDecal decal = frame.finish.decals[i];
        float radius = decal.position.w;
        float3 delta = world - decal.position.xyz;
        float thickness = min(.08,.25 * radius);
        if (dot(delta,delta) > radius * radius + thickness * thickness) continue;
        float facing = dot(normal,decal.normal.xyz);
        float depth = dot(delta,decal.normal.xyz);
        if (facing <= .5 || abs(depth) >= thickness) continue;
        float3 planar = (delta - depth * decal.normal.xyz) / radius;
        float r2 = dot(planar,planar);
        if (r2 >= 1.) continue;
        float edge = .86 + .07 * sin(dot(planar,float3(13.,-8.,6.)))
                         + .05 * sin(dot(planar,float3(-4.,15.,19.)));
        float weight = decal.color.w * smoothstep(.5,.88,facing)
                     * (1. - smoothstep(.2,1.,abs(depth) / thickness))
                     * (1. - smoothstep(edge - .23,edge,sqrt(r2)));
        albedo.rgb = lerp(albedo.rgb,decal.color.rgb,weight);
        changed = changed || weight > 0.;
    }
    return changed;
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
    bool editable = layer >= 6 && !model;
    int sourceLayer = layer;
    float4 params = float4(0.,-1.,-1.,0.);
    float3 tint = float3(1.);
    if (editable && frame.finish.flags.x > 0) {
        params = frame.finish.materials[layer].params;
        if (params.w > 0.) {
            float4 finishTint = frame.finish.materials[layer].tint;
            tint = finishTint.rgb;
            if (finishTint.w > 0.) sourceLayer = int(finishTint.w) - 1;
        }
    }
    bool editedMaterial = params.w > 0.;
    int page = layer - 64;
    if (!model) page = frame.pages[sourceLayer/4][sourceLayer%4];
    float3 address = float3(tex.xy, page < 0 ? -page-1 : page);
    float2 dx = ddx(tex.xy), dy = ddy(tex.xy);
    float3 worldDx = ddx(world), worldDy = ddy(world);
    SurfaceFrame basis = surfaceFrame(normalize(s.n),worldDx,worldDy,dx,dy);
    if (editedMaterial) {
        address.xy *= params.w;
        dx *= params.w;
        dy *= params.w;
    }
    float4 detail = model ? modelNormal.SampleGrad(address,dx,dy) : atlasNormal(address,dx,dy,page < 0);
    if (editedMaterial && params.x > 1.) {
        float2 offset = reliefOffset(address,dx,dy,page < 0,detail.xy,params.x - 1.,params.w,basis,V);
        if (any(offset != float2(0.))) {
            address.xy += offset;
            detail = atlasNormal(address,dx,dy,page < 0);
        }
    }
    float4 albedo = model ? modelColor.SampleGrad(address,dx,dy) :
                  page < 0 ? smallColor.SampleGrad(address,dx,dy) : colorMap.SampleGrad(address,dx,dy);
#ifndef PROBE
    refine(albedo,detail,s,distance(eye,world));
#endif
    if (editedMaterial) {
        albedo.rgb *= tint;
        if (params.y >= 0.) albedo.a = params.y;
        if (params.z >= 0.) detail.a = params.z;
    }
    float3 sky = skyLight();
    float wet = frame.weather.y;
    if (diffuse.z * wet > 0.) {
        // Verniz úmido junto ao vidro: preservar o relevo das fibras.
        float coat = saturate(wet * diffuse.z * (.32 + .63 * max(s.n.y,0.)));
        albedo.rgb *= 1. - .23 * coat;
        albedo.a = lerp(albedo.a,.105,coat);
        detail.xy = lerp(detail.xy,float2(.5),.55 * coat);
    }
    bool editedDecal = false;
    if (editable && frame.finish.flags.y > 0)
        editedDecal = applyDecals(albedo,world,basis.n,frame.finish.flags.y);
    float3 normalDetail = 2. * detail.xyz - 1.;
    if (editedMaterial && params.x != 1.) {
        normalDetail.xy *= params.x;
        normalDetail.z = max(normalDetail.z,.001);
    }
    float3 N = surfaceNormal(basis,normalDetail);
    float3 bias = .003 * basis.n;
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
    float4 lamp = effectiveLamp();
    if (lamp.w > 0.) {
        float3 delta = lamp.xyz - world;
        float r2 = dot(delta,delta);
        float3 L = normalize(delta);
        float transmission = .32 + .68 * smoothstep(.32,.78,abs(L.y));
        if (dot(N,L) > 0.) {
            clear.g = lampVisibility(bias - delta,pixel);
            light += shade(N,V,L,albedo.rgb,albedo.a,detail.a) * tungsten *
                     (1.21 * transmission * clear.g * lamp.w / (.07 + r2));
        }
        // O tecido da cúpula difunde a luz por dentro, sem acender a haste de metal.
        float cloth = smoothstep(.12,.22,length(delta.xz)) * (1. - smoothstep(.375,.40,length(delta.xz)));
        light += tungsten * (lamp.w * cloth) * (1. - detail.a) * exp(-9. * delta.y * delta.y) * (.64 + 1.45 * albedo.rgb);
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
    float3 pigment = sqrt(albedo.rgb);
    // O vidro reserva RGB zero no G-buffer UNORM8; manter o preto opaco distinguível.
    if ((editedMaterial || editedDecal) && all(pigment < float3(.5 / 255.)))
        pigment = float3(1. / 255.);
    result.baseMetal = float4(pigment, detail.a);
    if (frame.debug.x == 5) light = clear;
    if (frame.debug.x == 6)
        light = albedo.rgb * (1. - detail.a) * (frame.effects.x * s.indirect) * contact;
    if (frame.debug.x == 10) {
        // Consultar em fluxo uniforme, sem derivar o deslocamento de paralaxe.
        float2 mipUV = tex.xy * (editedMaterial ? params.w : 1.);
        float modelMip = modelColor.CalculateLevelOfDetail(mipUV);
        float smallMip = smallColor.CalculateLevelOfDetail(mipUV);
        float atlasMip = colorMap.CalculateLevelOfDetail(mipUV);
        float mip = model ? modelMip : page < 0 ? smallMip : atlasMip;
        light = mipColor(mip,page < 0);
    }
#endif
    result.color = float4(light,1.);
    return result;
}
