#include "light.slang"
#include "sun.slang"
#include "lights.slang"
#include "fog.slang"
[[vk::binding(3)]] SamplerCubeShadow lampMap;
[[vk::binding(4)]] Sampler2DShadow beamMap;
[[vk::binding(8)]] Sampler2D<float4> depthMap;
[[vk::binding(17)]] Sampler3D<float4> irradiance;
[[vk::binding(24)]] SamplerCubeArrayShadow fixedMap;
[[vk::binding(25)]] Sampler3D<float4> bounceFrom;
[[vk::binding(26)]] Sampler3D<float4> bounceTo;

[[vk::binding(0,1)]] [[vk::image_format("rgba16f")]] RWTexture3D<float4> mistOut;
[[vk::binding(1,1)]] [[vk::image_format("rgba16f")]] RWTexture3D<float4> airOut;
[[vk::binding(2,1)]] Sampler3D<float4> history;
// Uma camada por pavimento: névoa, quanto dela é baixa, dentro de cômodo com a força da luz das janelas, aberto para cima.
[[vk::binding(3,1)]] Sampler2DArray<float4> roomMap;

struct Constants {
    float4x4 previous; // Vista do histórico, sem o deslocamento subpixel.
    float4 keep;       // Peso do passado (zero: sem histórico) para a luz e para a lanterna; canto do mapa de cômodos.
    float4 offset;     // Amostra da fase em colunas e fatia; W: há cópia da profundidade sem vidro.
};
[[vk::push_constant]] ConstantBuffer<Constants> pass;

static const float density = .0075;   // Extinção por metro na névoa padrão.
static const float storey = 3.;       // m
static const int storeys = 5;         // repetido em fog.hpp
static const float mapReach = 48.;    // m; lado do mapa de cômodos
static const float4 uncomputed = float4(0.,0.,0.,-1000.);
// Sem histórico: quatro posições fixas, uma por quarto de fatia.
static const float3 strata[4] = {float3(-.25,-.125,.125),float3(.25,.125,.375),float3(-.125,.25,.625),float3(.125,-.25,.875)};

groupshared float nearest[100]; // Menor z (o ponto mais distante) por coluna, com uma de borda.

float opaqueDepth(float2 uv) {
    return pass.offset.w > 0. ? opaqueMap.SampleLevel(uv,0.).r : depthMap.SampleLevel(uv,0.).r;
}
float4 opaqueDepths(float2 uv) {
    return pass.offset.w > 0. ? opaqueMap.GatherRed(uv) : depthMap.GatherRed(uv);
}
float opaqueDistance(float z) {
    return z <= 0. ? fogFar : min(linearDepth(z),fogFar);
}

struct Shelter { float amount, inside, window; };

// Densidade média entre as alturas `from` e `to`, no cômodo do ponto p.
Shelter shelterAt(float3 p, float from, float to) {
    float2 q = (p.xz - pass.keep.zw) / mapReach;
    int level = int(clamp(floor(p.y / storey),0.,float(storeys - 1)));
    float ground = storey * float(level), height = p.y - ground;
    float4 room = roomMap.SampleLevel(float3(q,float(level)),0.);
    // No vão da escada os dois pavimentos se misturam e a altura conta do piso de baixo.
    if (level > 0) {
        float4 below = roomMap.SampleLevel(float3(q,float(level - 1)),0.);
        room.rg = lerp(room.rg,below.rg,.5 * below.a * (1. - smoothstep(0.,1.,height)));
        ground -= storey * below.a;
    }
    if (room.a > 0. && height > 2.) {
        float4 above = roomMap.SampleLevel(float3(q,float(level + 1)),0.);
        room.rg = lerp(room.rg,above.rg,.5 * room.a * smoothstep(2.,3.,height));
    }
    float amount = 5.1 * room.r;
    if (room.g > 0.) {
        // 7*exp(-h/.4) soma o mesmo que uma névoa uniforme de 2,8 m de altura.
        float a = max(from - ground,0.), b = max(to - ground,0.);
        float low = abs(b - a) > .01 ? 2.8 * (exp(-2.5 * a) - exp(-2.5 * b)) / (b - a) : 7. * exp(-1.25 * (a + b));
        amount *= lerp(1.,low,room.g);
    }
    // B é zero fora e (1 + luz das janelas)/5 dentro do cômodo.
    float place = 5. * room.b;
    Shelter s = {amount,saturate(place),max(place - 1.,0.)};
    return s;
}

