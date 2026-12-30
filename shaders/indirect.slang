// Luz indireta de um ponto e a fração de céu visível: o vértice e o raio de reflexo usam este mesmo código.
// Os bindings irradiance, bounceFrom e bounceTo são declarados antes do include.

// Ganho do rebatimento diurno: sem ele as lâmpadas dominam e o dia parece noite.
static const float dayBounce = 1.8;

// Seis faces por fonte empilhadas em Z, com interpolação trilinear
// entre células, nunca entre faces. O alfa diurno mede o céu visível.
float4 ambientCube(float3 p, float3 n, int source) {
    float4 sum = float4(0.);
    for (int axis = 0; axis < 3; ++axis) {
        float weight = n[axis] * n[axis];
        if (weight == 0.) continue;
        int face = 2*axis + int(n[axis] < 0.);
        float3 uv = float3(p.xy, (p.z + float(6*source + face)) / 24.);
        float4 light = irradiance.SampleLevel(uv,0.);
        sum += weight * float4(light.rgb * light.rgb, light.a);
    }
    return sum;
}

// Razão entre a luz indireta de agora e a pré-calculada, nas mesmas faces.
float4 changed(float3 p, float3 n, int source) {
    float4 sum = float4(0.);
    for (int axis = 0; axis < 3; ++axis) {
        float weight = n[axis] * n[axis];
        if (weight == 0.) continue;
        int face = 2*axis + int(n[axis] < 0.);
        float3 uv = float3(p.xy, (p.z + float(6*source + face)) / 12.);
        if (frame.bounce.z < 1.) sum += weight * (1. - frame.bounce.z) * bounceFrom.SampleLevel(uv,0.);
        if (frame.bounce.z > 0.) sum += weight * frame.bounce.z * bounceTo.SampleLevel(uv,0.);
    }
    return sum;
}
// A luz mínima mantém a razão finita onde o pré-cálculo não tinha luz.
float3 relit(float3 light, float3 ratio, float least) {
    return max((light + least) * ratio - least, float3(0.));
}

struct Bounce {
    float3 indirect; // Luz indireta final do ponto.
    float sky;       // Céu visível, já com a razão diurna.
};

// Luz indireta do ponto: a casa que o contém ou, fora de todas, a mais próxima.
// `skyOpen` é o céu que o vértice trazia antes do cálculo; `day`, `dusk`, `night` e `bulb` são os
// canais assados do vértice, que o raio recebe interpolados.
[ForceInline]
Bounce bounceAt(float3 world, float3 bent, uint instance, float skyOpen, float4 day, float4 dusk, float4 night, float4 bulb) {
    bool sector = instance >= 8;
    float3 sunBounce, lampBounce;
    uint width, height, depth;
    irradiance.GetDimensions(width,height,depth);
    float3 atlas = float3(width,height,depth) / float3(1,1,24);
    // A casa que contém o ponto ou, fora de todas, a mais próxima.
    int home = 0;
    float gap = 1e9;
    for (int i = 0; i < frame.debug.y && gap > 0.; ++i) {
        float3 local = (world - float3(frame.volumeLight[i].x,0.,frame.volumeLight[i].y)) * 4.;
        float away = length(local - clamp(local,float3(0.),float3(frame.volumes[i].yzw)));
        if (away < gap) {
            gap = away;
            home = i;
        }
    }
    float3 size = float3(frame.volumes[home].yzw);
    float3 corner = float3(frame.volumes[home].x,0.,0.);
    float2 least = frame.volumeLight[home].zw;
    float3 cell = (world - float3(frame.volumeLight[home].x,0.,frame.volumeLight[home].y)) * 4.;
    float sky = skyOpen;
    float3 indirect;
    if (night.a > 0. || (instance >= 2 && !sector)) {
        float3 p = (corner + clamp(cell,float3(.5),size-.5)) / atlas;
        float4 skyCube = ambientCube(p,bent,0);
        sky = skyCube.a;
        sunBounce = skyCube.rgb;
        indirect = skyCube.rgb * (dayBounce * frame.daylight.x);
        if (frame.daylight.y > 0.) indirect += ambientCube(p,bent,1).rgb * frame.daylight.y;
        if (frame.daylight.z > 0.) indirect += ambientCube(p,bent,2).rgb * frame.daylight.z;
        lampBounce = ambientCube(p,bent,3).rgb;
    } else {
        sunBounce = day.rgb * day.rgb;
        indirect = sunBounce * (dayBounce * frame.daylight.x) + dusk.rgb * dusk.rgb * frame.daylight.y
                 + night.rgb * night.rgb * frame.daylight.z;
        lampBounce = bulb.rgb * bulb.rgb;
    }
    // Meia célula para fora da superfície: a parede não mistura os dois lados.
    float3 front = (corner + clamp(cell + .5*bent,float3(.5),size-.5)) / atlas;
    // Fora da grade não há cálculo: em um metro, vale o pré-cálculo, com as lâmpadas seguindo a principal
    // e, nos blocos do exterior, a iluminação da rua.
    float away = saturate(.25*gap);
    float4 ratio = float4(1.);
    float3 lamps = float3(sector ? frame.exterior.z : float(frame.debug.z));
    if (away < 1.) {
        ratio = lerp(changed(front,bent,0),ratio,away);
        lamps = lerp(changed(front,bent,1).rgb,lamps,away);
    }
    Bounce result;
    result.sky = saturate(sky * ratio.a);
    result.indirect = indirectGain() * relit(indirect,ratio.rgb,least.x) * lerp(float3(1.),float3(.37,.48,.61),frame.weather.x)
             + relit(sunBounce,ratio.rgb,least.x) * float3(.76,1.14,1.74) * frame.daylight.w
             + relit(lampBounce,lamps,least.y);
    return result;
}
