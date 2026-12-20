#version 450
#extension GL_GOOGLE_include_directive : require
#include "light.glsl"
layout(binding = 8) uniform sampler2D depthMap;
layout(binding = 9) uniform sampler2D lighting;
layout(binding = 10) uniform sampler2D history;
layout(location = 0) out vec4 displayColor;
layout(location = 1) out vec4 nextHistory;

vec3 toYCoCg(vec3 c) {
    return vec3(dot(c,vec3(.25,.5,.25)), .5*(c.r-c.b), .5*c.g - .25*(c.r+c.b));
}

vec3 resolve(vec2 uv, float z, vec3 color) {
    if (frame.screen.w == 0.) return color;
    // Sem movimento, acumular as coberturas subpixel mesmo nas descontinuidades
    // de profundidade. Filtrar o histórico de novo apagaria a trama dos tecidos.
    if (frame.screen.w == 2.) return mix(color,texelFetch(history,ivec2(gl_FragCoord.xy),0).rgb,.875);
    if (z >= 1.) return color;
    vec4 prev = frame.previousVP * vec4(positionAt(uv,z),1.);
    if (prev.w <= 0.) return color;
    vec2 oldUV = prev.xy * (.5/prev.w) + .5;
    if (any(notEqual(clamp(oldUV,0.,1.),oldUV))) return color;
    vec4 old = textureLod(history,oldUV,0.);
    // A profundidade do próprio histórico rejeita superfícies recém-reveladas.
    if (abs(old.a - prev.w) > max(.012, .013*prev.w)) return color;
    vec3 lo = toYCoCg(color), hi = lo;
    for (int i=-1; i<=1; ++i) {
        for (int j=-1; j<=1; ++j) {
            if (i==0 && j==0) continue;
            vec3 s = toYCoCg(textureLod(lighting,uv + vec2(i,j)/frame.screen.xy,0.).rgb);
            lo = min(lo,s);
            hi = max(hi,s);
        }
    }
    vec3 c = clamp(toYCoCg(old.rgb),lo,hi);
    vec3 clipped = vec3(c.x+c.y-c.z, c.x+c.z, c.x-c.y-c.z);
    float pixels = length((oldUV-uv)*frame.screen.xy);
    float weight = mix(.88,.55,smoothstep(1.5,16.,pixels));
    return max(vec3(0.),mix(color,clipped,weight));
}

layout(std430, binding = 16) readonly buffer Exposure { float ev; } exposure;

void main() {
    vec2 uv = gl_FragCoord.xy / frame.screen.xy;
    float z = texture(depthMap,uv).r;
    vec3 x = resolve(uv,z,texture(lighting,uv).rgb);
    // Histórico linear antes de exposição e composição do diagnóstico.
    nextHistory = vec4(x,linearDepth(z));
    x *= frame.eyeExposure.w * (frame.meter.y > 0. ? exp2(exposure.ev) : 1.);
    if (frame.effects.w > 0.) {
        vec2 q = uv - .5;
        x *= 1. - .38 * dot(q,q);
        float luma = luminance(x);
        x = mix(vec3(luma),x,.92) * mix(vec3(.91,1.,1.035),vec3(1.04,1.,.94),smoothstep(.055,.55,luma));
    }
    // Preservar a leitura da madeira na penumbra sem levantar o preto absoluto.
    vec3 mapped = clamp((x*(2.51*x+.105))/(x*(2.43*x+.665)+.14),0.,1.);
    vec3 srgb = mix(12.92 * mapped,1.055*pow(mapped,vec3(1./2.4))-.055,greaterThan(mapped,vec3(.0031308)));
    float grain = fract(52.982 * fract(dot(gl_FragCoord.xy,vec2(.06711056,.00583715)))) - .5;
    displayColor = vec4(srgb + grain * (1. + frame.effects.w) / 255.,1.);
}