// Luz indireta sem direção: média das faces de cima e de baixo do volume da casa (ver room.vert.slang).
float3 stored(Sampler3D<float4> map, float3 p, int source, float slabs, bool squared) {
    float3 a = map.SampleLevel(float3(p.xy,(p.z + float(6*source + 2)) / slabs),0.).rgb;
    float3 b = map.SampleLevel(float3(p.xy,(p.z + float(6*source + 3)) / slabs),0.).rgb;
    return squared ? .5 * (a*a + b*b) : .5 * (a + b);
}
// Lugar de um ponto no volume de luz da casa mais próxima, `place`.
float3 volumeAt(float3 world, out float4 place) {
    uint width, height, depth;
    irradiance.GetDimensions(width,height,depth);
    float3 atlas = float3(width,height,depth) / float3(1.,1.,24.);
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
    place = frame.volumeLight[home];
    float3 cell = clamp((world - float3(place.x,0.,place.y)) * 4.,float3(.5),float3(frame.volumes[home].yzw) - .5);
    return (float3(frame.volumes[home].x,0.,0.) + cell) / atlas;
}
// Céu que as janelas jogam no ar deste ponto. O pré-cálculo não conta as portas: o que fecha no caminho corta. Persiana e distância contam menos do que cortariam de verdade.
float windowGlow(float3 world) {
    float4 place;
    float3 p = volumeAt(world,place);
    float seen = max(irradiance.SampleLevel(float3(p.xy,(p.z + 6.) / 24.),0.).a - .06,0.) / .94;
    if (seen <= 0.) return 0.;
    float3 up = float3(p.xy,(p.z + 2.) / 12.);
    float now = frame.bounce.z < .5 ? bounceFrom.SampleLevel(up,0.).a : bounceTo.SampleLevel(up,0.).a;
    float lit = seen * sqrt(seen);
    // Perto do vidro satura, para não lavar o cômodo.
    return lit / (1. + .6*lit) * saturate(now);
}
float3 roomLight(float3 world) {
    float4 place;
    float3 p = volumeAt(world,place);
    float3 sunBounce = stored(irradiance,p,0,24.,true);
    float3 sky = 1.8 * frame.daylight.x * sunBounce;
    if (frame.daylight.y > 0.) sky += frame.daylight.y * stored(irradiance,p,1,24.,true);
    if (frame.daylight.z > 0.) sky += frame.daylight.z * stored(irradiance,p,2,24.,true);
    float3 lamps = stored(irradiance,p,3,24.,true);
    float3 day = lerp(stored(bounceFrom,p,0,12.,false),stored(bounceTo,p,0,12.,false),frame.bounce.z);
    float3 lit = lerp(stored(bounceFrom,p,1,12.,false),stored(bounceTo,p,1,12.,false),frame.bounce.z);
    return frame.effects.x * (
        max((sky + place.z) * day - place.z,0.) * lerp(float3(1.),float3(.37,.48,.61),frame.weather.x) +
        max((sunBounce + place.z) * day - place.z,0.) * float3(.76,1.14,1.74) * frame.daylight.w +
        max((lamps + place.w) * lit - place.w,0.));
}

// Média de 1/(core + r²) no trecho do raio: sem ela, o miolo do halo cairia entre duas fatias.
float falloff(float3 lamp, float3 ray, float from, float to, float core) {
    float along = dot(lamp,ray);
    float h = rsqrt(core + max(dot(lamp,lamp) - along*along,0.));
    float a = (from - along) * h, b = (to - along) * h;
    return atan2(b - a,1. + a*b) * h / (to - from);
}

struct Sources {
    float3 sky, sun, lamp;
    float4 bulb;
};

