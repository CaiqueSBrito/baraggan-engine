#version 450
#extension GL_GOOGLE_include_directive : require
#include "light.glsl"
layout(binding = 0) uniform sampler2DArray colorMap;
layout(binding = 1) uniform sampler2DArray normalMap;
layout(binding = 2) uniform sampler2DShadow depthMap;
layout(binding = 3) uniform samplerCubeShadow lampMap;
layout(binding = 4) uniform sampler2DShadow beamMap;
layout(binding = 19) uniform sampler2DArray smallColor;
layout(binding = 20) uniform sampler2DArray smallNormal;
layout(binding = 21) uniform sampler2DArray modelColor;
layout(binding = 22) uniform sampler2DArray modelNormal;
layout(location = 0) in vec3 world;
layout(location = 1) in vec3 n;
layout(location = 2) in vec3 tex;
layout(location = 3) in vec3 diffuse; // Oclusão, céu visível e alcance da condensação.
layout(location = 4) in vec3 shadow;
layout(location = 5) in vec3 indirect;
layout(location = 6) flat in float grainLayer;
layout(location = 0) out vec4 outColor;
#ifndef PROBE
layout(location = 1) out vec4 normalRough;
layout(location = 2) out vec4 baseMetal;
#include "grain.glsl"
#endif

vec3 surfaceNormal(vec3 detail) {
    vec3 N = normalize(n);
    vec3 a = cross(dFdy(world), N), b = cross(N, dFdx(world));
    vec2 dx = dFdx(tex.xy), dy = dFdy(tex.xy);
    vec3 t = a * dx.x + b * dy.x, v = a * dx.y + b * dy.y;
    float scale = inversesqrt(max(max(dot(t,t), dot(v,v)), 1e-18));
    scale *= sign(dot(a, dFdx(world)));
    return normalize((detail.x * t + detail.y * v) * scale + detail.z * N);
}

#include "penumbra.glsl"
// Distribuição GGX, visibilidade de Smith e Fresnel de Schlick.
vec3 shade(vec3 N, vec3 V, vec3 L, vec3 base, float rough, float metal) {
    vec3 H = normalize(V + L);
    float nl = max(dot(N,L), 0.), nv = max(dot(N,V), .001);
    float nh = max(dot(N,H), 0.), vh = max(dot(V,H), 0.);
    float a = max(.045, rough * rough);
    float denom = nh * nh * (a*a - 1.) + 1.;
    float d = a*a / (denom * denom);
    float g = .5 / mix(2. * nl * nv, nl + nv, a);
    vec3 f0 = mix(vec3(.04), base, metal);
    vec3 f = f0 + (1. - f0) * pow(1. - min(vh,1.), 5.);
    return nl * ((1. - metal) * (1. - f) * base + f * (d*g));
}

