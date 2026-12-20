layout(std140, binding = 15) uniform Frame {
    mat4 viewProjection;
    mat4 inverseVP;
    mat4 previousVP;
    mat4 sunVP;
    mat4 flashVP;
    vec4 eyeExposure;
    vec4 lamp;
    vec4 sun;
    vec4 beam;
    vec4 effects;     // Indireta, oclusão, reflexos, atmosfera.
    vec4 screen;      // Largura, altura, fase, histórico (0: inválido, 1: móvel, 2: imóvel).
    vec4 projection;  // Coeficientes A, B de z = A + B/distância (câmera e cubo).
    vec4 air;         // Tempo da poeira, escala da projeção em X e Y, período.
    vec4 meter;       // Δt, exposição automática, reinício, fase temporal ativa.
    vec4 probeCenter;
} frame;

#include "../scene/daylight.glsl"

float luminance(vec3 c) {
    return dot(c,vec3(.2126,.7152,.0722));
}

// Normal octaédrica em RG; B fica disponível para a contribuição da lanterna.
vec2 signs(vec2 v) {
    return mix(vec2(-1.),vec2(1.),greaterThanEqual(v,vec2(0.)));
}
vec2 encodeNormal(vec3 n) {
    n /= dot(abs(n),vec3(1.));
    return .5 + .5 * (n.z < 0. ? (1. - abs(n.yx))*signs(n.xy) : n.xy);
}
vec3 decodeNormal(vec2 rg) {
    vec2 f = rg * 2. - 1.;
    vec3 n = vec3(f,1. - abs(f.x) - abs(f.y));
    n.xy -= signs(f) * max(-n.z,0.);
    return normalize(n);
}

vec3 sunCoord(vec3 p) {
    return (frame.sunVP * vec4(p,1.)).xyz * vec3(.5,.5,1.) + vec3(.5,.5,0);
}

float linearDepth(float z) {
    return frame.projection.y / (z - frame.projection.x);
}

vec3 positionAt(vec2 uv, float z) {
    vec4 p = frame.inverseVP * vec4(uv * 2. - 1., z, 1.);
    return p.xyz / p.w;
}