// RGB: céu, sol e lâmpadas; A: lanterna. `from` e `to` são os extremos da fatia em metros ao longo do raio,
// `fade` apaga as fontes próximas ao ar livre e `reach`, as lâmpadas no fim do volume.
float4 scatter(Sources sources, float3 p, float3 ray, float from, float to, float inside, float fade, float reach) {
    float3 eye = frame.eyeExposure.xyz;
    bool shadows = frame.sun.w > 0.;
    float4 light = float4(0.);
    if (fade > 0.) {
        light.rgb = sources.sky;
        float clear = 1.;
        if (shadows) {
            float3 c = sunCoord(p);
            float edge = sunEdge(c.xy);
            clear = edge < 1. ? sunMap.SampleCmpLevelZero(c.xy,c.z) : 0.;
            if (edge > 0.) clear = lerp(clear,distantSun(p,float3(0.)),edge);
        }
        light.rgb += sources.sun * clear;
        if (sources.bulb.w > 0.) {
            float3 d = p - sources.bulb.xyz;
            float z = frame.projection.z + frame.projection.w / max(max(max(abs(d.x),abs(d.y)),abs(d.z)),.001);
            clear = shadows && z > 0. ? lampMap.SampleCmpLevelZero(d,z) : 1.;
            if (clear > 0.) light.rgb += sources.lamp * (clear * falloff(sources.bulb.xyz - eye,ray,from,to,.09));
        }
        light.rgb *= fade;
    }
    if (frame.beam.w > 0. && from < 10.) {
        float4 c = mul(frame.flashVP,float4(p,1.));
        float3 q = c.xyz / c.w;
        float cone = c.z > 0. ? 1. - smoothstep(.12,1.,dot(q.xy,q.xy)) : 0.;
        if (cone > 0.) {
            float clear = shadows ? beamMap.SampleCmpLevelZero(q.xy * .5 + .5,q.z) : 1.;
            light.a = .0045 * clear * cone * (1. - smoothstep(8.,10.,.5 * (from + to))) / (1. + c.w*c.w);
        }
    }
    if (reach > 0.) {
        uint2 near = lightsAt(p);
        for (uint item = near.x; item < near.x + near.y; ++item) {
            ScreenLight lamp = screenLights[lightLists[item]];
            float3 d = p - lamp.position.xyz;
            float r2 = dot(d,d), limit = lamp.color.w * lamp.color.w;
            if (lamp.position.w <= 0. || r2 >= limit) continue;
            // A mesma queda e o mesmo cone de room.frag.slang.
            float power = lamp.position.w * (1. - smoothstep(limit * (25./49.),limit,r2));
            power *= smoothstep(lamp.cone.w,lerp(lamp.cone.w,1.,.25),dot(d,lamp.cone.xyz) * rsqrt(max(r2,1e-6)));
            if (power <= 0.) continue;
            if (shadows) {
                // Luz da rua ainda sem mapa de sombra não entra nos cômodos.
                bool street = lamp.shadow.z > 0.;
                float clear = street ? 1. - inside : 1.;
                if (!street || lamp.shadow.y > 0.) {
                    float major = max(max(abs(d.x),abs(d.y)),abs(d.z));
                    float seen = fixedMap.SampleCmpLevelZero(float4(d,lamp.shadow.x),1.0041841 - .0502092 / max(major,.0501));
                    clear = street ? lerp(clear,seen,lamp.shadow.y) : seen;
                }
                power *= clear;
                if (power <= 0.) continue;
            }
            light.rgb += lamp.color.rgb * (.0024 * reach * power * falloff(lamp.position.xyz - eye,ray,from,to,.16));
        }
    }
    return light;
}

