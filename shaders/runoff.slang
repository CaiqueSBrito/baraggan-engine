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

// Cor e rugosidade também são usadas para sombrear os objetos refletidos.
float2 exteriorMoisture(inout float4 albedo, float3 world, float3 n, float skyVisibility,
                        float family, bool sector, float cavity, float wetness) {
    bool street = family >= 13. && family <= 15.;
    float sky = smoothstep(.10,.28,skyVisibility);
    bool simulated = frame.localClimate.w > 0.;
    bool covered = simulated && weatherCovered(world);
    float wet = saturate(max(covered ? 0. : wetness,frame.finish.air.z));
    float water = simulated && !covered ? saturate(frame.localClimate.x) : 0.;
    bool outdoors = frame.exterior.x > 0.;
    float soak = wet * (simulated ? 1. : sky) * smoothstep(.35,.80,n.y);
    if (street && outdoors) {
        // Mancha em metros: varia o asfalto escaneado sem criar calombos na normal.
        float wear = rainSmoothNoise(world.xz * .57);
        albedo.rgb *= lerp(.84,1.10,wear);
        albedo.a = saturate(albedo.a + .065 * (.5 - wear));
    }
    // Decal projetado no rodapé exposto, incluindo a marca seca deixada pela chuva.
    if (family == 6. && abs(n.y) < .25 && world.y < .54 && world.y > -.08 && skyVisibility > .015) {
        float2 face = float2(dot(world.xz,float2(-n.z,n.x)),world.y);
        float patches = rainSmoothNoise(face * float2(1.8,4.));
        float flecks = rainSmoothNoise(face * 33.);
        float rise = .045 + .32*patches + .09*(flecks-.5);
        float mud = (1. - smoothstep(.01,rise+.045,world.y)) * (.65+.35*flecks);
        albedo.rgb *= 1. - float3(.47,.55,.59)*mud;
        albedo.a = lerp(albedo.a,min(albedo.a,.61-.14*wet),mud);
    }
    if (sector && (family == 4. || family == 6.) && wet > 0. && (simulated || sky > 0.) && abs(n.y) < .3) {
        // A água escorre em faixas verticais nos minerais expostos, não nos vidros ou no metal.
        float2 face = float2(dot(world.xz,float2(-n.z,n.x)),world.y);
        float streak = rainSmoothNoise(face * float2(3.7,.48));
        float stain = wet * (simulated ? 1. : sky) * (1. - smoothstep(.1,.3,abs(n.y))) * smoothstep(.48,.78,streak);
        albedo.rgb *= 1. - float3(.24,.22,.20) * stain;
        albedo.a = lerp(albedo.a,min(albedo.a,.62),stain * .60);
    }
    if (soak <= 0. && !(family == 15. && simulated && !covered && water > 0.)) return float2(0.);
    albedo.rgb *= 1. - (street ? .19 : .34) * soak;
    if (!street) {
        float gloss = outdoors ? max(.68,albedo.a*.90) : .26;
        albedo.a = lerp(albedo.a,min(albedo.a,gloss),soak);
        return float2(0.,outdoors || covered ? 0. : soak);
    }
    if (family != 15.) {
        albedo.a *= 1. - .045 * soak;
        return float2(0.);
    }
    float2 p = world.xz;
    float shape = .72 * rainSmoothNoise(p * 1.14 + 4.7) + .28 * rainSmoothNoise(p * 4.3 + 9.1);
    // Da bacia para fora: água, umidade fosca, asfalto seco. AO não cria poça sozinho.
    float depth = .77 - cavity + (shape - .5) * .085;
    float ground = smoothstep(.92,.995,n.y);
    float ring = smoothstep(.006,.12,depth) * ground * smoothstep(.06,.55,soak);
    float puddle = smoothstep(.075,.18,depth) * ground
                 * (simulated ? smoothstep(.018,.34,water) : smoothstep(.70,.92,soak));
    if (simulated) puddle *= lerp(.78,1.,sky);
    albedo.rgb *= 1. - .53 * max(ring,puddle);
    float dampRoughness = lerp(albedo.a * (1. - .045 * soak),min(albedo.a,.64),ring);
    albedo.a = lerp(dampRoughness,.11,puddle);
    return float2(puddle,.42 * puddle * (simulated ? 1. : soak));
}

// tangent/bitangent são basis.t/basis.b; a ondulação perturba só a normal da água.
void exteriorWet(inout float4 albedo, inout float3 normalDetail,
                 float3 world, float3 n, float skyVisibility,
                 float3 tangent, float3 bitangent,
                 float family, bool sector, float cavity, float time, float rain, float wetness) {
    float2 water = exteriorMoisture(albedo,world,n,skyVisibility,family,sector,cavity,wetness);
    normalDetail.xy *= 1. - .96 * water.x;
    float stream = water.y * saturate(rain);
    if (water.x > 0.)
        stream *= 1. - smoothstep(8.,30.,distance(world,frame.eyeExposure.xyz));
    if (stream <= 0.) return;
    // Repetição de 2 por metro no plano XZ, como o _DetailMap do calçamento.
    float2 uv = world.xz * 2.;
    float2 current = runoffCurrent(uv);
    float2 velocity = (current - .5) * .12 + float2(.015,.035);
    if (frame.localClimate.w > 0.) velocity += .002 * frame.localWind.xy;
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
