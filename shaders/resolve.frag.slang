#include "light.slang"
[[vk::binding(7)]] Sampler2D<float4> pigments;
[[vk::binding(8)]] Sampler2D<float4> depthMap;
[[vk::binding(9)]] Sampler2D<float4> lighting;
[[vk::binding(10)]] Sampler2D<float4> history;
[[vk::binding(16)]] StructuredBuffer<float> exposure;
[[vk::binding(23)]] Sampler2D<float4> bloom;

struct Output {
    float4 displayColor : SV_Target0;
#ifndef RECONSTRUCTED
    float4 nextHistory : SV_Target1;
#endif
};

float3 toYCoCg(float3 c) {
    return float3(dot(c,float3(.25,.5,.25)), .5*(c.r-c.b), .5*c.g - .25*(c.r+c.b));
}

// Prende o histórico às cores vizinhas, com a folga pedida, para um corpo em movimento não deixar rastro.
float3 clip(float2 uv, float3 color, float3 old, float slack) {
    float3 lo = toYCoCg(color), hi = lo;
    for (int i=-1; i<=1; ++i) {
        for (int j=-1; j<=1; ++j) {
            if (i==0 && j==0) continue;
            float3 s = toYCoCg(lighting.SampleLevel(uv + float2(i,j)/frame.screen.xy,0.).rgb);
            lo = min(lo,s);
            hi = max(hi,s);
        }
    }
    float3 room = slack*(hi-lo);
    float3 c = clamp(toYCoCg(old),lo-room,hi+room);
    return float3(c.x+c.y-c.z, c.x+c.z, c.x-c.y-c.z);
}

float3 resolve(int2 pixel, float2 uv, float z, float3 color, bool glass) {
    if (frame.screen.w == 0.) return color;
    // Não arrastar um clarão por vários quadros após a descarga.
    float confidence = 1. / (1. + 16. * frame.weather.w);
    // A água corre independentemente da reprojeção da câmera.
    if (glass) confidence *= .78 - .43 * frame.weather.x;
    if (frame.screen.w == 2.) {
        float4 old = history.Load(int3(pixel,0));
        // Uma dobra do linho pode revelar o vidro mesmo com a câmera fixa.
        if ((old.a < 0.) != glass) return color;
        // A folga mantém o acúmulo da cena parada; só cai o que não pertence mais a este ponto.
        return max(float3(0.),lerp(color,clip(uv,color,old.rgb,.25),.875 * confidence));
    }
    if (z <= 0.) return color;
    float4 prev = projectBefore(positionAt(uv,z));
    if (prev.w <= 0.) return color;
    float2 oldUV = prev.xy * (.5/prev.w) + .5;
    if (any(clamp(oldUV,0.,1.) != oldUV)) return color;
    float4 old = history.SampleLevel(oldUV,0.);
    // A profundidade do próprio histórico rejeita superfícies recém-reveladas.
    if ((old.a < 0.) != glass || abs(abs(old.a) - prev.w) > max(.012, .013*prev.w)) return color;
    float pixels = length((oldUV-uv)*frame.screen.xy);
    float weight = lerp(.88,.55,smoothstep(1.5,16.,pixels));
    return max(float3(0.),lerp(color,clip(uv,color,old.rgb,0.),weight * confidence));
}

[shader("fragment")]
Output main(float4 position : SV_Position) {
    Output result;
    int2 pixel = int2(position.xy);
    float2 uv = position.xy / frame.output.xy;
    if (frame.debug.x != 0) {
        float3 color = lighting.Sample(uv).rgb;
        if (frame.debug.x == 8) {
            // Uma camada é fria; o limite da escala é 32 fragmentos.
            float count = color.r;
            float heat = clamp(log2(max(1.,count)) / 5.,0.,1.);
            color = count == 0. ? float3(0.) : lerp(float3(.08,.35,1.),float3(1.,.15,.04),heat);
        } else if (frame.debug.x == 6 || frame.debug.x == 7) {
            color = sqrt(color / (color + .16));
        }
        result.displayColor = float4(color,1.);
#ifndef RECONSTRUCTED
        result.nextHistory = float4(0.);
#endif
        return result;
    }
#ifdef RECONSTRUCTED
    // A reconstrução já escreveu o quadro linear no tamanho da saída.
    float3 x = max(float3(0.),history.Load(int3(pixel,0)).rgb);
#else
    float z = depthMap.Sample(uv).r;
    // Sem pigmento difuso no vidro. Guardar o movimento no sinal da profundidade
    // para rejeitar também o caso inverso: a cortina passa na frente do vidro.
    bool glass = z > 0. && frame.weather.z > 0. && all(pigments.Load(int3(pixel,0)).rgb == 0.);
    float3 x = resolve(pixel,uv,z,lighting.Sample(uv).rgb,glass);
    // Histórico linear antes de exposição e composição do diagnóstico.
    result.nextHistory = float4(x,glass ? -linearDepth(z) : linearDepth(z));
#endif
    x *= frame.eyeExposure.w * (frame.meter.y > 0. ? exp2(exposure[0]) : 1.);
    // Difusão das altas luzes (frame.bloom.x intensidade; frame.bloom.y desliga/liga o efeito).
    if (frame.bloom.x > 0. && frame.bloom.y > 0.) x += bloom.Sample(uv).rgb * frame.bloom.x;
    if (frame.effects.w > 0.) {
        float2 q = uv - .5;
        x *= 1. - .38 * dot(q,q);
        float luma = luminance(x);
        // Ao ar livre: sombras mais densas, com piso para a fachada continuar legível, e altas luzes contidas.
        float pull = frame.finish.air.y * frame.exterior.w;
        if (pull > 0.) {
            float curve = clamp(pow(max(luma,1e-4) / .16,.16 * pull),.74,1.16);
            x *= curve;
            luma *= curve;
        }
        // Fuligem: sombras de petróleo, médios de madeira e fontes quentes.
        // A névoa fria cresce com a chuva; o branco do clarão não vira âmbar.
        float shadow = 1. - smoothstep(.018,.17,luma);
        float high = smoothstep(.23,1.1,luma) * (1. - frame.daylight.w);
        float3 balance = float3(1.) + (float3(-.050,.008,.035) + float3(-.028,.004,.026) * pull) * shadow
                     + float3(.055,.006,-.073) * high;
        float saturation = .97 - .10 * frame.weather.x - .085 * shadow - .15 * pull * frame.daylight.y;
        x = lerp(float3(luma),x,saturation) * balance;
        // Reduzir a saturação das altas luzes sem apagar os meios-tons.
        x = lerp(x,float3(luma),.38 * smoothstep(.85,4.,luma));
    }
    // ACES Filmic contínuo, inclusive na passagem da rua para o interior.
    x = max(x,float3(0.));
    float3 mapped = saturate(x*(2.51*x+.03)/(x*(2.43*x+.59)+.14));
    float3 srgb = toSrgb(mapped);
    float grain = frac(52.982 * frac(dot(position.xy,float2(.06711056,.00583715)))) - .5;
    result.displayColor = float4(srgb + grain * (1. + frame.effects.w) / 255.,1.);
    return result;
}
