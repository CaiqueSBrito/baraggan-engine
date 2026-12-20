#version 450
#extension GL_GOOGLE_include_directive : require
#include "light.glsl"
layout(binding = 0) uniform sampler2DArray colorMap;
layout(binding = 1) uniform sampler2DArray normalMap;
layout(binding = 2) uniform sampler2DShadow depthMap;
layout(location = 0) in vec3 world;
layout(location = 1) in vec3 n;
layout(location = 2) in vec3 tex;
layout(location = 3) in float occlusion;
layout(location = 4) in vec3 shadow;
layout(location = 0) out vec4 outColor;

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
    vec2 stepUV = 1. / vec2(textureSize(depthMap, 0));
    float sum = 0.;
    for (int i=-1; i<=1; ++i)
        for (int j=-1; j<=1; ++j)
            sum += texture(depthMap, shadow + vec3(vec2(i,j) * stepUV, -.00035));
    return sum / 9.;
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
    vec4 albedo = texture(colorMap, tex);
    vec4 detail = texture(normalMap, tex);
    vec3 N = surfaceNormal(2. * detail.xyz - 1.);
    vec3 V = normalize(frame.eyeExposure.xyz - world);
    vec3 delta = frame.lamp.xyz - world;
    float r2 = dot(delta,delta);
    // Penumbra fria, com o abajur como fonte principal dentro da sala.
    vec3 tungsten = vec3(1.,.475,.17) * frame.lamp.w;
    vec3 light = albedo.rgb * vec3(.037,.067,.105) * (.7 + .3 * N.y) * occlusion;
    light += shade(N,V,frame.sun.xyz,albedo.rgb,albedo.a,detail.a) * vec3(.13,.245,.4) * visibility();
    // A cúpula atenua a saída lateral; preserva as aberturas superior e inferior.
    vec3 L = normalize(delta);
    float shadeTransmission = .38 + .62 * smoothstep(.35,.75,abs(L.y));
    light += shade(N,V,L,albedo.rgb,albedo.a,detail.a) * tungsten * shadeTransmission / (.07 + r2);
    light += tungsten * (exp(-15. * r2) * 2.2 + albedo.rgb * .035 / (.2 + r2));
    if (frame.beam.w > 0.) {
        float cone = smoothstep(.82,.98,dot(-V,frame.beam.xyz));
        vec3 toEye = frame.eyeExposure.xyz - world;
        light += shade(N,V,V,albedo.rgb,albedo.a,detail.a) * vec3(.9,.95,1.) * (11. * cone / (.24 + dot(toEye,toEye)));
    }
    vec3 x = light * frame.eyeExposure.w;
    vec3 mapped = clamp((x*(2.51*x+.03))/(x*(2.43*x+.59)+.14),0.,1.);
    // A superfície UNORM também recebe o painel sRGB do ImGui.
    outColor = vec4(mix(12.92 * mapped, 1.055 * pow(mapped,vec3(1./2.4)) - .055,
                        greaterThan(mapped,vec3(.0031308))), 1.);
}
