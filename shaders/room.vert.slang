#include "light.slang"
#include "surface_families.slang"
#include "wind.slang"
#include "room.slang"

struct Vertex {
    [[vk::location(0)]] float3 position;
    [[vk::location(1)]] float3 normal;
    [[vk::location(2)]] float2 uv;
    [[vk::location(3)]] float3 material;
    [[vk::location(4)]] float4 day;
    [[vk::location(5)]] float4 dusk;
    [[vk::location(6)]] float4 night;
    [[vk::location(7)]] float4 bulb;
};
[[vk::binding(17)]] Sampler3D<float4> irradiance;
[[vk::binding(25)]] Sampler3D<float4> bounceFrom;
[[vk::binding(26)]] Sampler3D<float4> bounceTo;
#ifndef ACTOR
// Pose de uma planta do PCG: mesma escala e rotação da instância 2 de Studio::Transform.
struct PlantPose { float4 positionScale; float4 rotation; };
[[vk::binding(35)]] StructuredBuffer<PlantPose> plants;
#endif

// Os corpos do elenco têm a própria variante: a casa não paga pelo que só eles usam.
#ifdef ACTOR
static const bool cast = true;
static const float gazeRange = .0075; // Repetido em deform.comp.slang.
#else
static const bool cast = false;
#endif

#include "indirect.slang"

