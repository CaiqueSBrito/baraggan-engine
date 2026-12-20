layout(std140, binding = 11) uniform Frame {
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
    vec4 air;         // Tempo da poeira, escala da projeção em X e Y.
} frame;

const vec3 tungsten = vec3(1., .455, .155);
#include "../scene/daylight.glsl"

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