void main() {
#ifdef PROBE
    vec3 eye = frame.probeCenter.xyz;
#else
    vec3 eye = frame.eyeExposure.xyz;
#endif
    vec3 V = normalize(eye - world);
    int layer = int(round(tex.z));
    bool model = layer >= 64;
    int page = model ? layer-64 : frame.pages[layer/4][layer%4];
    vec3 address = vec3(tex.xy, page < 0 ? -page-1 : page);
    vec2 dx = dFdx(tex.xy), dy = dFdy(tex.xy);
    vec4 detail = model ? textureGrad(modelNormal,address,dx,dy) :
                  page < 0 ? textureGrad(smallNormal,address,dx,dy) : textureGrad(normalMap,address,dx,dy);
    vec4 albedo = model ? textureGrad(modelColor,address,dx,dy) :
                  page < 0 ? textureGrad(smallColor,address,dx,dy) : textureGrad(colorMap,address,dx,dy);
#ifndef PROBE
    refine(albedo,detail,tex.xy,grainLayer,distance(eye,world));
#endif
    vec3 sky = skyLight();
    float wet = frame.weather.y;
    if (diffuse.z * wet > 0.) {
        // Verniz úmido junto ao vidro: preservar o relevo das fibras.
        float coat = wet * diffuse.z * (.32 + .63 * max(n.y,0.));
        albedo.rgb *= 1. - .23 * coat;
        albedo.a = mix(albedo.a,.105,coat);
        detail.xy = mix(detail.xy,vec2(.5),.55 * coat);
    }
    vec3 N = surfaceNormal(2. * detail.xyz - 1.);
    vec3 bias = .003 * normalize(n);
    float contact = frame.effects.y > 0. ? diffuse.x : 1.;
    vec3 ambient = sky * (.006 + .002*N.y + diffuse.y) + frame.effects.x * indirect;
    vec3 light = albedo.rgb * (1. - detail.a) * ambient * contact;
    vec3 clear = vec3(0.);
    if (dot(N,frame.sun.xyz) > 0.) {
        clear.r = visibility();
        light += shade(N,V,frame.sun.xyz,albedo.rgb,albedo.a,detail.a) * directLight() * clear.r;
    }
    if (tex.z < 1.5) {
        // O linho recebe também luz pelo avesso, com a trama ainda visível.
        light += albedo.rgb * sky * (.036 + .62*diffuse.y) * contact;
    }
    if (frame.lamp.w > 0.) {
        vec3 delta = frame.lamp.xyz - world;
        float r2 = dot(delta,delta);
        vec3 L = normalize(delta);
        float transmission = .32 + .68 * smoothstep(.32,.78,abs(L.y));
        if (dot(N,L) > 0.) {
            clear.g = lampVisibility(bias - delta);
            light += shade(N,V,L,albedo.rgb,albedo.a,detail.a) * tungsten *
                     (1.21 * transmission * clear.g / (.07 + r2));
        }
        // O tecido da cúpula difunde a luz por dentro, sem acender a haste de metal.
        float cloth = smoothstep(.12,.22,length(delta.xz)) * (1. - smoothstep(.375,.40,length(delta.xz)));
        light += tungsten * cloth * (1. - detail.a) * exp(-9. * delta.y * delta.y) * (.64 + 1.45 * albedo.rgb);
    }
    for (int i = 0; i < frame.debug.y; ++i) {
        vec3 delta = frame.lights[i].xyz - world;
        float r2 = dot(delta,delta);
        if (r2 < 16. && dot(N,delta) > 0.) {
            float power = frame.lights[i].w * (1. - smoothstep(4.,16.,r2)) / (.08 + r2);
            light += shade(N,V,normalize(delta),albedo.rgb,albedo.a,detail.a) * tungsten * power;
        }
    }
#ifndef PROBE
    float beamLight = 0.;
    if (frame.beam.w > 0.) {
        vec3 delta = frame.beam.xyz - world;
        vec3 L = normalize(delta);
        if (dot(N,L) > 0.) {
            float intensity = 14. * flashlight(world + bias,clear.b) / (.24 + dot(delta,delta));
            light += shade(N,V,L,albedo.rgb,albedo.a,detail.a) * vec3(.87,.935,1.) * intensity;
            beamLight = dot(N,L) * intensity * (1. - detail.a);
        }
    }
    normalRough = vec4(encodeNormal(N),sqrt(min(1.,beamLight * .25)),albedo.a);
    baseMetal = vec4(sqrt(albedo.rgb), detail.a);
    if (frame.debug.x == 5) light = clear;
    if (frame.debug.x == 6)
        light = albedo.rgb * (1. - detail.a) * (frame.effects.x * indirect) * contact;
    if (frame.debug.x == 10) {
        float mip = model ? textureQueryLod(modelColor,tex.xy).x :
                    page < 0 ? textureQueryLod(smallColor,tex.xy).x : textureQueryLod(colorMap,tex.xy).x;
        light = mipColor(mip,page < 0);
    }
#endif
    outColor = vec4(light,1.);
}