[shader("compute")]
[numthreads(8,8,1)]
void main(uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID, uint3 local : SV_GroupThreadID,
          uint index : SV_GroupIndex) {
    uint3 grid;
    mistOut.GetDimensions(grid.x,grid.y,grid.z);
    float2 size = 1. / float2(grid.xy);
    for (uint i = index; i < 100; i += 64) {
        float2 corner = float2(int2(group.xy * 8) + int2(int(i % 10),int(i / 10)) - 1);
        float z = 1.;
        for (int k = 0; k < 4; ++k) {
            float4 four = opaqueDepths((corner + .25 + .5 * float2(float(k & 1),float(k >> 1))) * size);
            z = min(z,min(min(four.x,four.y),min(four.z,four.w)));
        }
        nearest[i] = z;
    }
    GroupMemoryBarrierWithGroupSync();
    if (any(id.xy >= grid.xy)) return;
    float farthest = 1.;
    for (uint y = 0; y < 3; ++y)
        for (uint x = 0; x < 3; ++x) farthest = min(farthest,nearest[(local.y + y)*10 + local.x + x]);
    farthest = opaqueDistance(farthest);

    // Pontos do raio por metro de distância ao plano da câmera, sem o deslocamento subpixel do quadro.
    float2 uv = (float2(id.xy) + .5) * size;
    float2 still = uv - frame.output.zw / frame.screen.xy;
    float unit = frame.projection.x + frame.projection.y;
    float3 eye = frame.eyeExposure.xyz;
    float3 axis = positionAt(still,unit) - eye;
    float3 across = positionAt(still + float2(size.x,0.),unit) - eye - axis;
    float3 down = positionAt(still + float2(0.,size.y),unit) - eye - axis;
    float stretch = length(axis);
    float3 ray = axis / stretch;

    Sources sources;
    float3 sky = density * skyLight() * float3(.013,.018,.020);
    // À noite o ar mostra a janela mais do que a luz dela daria: só a raiz da diferença para o dia.
    float3 glow = skyLight();
    glow *= .016 * rsqrt(max(luminance(glow),.02) / 2.8);
    float facing = max(0.,dot(ray,frame.sun.xyz));
    facing *= facing;
    float3 sunlight = directLight();
    float ahead = .020 * facing*facing;
    sources.bulb = effectiveLamp();
    sources.lamp = frame.lampColor.rgb * (.0018 * sources.bulb.w);

    // Uma amostra não atravessa a superfície que fecha a fatia dela.
    float wall = opaqueDistance(opaqueDepth(uv));
    float phaseWall = opaqueDistance(opaqueDepth(uv + pass.offset.xy * size));
    float4 walls;
    for (int j = 0; j < 4; ++j) walls[j] = opaqueDistance(opaqueDepth(uv + strata[j].xy * size));

    bool recorded = pass.keep.x > 0.;
    float4 beforeEye = mul(pass.previous,float4(eye,1.)), beforeAxis = mul(pass.previous,float4(axis,0.));
    float4 air = float4(0.,0.,0.,1.);
    float near = 0.;
    const float weatherRate = weatherFogRate();
    const float3 weatherColor = weatherRate > 0. ? weatherFogColor() : float3(0.);
    for (int k = 0; k < fogSlices; ++k) {
        uint3 cell = uint3(id.xy,uint(k));
        if (near >= farthest) {
            mistOut[cell] = uncomputed;
            airOut[cell] = air;
            continue;
        }
        float far = fogDistance(float(k + 1)), middle = fogDistance(float(k) + .5);
        float from = near * stretch, to = far * stretch;
        float3 center = eye + axis * min(middle,near < wall ? .995 * wall : farthest);
        Shelter shelter = shelterAt(center,eye.y + near * axis.y,eye.y + far * axis.y);
        // Ao ar livre só o ar próximo aparece; o excesso de um cômodo enevoado continua a qualquer distância.
        float amount = shelter.amount, away = .5 * (from + to);
        float fade = frame.exterior.x > 0. || shelter.inside < .5 ? 1. - smoothstep(8.,10.,away) : 1.;
        if (amount > 1.) fade = (fade + amount - 1.) / amount;
        float reach = 1. - smoothstep(45.,fogFar,away);
        sources.sky = sky;
        sources.sun = sunlight * (.0045 + ahead);
        if (shelter.inside > 0. && fade > 0.) {
            sources.sun = sunlight * lerp(.0045 + ahead,shelter.window * (.010 + ahead),shelter.inside);
            sources.sky = lerp(sky,shelter.window > 0. ? glow * (shelter.window * windowGlow(center)) : float3(0.),shelter.inside);
        }

        float4 old = uncomputed;
        if (recorded) {
            float4 clip = beforeEye + middle * beforeAxis;
            if (clip.w > 0.) {
                float3 q = float3(.5 + .5 * clip.xy / clip.w,fogSlice(clip.w) / float(fogSlices));
                if (all(q >= 0.) && all(q <= 1.)) old = history.SampleLevel(q,0.);
            }
        }
        float4 light;
        if (old.a >= 0.) {
            float at = min(lerp(near,far,pass.offset.z),near < phaseWall ? .995 * phaseWall : farthest);
            float3 p = eye + (axis + pass.offset.x * across + pass.offset.y * down) * at;
            light = scatter(sources,p,ray,from,to,shelter.inside,fade,reach);
        } else {
            light = float4(0.);
            for (int j = 0; j < 4; ++j) {
                float at = min(lerp(near,far,strata[j].z),near < walls[j] ? .995 * walls[j] : farthest);
                float3 p = eye + (axis + strata[j].x * across + strata[j].y * down) * at;
                light += .25 * scatter(sources,p,ray,from,to,shelter.inside,fade,reach);
            }
        }
        // A névoa densa também devolve a luz do cômodo, em vez de só escurecê-lo.
        if (amount > 1.001) light.rgb += density * (1. - 1. / amount) * roomLight(center);
        if (old.a >= 0.) light = lerp(light,old,pass.keep.xxxy);
        mistOut[cell] = light;

        float localRate = weatherRate > 0. ? weatherRate * weatherFogExposure(center) : 0.;
        float extinction = density * amount * fade + localRate;
        float through = exp(-extinction * (to - from));
        air.rgb += air.a * .5 * (1. + through) * amount * (to - from) * (light.rgb + torch * light.a);
        if (localRate > 0.) air.rgb += air.a * (1. - through) * (localRate / extinction) * weatherColor;
        air.a *= through;
        airOut[cell] = air;
        near = far;
    }
}
