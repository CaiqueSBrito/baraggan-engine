#version 450
#extension GL_GOOGLE_include_directive : require
#include "light.glsl"
layout(binding = 0) uniform sampler2DArray colorMap;
layout(binding = 1) uniform sampler2DArray normalMap;
layout(binding = 2) uniform sampler2DShadow depthMap;
layout(binding = 3) uniform samplerCubeShadow lampMap;
layout(binding = 4) uniform sampler2DShadow beamMap;
layout(binding = 18) uniform sampler2DArray panoramaMap;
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
#include "rain.glsl"

vec2 valleyUV(vec3 ray, vec3 eye) {
    // O raio sai do olho; o azimute zero do bake olha para -Z.
    float horizontal = length(ray.xz);
    float slope = ray.y / max(horizontal,1e-4);
    // Uma casca contínua aproxima o casario e o chão sem mover o céu.
    // O vale não tem mapa de profundidade: entre copas e serras a distância é estimada.
    float nearWeight = 1. - smoothstep(-.025,.065,slope);
    float inverseRadius = mix(1./72.,1./23.,smoothstep(.002,.10,-slope)) * nearWeight;
    vec3 origin = vec3(frame.probeCenter.x,1.54,frame.probeCenter.z);
    vec3 point = ray + (horizontal * inverseRadius) * (eye - origin);
    return vec2(.5 + atan(point.x,-point.z) / 6.2831853,
                .5 - atan(point.y,length(point.xz)) / radians(105.));
}

vec3 outside(vec2 uv, float film) {
    // Derivadas de U na menor distância circular, inclusive na emenda do atan.
    vec2 dx = dFdx(uv), dy = dFdy(uv);
    dx.x -= round(dx.x);
    dy.x -= round(dy.x);
    // O alfa segue a mesma projeção, mas não recebe o desfoque da película.
    float mask = textureGrad(panoramaMap,vec3(uv,0.),dx,dy).a;
    float phase = 3.1 * frame.air.x + (13. * 6.2831853) * uv.x + 33. * uv.y;
    float sway = frame.air.w + (.05 + .22 * frame.weather.x) * sin(phase);
    uv += mask * vec2(-.0011 * sway,.0008 * abs(sway));
    float blur = exp2(1.85 * film);
    dx *= blur;
    dy *= blur;
    vec3 day = vec3(0.);
    if (frame.daylight.x > 0. || frame.daylight.w > 0.)
        day = textureGrad(panoramaMap,vec3(uv,0.),dx,dy).rgb;
    vec3 valley = day * (2.6 * frame.daylight.x);
    if (frame.daylight.y > 0.)
        valley += textureGrad(panoramaMap,vec3(uv,1.),dx,dy).rgb * (1.5 * frame.daylight.y);
    if (frame.daylight.z > 0.)
        valley += textureGrad(panoramaMap,vec3(uv,2.),dx,dy).rgb * (.72 * frame.daylight.z);
    valley *= mix(vec3(1.),vec3(.32,.44,.57),frame.weather.x);
    valley += day * vec3(2.4,3.9,6.) * frame.daylight.w;
    return valley;
}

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
    vec4 detail = texture(normalMap, tex);
    vec4 albedo = texture(colorMap, tex);
#ifndef PROBE
    refine(albedo,detail,tex.xy,grainLayer,distance(eye,world));
#endif
    vec3 sky = skyLight();
    vec2 pixel = fwidth(tex.xy);
    vec4 water = vec4(0.);
    float wet = frame.weather.y;
    if (tex.z < .5) {
        if (frame.weather.x > 0.)
            water = rainOnPane(tex.xy,pixel,frame.air.x,frame.air.w,frame.weather.x);
        detail.xyz = mix(vec3(.5,.5,1.),detail.xyz,wet * (1. - .72 * water.z));
        detail.xy += .41 * water.xy;
    } else if (diffuse.z * wet > 0.) {
        // Verniz úmido junto ao vidro: preservar o relevo das fibras.
        float coat = wet * diffuse.z * (.32 + .63 * max(n.y,0.));
        albedo.rgb *= 1. - .23 * coat;
        albedo.a = mix(albedo.a,.105,coat);
        detail.xy = mix(detail.xy,vec2(.5),.55 * coat);
    }
    vec3 N = surfaceNormal(2. * detail.xyz - 1.);
    if (tex.z < .5) {
        // Só o relevo da água fica preso ao vidro, tanto na câmera quanto na probe.
        vec2 panorama = valleyUV(-V,eye);
        panorama += .023 * (detail.xy - .5) + .013 * water.xy;
        panorama.y = clamp(panorama.y,.01,.99);
        float film = clamp(wet * detail.a + .14 * frame.weather.x - .48 * water.z,0.,1.);
        vec3 glass = mix(outside(panorama,film),sky*.35,.33*film);
        glass += water.w * (.38 * sky + vec3(.045,.066,.095));
        float fresnel = .04 + .96 * pow(1. - clamp(dot(N,V),0.,1.),5.);
        outColor = vec4(glass * (1. - fresnel) * vec3(.95,1.,.98),1.);
#ifndef PROBE
        normalRough = vec4(encodeNormal(N),0.,.055 + .46*film);
        baseMetal = vec4(0.);
#endif
        return;
    }
    vec3 bias = .003 * normalize(n);
    float contact = frame.effects.y > 0. ? diffuse.x : 1.;
    vec3 ambient = sky * (.006 + .002*N.y + diffuse.y) + frame.effects.x * indirect;
    vec3 light = albedo.rgb * (1. - detail.a) * ambient * contact;
    if (dot(N,frame.sun.xyz) > 0.)
        light += shade(N,V,frame.sun.xyz,albedo.rgb,albedo.a,detail.a) * directLight() * visibility();
    if (tex.z < 1.5) {
        // O linho recebe também luz pelo avesso, com a trama ainda visível.
        light += albedo.rgb * sky * (.036 + .62*diffuse.y) * contact;
    }
    if (frame.lamp.w > 0.) {
        vec3 delta = frame.lamp.xyz - world;
        float r2 = dot(delta,delta);
        vec3 L = normalize(delta);
        float transmission = .32 + .68 * smoothstep(.32,.78,abs(L.y));
        if (dot(N,L) > 0.)
            light += shade(N,V,L,albedo.rgb,albedo.a,detail.a) * tungsten *
                     (1.21 * transmission * lampVisibility(bias - delta) / (.07 + r2));
        // O tecido da cúpula difunde a luz por dentro, sem acender a haste de metal.
        float cloth = smoothstep(.12,.22,length(delta.xz)) * (1. - smoothstep(.375,.40,length(delta.xz)));
        light += tungsten * cloth * (1. - detail.a) * exp(-9. * delta.y * delta.y) * (.64 + 1.45 * albedo.rgb);
    }
#ifndef PROBE
    float beamLight = 0.;
    if (frame.beam.w > 0.) {
        vec3 delta = frame.beam.xyz - world;
        vec3 L = normalize(delta);
        if (dot(N,L) > 0.) {
            float intensity = 14. * flashlight(world + bias) / (.24 + dot(delta,delta));
            light += shade(N,V,L,albedo.rgb,albedo.a,detail.a) * vec3(.87,.935,1.) * intensity;
            beamLight = dot(N,L) * intensity * (1. - detail.a);
        }
    }
    normalRough = vec4(encodeNormal(N),sqrt(min(1.,beamLight * .25)),albedo.a);
    baseMetal = vec4(sqrt(albedo.rgb), detail.a);
#endif
    outColor = vec4(light,1.);
}
