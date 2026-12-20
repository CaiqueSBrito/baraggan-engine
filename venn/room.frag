#version 450
#extension GL_GOOGLE_include_directive : require
#include "light.glsl"
layout(binding = 0) uniform sampler2DArray colorMap;
layout(binding = 1) uniform sampler2DArray normalMap;
layout(binding = 2) uniform sampler2DShadow depthMap;
layout(binding = 3) uniform samplerCubeShadow lampMap;
layout(binding = 4) uniform sampler2DShadow beamMap;
layout(location = 0) in vec3 world;
layout(location = 1) in vec3 n;
layout(location = 2) in vec3 tex;
layout(location = 3) in vec2 diffuse; // Oclusão e céu visível.
layout(location = 4) in vec3 shadow;
layout(location = 5) in vec3 indirect;
layout(location = 0) out vec4 outColor;
layout(location = 1) out vec4 normalRough;
layout(location = 2) out vec4 baseMetal;

vec3 surfaceNormal(vec3 detail) {
    vec3 N = normalize(n);
    vec3 a = cross(dFdy(world), N), b = cross(N, dFdx(world));
    vec2 dx = dFdx(tex.xy), dy = dFdy(tex.xy);
    vec3 t = a * dx.x + b * dy.x, v = a * dx.y + b * dy.y;
    float scale = inversesqrt(max(max(dot(t,t), dot(v,v)), 1e-18));
    scale *= sign(dot(a, dFdx(world)));
    return normalize((detail.x * t + detail.y * v) * scale + detail.z * N);
}

float visibility() {
    if (frame.sun.w == 0.) return 1.;
    // Disco no plano da luz. A fase temporal distribui a penumbra entre quadros.
    float angle = 6.2831853 * fract(dot(gl_FragCoord.xy,vec2(.75488,.56984)) + frame.screen.z*.618034);
    vec2 dir = vec2(cos(angle),sin(angle));
    vec2 stepUV = 3.25 / vec2(textureSize(depthMap, 0));
    float sum = 0.;
    for (int i=0; i<8; ++i) {
        vec2 offset = dir * stepUV * sqrt((float(i)+.5)/8.);
        sum += texture(depthMap, shadow + vec3(offset,-.0004));
        dir = mat2(-.737369,.67549,-.67549,-.737369) * dir;
    }
    return sum / 8.;
}

float lampVisibility(vec3 d) {
    float major = max(max(abs(d.x), abs(d.y)), abs(d.z));
    float z = frame.projection.z + frame.projection.w / max(major - .004, .001);
    if (frame.sun.w == 0. || z <= 0.) return 1.;
    // Filtro em torno do vetor de consulta; a amostragem cruza as bordas do cubo.
    vec3 axis = abs(d.y) < .95 * length(d) ? vec3(0,1,0) : vec3(1,0,0);
    vec3 u = normalize(cross(axis,d)), v = cross(normalize(d),u);
    float radius = major * .004;
    float sum = 0.;
    for (int i=-1; i<=1; ++i)
        for (int j=-1; j<=1; ++j)
            sum += texture(lampMap, vec4(d + (u * i + v * j) * radius, z));
    return sum / 9.;
}

float flashlight(vec3 p) {
    vec4 clip = frame.flashVP * vec4(p,1.);
    if (clip.w <= 0. || clip.z < 0.) return 0.;
    vec3 c = clip.xyz / clip.w;
    float r = dot(c.xy,c.xy);
    if (r >= 1.) return 0.;
    float cone = (1. - smoothstep(.19,1.,r)) * (.56 + .44 * exp(-7. * r));
    if (frame.sun.w == 0.) return cone;
    vec3 uv = vec3(c.xy * .5 + .5, c.z - .000025);
    vec2 stepUV = .85 / vec2(textureSize(beamMap, 0));
    float sum = 0.;
    for (int i=-1; i<=1; ++i)
        for (int j=-1; j<=1; ++j)
            sum += texture(beamMap, uv + vec3(vec2(i,j) * stepUV, 0));
    return cone * sum / 9.;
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
    vec3 V = normalize(frame.eyeExposure.xyz - world);
    vec4 detail = texture(normalMap, tex);
    vec3 N = surfaceNormal(2. * detail.xyz - 1.);
    if (tex.z < .5) {
        // O panorama acompanha o raio de visão. Só o relevo da água fica preso ao vidro.
        vec2 panorama = vec2(.5 + atan(-V.x,V.z) / 6.2831853,
                             .5 + asin(clamp(V.y,-1.,1.)) / radians(105.));
        panorama += .016 * (detail.xy - .5);
        panorama.y = clamp(panorama.y,.01,.99);
        float film = detail.a;
        vec3 valley = textureLod(colorMap,vec3(panorama,0.),1.25*film).rgb;
        vec3 glass = mix(valley,vec3(.37,.45,.52),.25*film);
        outColor = vec4(2.6*glass,1.);
        normalRough = vec4(.5 + .5*N,.09 + .42*film);
        baseMetal = vec4(0.);
        return;
    }
    vec4 albedo = texture(colorMap, tex);
    vec3 bias = .003 * normalize(n);
    float contact = frame.effects.y > 0. ? diffuse.x : 1.;
    vec3 ambient = vec3(.024,.038,.053) * (.74 + .26*N.y);
    ambient += skylightColor * diffuse.y + frame.effects.x * indirect;
    vec3 light = albedo.rgb * (1. - detail.a) * ambient * contact;
    if (dot(N,frame.sun.xyz) > 0.)
        light += shade(N,V,frame.sun.xyz,albedo.rgb,albedo.a,detail.a) * sunlight * visibility();
    if (tex.z < 1.5) {
        // O linho recebe também luz pelo avesso, com a trama ainda visível.
        light += albedo.rgb * vec3(.84,.91,.98) * (.11 + 1.9*diffuse.y) * contact;
    }
    if (frame.lamp.w > 0.) {
        vec3 delta = frame.lamp.xyz - world;
        float r2 = dot(delta,delta);
        vec3 L = normalize(delta);
        float transmission = .32 + .68 * smoothstep(.32,.78,abs(L.y));
        light += shade(N,V,L,albedo.rgb,albedo.a,detail.a) * tungsten *
                 (1.21 * transmission * lampVisibility(bias - delta) / (.07 + r2));
        // O tecido da cúpula difunde a luz por dentro, sem acender a haste de metal.
        float cloth = smoothstep(.12,.22,length(delta.xz)) * (1. - smoothstep(.375,.40,length(delta.xz)));
        light += tungsten * cloth * (1. - detail.a) * exp(-9. * delta.y * delta.y) * (.64 + 1.45 * albedo.rgb);
    }
    if (frame.beam.w > 0.) {
        vec3 delta = frame.beam.xyz - world;
        light += shade(N,V,normalize(delta),albedo.rgb,albedo.a,detail.a) * vec3(.87,.935,1.) *
                 (14. * flashlight(world + bias) / (.24 + dot(delta,delta)));
    }
    outColor = vec4(light,1.);
    normalRough = vec4(.5 + .5 * N, albedo.a);
    baseMetal = vec4(sqrt(albedo.rgb), detail.a);
}
