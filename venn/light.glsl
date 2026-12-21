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
    vec4 air;         // Tempo em segundos, escala da projeção em X e Y, rajada.
    vec4 meter;       // Δt, exposição automática, reinício, fase temporal ativa.
    vec4 probeCenter;
    vec4 daylight;    // Pesos de dia, entardecer, noite; pulso do relâmpago.
    vec4 weather;     // Chuva, umidade acumulada, tempo em movimento, variação do pulso.
    vec4 motion[32];  // Rotação e deslocamento XZ de portas, mesa e poltrona.
    vec4 sunScale;    // XY: UV por metro; Z: profundidade ortográfica em metros.
    vec4 probeExtent;
    vec4 gridOrigin;
    ivec4 pages[16];  // >= 0: camada residente; < 0: -(miniatura + 1).
    ivec4 debug;      // X: modo diagnóstico; Z: circuito das luzes pré-calculadas.
    vec4 lights[32];  // debug.y fontes ativas, XYZ em metros e potência em W.
} frame;

#include "../scene/daylight.glsl"

// O clarão é uma fonte exterior: entra pelas mesmas aberturas que o céu
// e a luz direcional. O abajur e a lanterna não mudam com o clima.
vec3 skyLight() {
    vec3 sky = frame.daylight.x * skyColor(0) + frame.daylight.y * skyColor(1) + frame.daylight.z * skyColor(2);
    return sky * mix(vec3(1.),vec3(.46,.56,.68),frame.weather.x)
         + frame.daylight.w * vec3(2.15,3.25,5.1);
}
vec3 directLight() {
    vec3 sun = frame.daylight.x * sunColor(0) + frame.daylight.y * sunColor(1) + frame.daylight.z * sunColor(2);
    return sun * (1. - .91 * frame.weather.x) + frame.daylight.w * vec3(6.8,9.4,13.);
}

float luminance(vec3 c) {
    return dot(c,vec3(.2126,.7152,.0722));
}

// Consulta do próprio sampler; laranja distingue a miniatura em streaming.
vec3 mipColor(float lod, bool thumbnail) {
    vec3 tint = thumbnail ? vec3(1.,.46,.13) : vec3(.20,.72,1.);
    return tint * (.25 + .75 * clamp(lod / (thumbnail ? 8. : 10.),0.,1.));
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