[shader("vertex")]
Surface main(Vertex v, uint instance : SV_VulkanInstanceID) {
    Surface s;
    float3 bent = v.normal;
    const bool distant = (instance & 0x80000000u) != 0u;
    // Casa do bairro em setor próprio: transita como bloco, mas sombreia como a casa do pacote.
    const bool dwelling = (instance & 0x40000000u) != 0u;
    instance = solidSector != 0 ? 8u : (instance & 0x3fffffffu);
#ifndef ACTOR
    float2 cardData = float2(0.);
    if (instance == 2 && placement.positionScale.w > 0.) cardData = placement.rotation.zw;
    // Instâncias a partir de 1024 são plantas: a pose vem do SSBO e elas seguem como a instância 2.
    if (instance >= 1024) {
        PlantPose pose = plants[instance - 1024];
        cardData = pose.rotation.zw;
        s.world = deformAt(v.position,v.material.x,v.night,2,float4(0.),float3(0.),pose.positionScale,pose.rotation,float4(0.),bent);
        instance = 2;
    } else
#endif
    s.world = solidSector != 0 ? v.position : deform(v.position,v.material.x,v.night,instance,bent);
    s.n = bent;
    // De 8 em diante são blocos do exterior: opaco, opacidade crescente ou o complemento dela.
    bool sector = instance >= 8;
    s.sector = sector && !dwelling ? (distant ? 2u : 1u) : 0u;
    int step = sector ? int(instance) - 8 : 0;
    s.fade = step >= 256 ? -float(step - 256) / 256. : float(step) / 256.;
    float offset = cast ? float(castBase) : instance == 2 ? float(modelBase) : 0.;
    s.tex = float3(v.uv, v.material.x + offset);
    s.diffuse = float3(v.material.yz,v.dusk.a);
    s.grainLayer = cast ? 0. : round(v.day.w * 255.); // No elenco, o byte alto de day é a ruga, não a camada.
    s.auxLayer = cast ? 0. : round(v.bulb.a * 255.);
    // Luz própria no veículo depende da alimentação; as lentes (byte 32) já se recolhem apagadas.
    s.emission = !cast && rigIndex(v.night.a,instance) >= 0 && s.grainLayer != 32. ? frame.cabin.w : 1.;
#ifndef ACTOR
    if (instance == 2) {
        s.fade = cardData.x;
        // Famílias são bytes sem sinal. Valores negativos reservam a direção do cartão.
        if (s.fade > 0.) s.grainLayer = -1. - 8.*frac(cardData.y/8.);
    }
    // Solo pintado: os seis pesos vêm como três bytes LE de cada coordenada de UV, antes da interpolação.
    s.soilA = float3(0.);
    s.soilB = float3(0.);
    s.soilRow = 0u;
    if (sector && s.grainLayer == 240.) {
        uint bx = uint(round(v.uv.x)), by = uint(round(v.uv.y));
        s.soilA = float3(float(bx & 255u),float((bx >> 8) & 255u),float((bx >> 16) & 255u)) / 255.;
        s.soilB = float3(float(by & 255u),float((by >> 8) & 255u),float((by >> 16) & 255u)) / 255.;
        s.soilRow = uint(frac(v.material.x) * 8192. + .5);
        s.tex.xy = s.world.xz * float2(1.,-1.);
        s.auxLayer = 0.;
    }
#endif
#ifdef ACTOR
    // No elenco, a luz assada dá lugar ao que deform.comp.slang grava.
    s.flesh = float2(round(v.bulb.a * 255.),2. * v.day.x);
    s.gaze = (2. * v.dusk.rgb - 1.) * gazeRange;
    s.thin = v.day.y;
    s.held = instance == 4 ? 1. : 0.;
    s.crease = v.day.w;
    // bulb.r é a rugosidade, e bulb.g, o limiar do recorte.
    s.cutout = v.bulb.g;
    s.cutoutRoughness = v.bulb.r;
    s.marks = float4(v.night.rgb,v.day.z);
    s.rest = float4(0.);
    if (v.material.z != 1.) {
        uint3 dusk = uint3(255. * v.dusk.rgb + .5);
        uint plane = uint(v.material.z);
        float3 place = float3(float2(plane & 4095u,plane >> 12) / 4095.,float(dusk.y | (dusk.z << 8)) / 65535.);
        s.rest = float4(2. * place - 1.,v.dusk.r);
    }
#endif
    // Vidro da casa (1), dos modelos Studio (2, byte 58) e dos setores (família da superfície).
    s.blend = instance == 1 || (instance == 2 && v.bulb.b > .5) ||
              (sector && s.grainLayer == exteriorGlassFamily) ? 1. : 0.;
    float3 sunBounce, lampBounce;
    uint width, height, depth;
    irradiance.GetDimensions(width,height,depth);
    float3 atlas = float3(width,height,depth) / float3(1,1,24);
    // A casa que contém o ponto ou, fora de todas, a mais próxima.
    int home = 0;
    float gap = 1e9;
    for (int i = 0; i < frame.debug.y && gap > 0.; ++i) {
        float3 local = (s.world - float3(frame.volumeLight[i].x,0.,frame.volumeLight[i].y)) * 4.;
        float away = length(local - clamp(local,float3(0.),float3(frame.volumes[i].yzw)));
        if (away < gap) {
            gap = away;
            home = i;
        }
    }
    float3 size = float3(frame.volumes[home].yzw);
    float3 corner = float3(frame.volumes[home].x,0.,0.);
    float2 least = frame.volumeLight[home].zw;
    float3 cell = (s.world - float3(frame.volumeLight[home].x,0.,frame.volumeLight[home].y)) * 4.;
    if (solidSector == 0 && (v.night.a > 0. || (instance >= 2 && !sector))) {
        float3 p = (corner + clamp(cell,float3(.5),size-.5)) / atlas;
        float4 sky = ambientCube(p,bent,0);
        s.diffuse.y = sky.a;
        sunBounce = sky.rgb;
        s.indirect = sky.rgb * (dayBounce * frame.daylight.x);
        if (frame.daylight.y > 0.) s.indirect += ambientCube(p,bent,1).rgb * frame.daylight.y;
        if (frame.daylight.z > 0.) s.indirect += ambientCube(p,bent,2).rgb * frame.daylight.z;
        lampBounce = ambientCube(p,bent,3).rgb;
    } else {
        sunBounce = v.day.rgb * v.day.rgb;
        s.indirect = sunBounce * (dayBounce * frame.daylight.x) + v.dusk.rgb * v.dusk.rgb * frame.daylight.y
                 + v.night.rgb * v.night.rgb * frame.daylight.z;
        lampBounce = v.bulb.rgb * v.bulb.rgb;
    }
    // Meia célula para fora da superfície: a parede não mistura os dois lados.
    float3 front = (corner + clamp(cell + .5*bent,float3(.5),size-.5)) / atlas;
    // Fora da grade não há cálculo: em um metro, vale o pré-cálculo, com as lâmpadas seguindo a principal
    // e, nos blocos do exterior, a iluminação da rua.
    float away = saturate(.25*gap);
    float4 day = float4(1.);
    float3 lamps = float3(sector && !dwelling ? frame.exterior.z : float(frame.debug.z));
    if (away < 1.) {
        day = lerp(changed(front,bent,0),day,away);
        lamps = lerp(changed(front,bent,1).rgb,lamps,away);
    }
    s.diffuse.y = saturate(s.diffuse.y * day.a);
    s.indirect = indirectGain() * relit(s.indirect,day.rgb,least.x) * lerp(float3(1.),float3(.37,.48,.61),frame.weather.x)
             + relit(sunBounce,day.rgb,least.x) * float3(.76,1.14,1.74) * frame.daylight.w
             + relit(lampBounce,lamps,least.y);
    s.shadow = sunCoord(s.world + .004 * bent);
#ifdef PROBE
    s.position = mul(placement.vp, float4(s.world,1.));
#else
    s.position = projectWorld(s.world);
#endif
    return s;
}
