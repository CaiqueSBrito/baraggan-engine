// Escoamento de chuva sobre superfícies exteriores expostas ao céu.
// Porta procedural de Fuligem/Escoamento.shader (chuva_flow.png substituído
// por ruído), aplicado depois do detalhe base e antes de montar a normal.
#include "rain.slang"

// Assinatura de chuva_flow.png: R corrente lenta (.46), G corrente/ondulação
// média (.49) e B raro de picos curtos (.057, metade nulo); a soma GB em
// Waves é deslocada por .61 como na Unity.
float3 runoffField(float2 p) {
    float r = rainSmoothNoise(p * 2.5 + float2(3.1,7.4));
    float g = rainSmoothNoise(p * 5.5 + float2(11.3,2.6));
    float b = rainSmoothNoise(p * 24. + float2(5.7,17.9));
    return float3(r,g,.55 * smoothstep(.58,.92,b));
}

float2 runoffCurrent(float2 uv) {
    float3 f = runoffField(uv);
    return f.rg;
}

float2 runoffWaves(float2 p) {
    float3 a = runoffField(p);
    float3 b = runoffField(p.yx + .37);
    return float2(a.g + b.b,a.b + b.g) - .61;
}

// albedo.rgb é a cor difusa e albedo.a é a rugosidade no G-buffer nativo.
// tangent/bitangent são basis.t/basis.b: o gradiente do escoamento é projetado
// neles para virar inclinação de detalhe (detail.xy) em espaço local.
void exteriorWet(inout float4 albedo, inout float3 normalDetail,
                 float3 world, float3 n, float skyVisibility,
                 float3 tangent, float3 bitangent,
                 float time, float rain, float wetness) {
    float wet = saturate(wetness);
    if (wet <= 0.) return;
    // Só horizontais expostas; telhas inclinadas entram, paredes e cobertos não.
    float exposure = smoothstep(.35,.80,n.y) * smoothstep(.10,.28,skyVisibility);
    if (exposure <= 0.) return;
    float soak = wet * exposure;
    // Sem atributo de porosidade no fragmento: o critério é apenas exposição.
    albedo.rgb *= 1. - .34 * soak;
    float pool = 1., gloss = .26;
    if (frame.exterior.x > 0.) {
        // No bairro aberto a água junta nas baixas do terreno; o resto só escurece.
        float broad = .65 * rainSmoothNoise(world.xz * .31 + 5.3) + .35 * rainSmoothNoise(world.xz * 1.3 + 2.1);
        pool = smoothstep(.46,.66,broad);
        gloss = lerp(.62,.26,pool);
        // Buraco cheio de chuva: a água fica entre -.088 e -.056 m e reflete pouco.
        float hole = smoothstep(-.092,-.088,world.y) * (1. - smoothstep(-.056,-.052,world.y));
        pool = lerp(pool,1.,hole);
        gloss = lerp(gloss,.1,hole);
        // Longe, a ondulação é menor que um pixel e só cintila.
        pool = lerp(.22,1.,pool) * (1. - smoothstep(8.,30.,distance(world,frame.eyeExposure.xyz)));
    }
    albedo.a = lerp(albedo.a,min(albedo.a,gloss),soak);
    float stream = soak * saturate(rain) * pool;
    if (stream <= 0.) return;
    // Repetição de 2 por metro no plano XZ, como o _DetailMap do calçamento.
    float2 uv = world.xz * 2.;
    float2 current = runoffCurrent(uv);
    float2 velocity = (current - .5) * .12 + float2(.015,.035);
    float2 phase = frac(time * .72 + current.x * .25 + float2(0.,.5));
    float2 a = runoffWaves(uv - velocity * phase.x);
    float2 b = runoffWaves(uv - velocity * phase.y);
    float2 slope = lerp(a,b,abs(2. * phase.x - 1.));
    // Escoamento escreve .5 + inclinação*.16 em G/A; o HDRP decodifica *2 e
    // aplica _DetailNormalScale .35, resultando em .112 por unidade de slope.
    float3 gradient = float3(slope.x,0.,slope.y) * (stream * (.16 * 2. * .35));
    float2 local = float2(dot(gradient,tangent) * rsqrt(max(dot(tangent,tangent),1e-12)),
                          dot(gradient,bitangent) * rsqrt(max(dot(bitangent,bitangent),1e-12)));
    normalDetail.xy += local;
}
