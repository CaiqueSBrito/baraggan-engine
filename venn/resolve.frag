#version 450
#extension GL_GOOGLE_include_directive : require
#include "light.glsl"
layout(binding = 7) uniform sampler2D pigments;
layout(binding = 8) uniform sampler2D depthMap;
layout(binding = 9) uniform sampler2D lighting;
layout(binding = 10) uniform sampler2D history;
layout(location = 0) out vec4 displayColor;
layout(location = 1) out vec4 nextHistory;

vec3 toYCoCg(vec3 c) {
    return vec3(dot(c,vec3(.25,.5,.25)), .5*(c.r-c.b), .5*c.g - .25*(c.r+c.b));
}

vec3 resolve(vec2 uv, float z, vec3 color, bool glass) {
    if (frame.screen.w == 0.) return color;
    // Não arrastar um clarão por vários quadros após a descarga.
    float confidence = 1. / (1. + 16. * frame.weather.w);
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    // A água corre independentemente da reprojeção da câmera.
    if (glass) confidence *= .78 - .43 * frame.weather.x;
    if (frame.screen.w == 2.) {
        vec4 old = texelFetch(history,pixel,0);
        // Uma dobra do linho pode revelar o vidro mesmo com a câmera fixa.
        if ((old.a < 0.) != glass) return color;
        return mix(color,old.rgb,.875 * confidence);
    }
    if (z >= 1.) return color;
    vec4 prev = frame.previousVP * vec4(positionAt(uv,z),1.);
    if (prev.w <= 0.) return color;
    vec2 oldUV = prev.xy * (.5/prev.w) + .5;
    if (any(notEqual(clamp(oldUV,0.,1.),oldUV))) return color;
    vec4 old = textureLod(history,oldUV,0.);
    // A profundidade do próprio histórico rejeita superfícies recém-reveladas.
    if ((old.a < 0.) != glass || abs(abs(old.a) - prev.w) > max(.012, .013*prev.w)) return color;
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
    return max(vec3(0.),mix(color,clipped,weight * confidence));
}

layout(std430, binding = 16) readonly buffer Exposure { float ev; } exposure;

void main() {
    vec2 uv = gl_FragCoord.xy / frame.screen.xy;
    if (frame.debug.x != 0) {
        vec3 color = texture(lighting,uv).rgb;
        if (frame.debug.x == 8) {
            // Uma camada é fria; o limite da escala é 32 fragmentos.
            float count = color.r;
            float heat = clamp(log2(max(1.,count)) / 5.,0.,1.);
            color = count == 0. ? vec3(0.) : mix(vec3(.08,.35,1.),vec3(1.,.15,.04),heat);
        } else if (frame.debug.x == 6 || frame.debug.x == 7) {
            color = sqrt(color / (color + .16));
        }
        displayColor = vec4(color,1.);
        nextHistory = vec4(0.);
        return;
    }
    float z = texture(depthMap,uv).r;
    // Sem pigmento difuso no vidro. Guardar o movimento no sinal da profundidade
    // para rejeitar também o caso inverso: a cortina passa na frente do vidro.
    bool glass = z < 1. && frame.weather.z > 0. && texelFetch(pigments,ivec2(gl_FragCoord.xy),0).rgb == vec3(0.);
    vec3 x = resolve(uv,z,texture(lighting,uv).rgb,glass);
    // Histórico linear antes de exposição e composição do diagnóstico.
    nextHistory = vec4(x,glass ? -linearDepth(z) : linearDepth(z));
    x *= frame.eyeExposure.w * (frame.meter.y > 0. ? exp2(exposure.ev) : 1.);
    if (frame.effects.w > 0.) {
        vec2 q = uv - .5;
        x *= 1. - .38 * dot(q,q);
        float luma = luminance(x);
        // Fuligem: sombras de petróleo, médios de madeira e fontes quentes.
        // A névoa fria cresce com a chuva; o branco do clarão não vira âmbar.
        float shadow = 1. - smoothstep(.018,.17,luma);
        float high = smoothstep(.23,1.1,luma) * (1. - frame.daylight.w);
        vec3 balance = vec3(1.) + vec3(-.105,.012,.082) * shadow
                     + vec3(.055,.006,-.073) * high;
        float saturation = .97 - .10 * frame.weather.x - .085 * shadow;
        x = mix(vec3(luma),x,saturation) * balance;
        // Reduzir a saturação das altas luzes sem apagar os meios-tons.
        x = mix(x,vec3(luma),.38 * smoothstep(.85,4.,luma));
    }
    // Preservar a leitura da madeira na penumbra sem levantar o preto absoluto.
    vec3 mapped = clamp((x*(2.51*x+.105))/(x*(2.43*x+.665)+.14),0.,1.);
    vec3 srgb = mix(12.92 * mapped,1.055*pow(mapped,vec3(1./2.4))-.055,greaterThan(mapped,vec3(.0031308)));
    float grain = fract(52.982 * fract(dot(gl_FragCoord.xy,vec2(.06711056,.00583715)))) - .5;
    displayColor = vec4(srgb + grain * (1. + frame.effects.w) / 255.,1.);
}
