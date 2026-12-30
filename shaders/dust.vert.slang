#include "../src/render/dust.hpp"
#include "light.slang"
#include "geometry.slang"

// Quad fora da tela: descartado na clipagem sem gerar fragmentos.
Geometry dustDiscard() {
    Geometry g;
    g.position = float4(2.,2.,2.,1.);
    g.uv = float2(0.);
    g.axis = float3(0.);
    g.weight = 0.;
    return g;
}

// Impulso procedural dos pés: direção da deriva mais afastamento radial.
float3 dustPush(float3 world) {
    float3 away = world - frame.dustFeet.xyz;
    away.y -= clamp(away.y,0.,1.8);
    float d2 = dot(away,away);
    if (d2 >= DUST_FEET_REACH) return world;
    return world + (frame.dustMotion.xyz * .40 + away * frame.dustMotion.w) *
                   (frame.dustFeet.w * (DUST_FEET_REACH - d2));
}

uint dustMix(uint x) {
    x ^= x >> 16u;
    x *= 0x7feb352du;
    x ^= x >> 15u;
    x *= 0x846ca68bu;
    x ^= x >> 16u;
    return x;
}

float dustRandom(uint seed, uint stream) {
    uint h = dustMix(seed ^ dustMix(stream * 0x9e3779b9u + 0x85ebca6bu));
    return float(h & 0xffffffu) / 16777216.;
}

// O mínimo em pixels evita cintilação à distância sem uniformizar os grãos.
float2 dustExtent(float size, float depth) {
    float2 projected = (.0008 + .0017*size*size) * frame.air.yz;
    float2 pixel = 2.*max(depth,0.)/frame.screen.xy;
    return 1.15 * clamp(projected,(.82 + .34*size)*pixel,2.5*pixel);
}

// Faixa da lanterna: células de 1 m presas ao mundo em volta do foco, com
// vida, deriva lenta e fade por distância à câmera. Fora do cone, quad degenerado.
Geometry dustPortable(float2 uv, uint index) {
    if (frame.beam.w <= 0.) return dustDiscard();
    uint ix = index & 7u;
    uint iy = (index >> 3u) & 7u;
    uint iz = (index >> 6u) & 7u;
    int3 center = int3(floor(frame.beam.xyz / DUST_PORTABLE_CELL + .5));
    int3 cell = center + int3(int(ix) - 4, int(iy) - 4, int(iz) - 4);
    uint h = dustMix(uint(cell.x) * 0x9e3779b9u ^
                     dustMix(uint(cell.y) * 0x85ebca6bu ^
                             dustMix(uint(cell.z) * 0xc2b2ae35u)));
    if (dustRandom(h,0u) >= .70) return dustDiscard();
    float3 world = (float3(cell) + float3(dustRandom(h,1u),dustRandom(h,2u),dustRandom(h,3u))) *
                   DUST_PORTABLE_CELL;
    float t = frame.air.x;
    float size = dustRandom(h,4u);
    float life = lerp(6.,19.,dustRandom(h,5u));
    float age = frac((t + life*dustRandom(h,6u)) / life) * life;
    float fade = smoothstep(0.,.5,age) * smoothstep(0.,.5,life-age);
    float phaseA = 6.2831853 * dustRandom(h,7u);
    float phaseB = 6.2831853 * dustRandom(h,8u);
    world += float3(.022*sin(t*.29+phaseA), .010*sin(t*.21+phaseB),
                    .020*cos(t*.33+phaseA+phaseB));
    if (frame.dustFeet.w > 0.) world = dustPush(world);
    float4 focus = mul(frame.flashVP, float4(world,1.));
    if (focus.w < DUST_PORTABLE_MIN_DEPTH || focus.w > DUST_PORTABLE_MAX_DEPTH || focus.w <= 0.)
        return dustDiscard();
    float3 q = focus.xyz / focus.w;
    if (dot(q.xy,q.xy) > 1.) return dustDiscard();
    float4 clip = projectWorld(world);
    if (clip.w <= .05) return dustDiscard();
    float3 fromEye = world - frame.eyeExposure.xyz;
    float distanceFade = clamp(dot(fromEye,fromEye)*2. - .25,0.,1.);
    float depthFade = smoothstep(DUST_PORTABLE_MIN_DEPTH,DUST_PORTABLE_MIN_DEPTH+.2,focus.w) *
                      (1. - smoothstep(DUST_PORTABLE_MAX_DEPTH-.3,DUST_PORTABLE_MAX_DEPTH,focus.w));
    float weight = (.36 + .64*size) * fade * distanceFade * depthFade;
    if (weight <= .001) return dustDiscard();
    float2 extent = dustExtent(size,clip.w);
    Geometry g;
    g.uv = uv;
    g.axis = world;
    g.weight = DUST_PORTABLE_FLAG + weight;
    g.position = clip + float4(uv * extent,0.,0.);
    return g;
}

// Faixa de fratura: 18 partículas por face (30 no colapso), sem alocação por
// quadro. O sinal negativo de weight leva o material ao fragmento.
Geometry dustBreach(float2 uv, uint slot) {
    uint event = slot / DUST_BREACH_PARTICLES;
    uint particle = slot % DUST_BREACH_PARTICLES;
    float4 centerStart = frame.dustBreach[event * 2u];
    float4 surface = frame.dustBreach[event * 2u + 1u];
    int packed = int(surface.w + .5);
    if (packed <= 0 || centerStart.w <= -1e8 || centerStart.w > 1e8) return dustDiscard();
    uint flags = uint(packed) & 15u;
    bool mineral = (flags & 1u) != 0u;
    bool collapse = (flags & 2u) != 0u;
    bool blind = (flags & 4u) != 0u;
    bool back = (flags & 8u) != 0u;
    if (!collapse && particle >= 18u) return dustDiscard();
    uint seed = (uint(packed) >> 4u) ^ (particle * 0x9e3779b9u);
    float life = collapse ? lerp(.65,1.26,dustRandom(seed,1u)) : lerp(.35,.84,dustRandom(seed,1u));
    float age = frame.air.x - centerStart.w;
    if (age < 0. || age >= life) return dustDiscard();
    float t = age / life;
    float3 up = float3(0.,1.,0.);
    float3 eject = surface.xyz;
    float3 span;
    float3 across;
    if (collapse) {
        span = float3(1.,0.,0.);
        across = float3(0.,0.,1.);
    } else {
        float h2 = eject.x*eject.x + eject.z*eject.z;
        float3 n = h2 > 1e-6 ? float3(eject.x,0.,eject.z)/sqrt(h2) : float3(0.,0.,1.);
        span = float3(n.z,0.,-n.x);
        across = float3(-span.z,0.,span.x);
    }
    float spread = collapse ? .95 : (blind ? .048 : (back ? .19 : .14));
    float3 origin = centerStart.xyz +
                    span * lerp(-spread,spread,dustRandom(seed,2u)) +
                    up * lerp(-.04,collapse ? .35 : .11,dustRandom(seed,3u));
    float3 velocity = eject * lerp(.31,.93,dustRandom(seed,4u)) +
                      across * lerp(-.44,.44,dustRandom(seed,5u)) +
                      span * lerp(-.34,.34,dustRandom(seed,6u)) +
                      up * lerp(-.18,.28,dustRandom(seed,7u));
    float3 position = origin + velocity*age + up * (.5*.035*9.81*age*age);
    float startSize = collapse ? lerp(.32,.74,dustRandom(seed,8u)) : lerp(.13,.35,dustRandom(seed,8u));
    float radius = .5 * startSize * (.36 + .64*t);
    float fade = t < .15 ? lerp(.12,1.,t/.15) : lerp(1.,0.,(t-.15)/.85);
    if (fade <= .001) return dustDiscard();
    float rotation = 6.2831853 * dustRandom(seed,9u);
    float cs = cos(rotation);
    float sn = sin(rotation);
    float2 ruv = float2(cs*uv.x - sn*uv.y, sn*uv.x + cs*uv.y);
    float4 clip = projectWorld(position);
    if (clip.w <= .05) return dustDiscard();
    float2 projected = radius*frame.air.yz;
    float2 pixel = 2.*max(clip.w,0.)/frame.screen.xy;
    float2 extent = max(projected,1.25*pixel);
    Geometry g;
    g.uv = ruv;
    g.axis = position;
    g.weight = -(fade + (mineral ? DUST_MINERAL_FLAG : 0.));
    g.position = clip + float4(ruv * extent,0.,0.);
    return g;
}

[shader("vertex")]
Geometry main(uint vertex : SV_VulkanVertexID, uint instance : SV_VulkanInstanceID) {
    const float2 corners[6] = {float2(-1,-1),float2(1,-1),float2(1,1),
                                float2(1,1),float2(-1,1),float2(-1,-1)};
    float2 uv = corners[vertex];
    if (instance >= DUST_INSTANCES) return dustDiscard();
    if (instance >= DUST_BREACH_FIRST) return dustBreach(uv, instance - DUST_BREACH_FIRST);
    if (instance >= DUST_PORTABLE_FIRST) return dustPortable(uv, instance - DUST_PORTABLE_FIRST);
    // Ocupa 35% da faixa ambiente sem deslocar as faixas de lanterna e fratura.
    if (instance >= DUST_AMBIENT_INSTANCES * 35u / 100u) return dustDiscard();
    Geometry g;
    g.uv = uv;
    // Sorteios independentes e estáveis: a altura não determina a fase da deriva.
    float3 seed = float3(dustRandom(instance,1u),dustRandom(instance,2u),dustRandom(instance,3u));
    float size = dustRandom(instance,4u);
    float t = frame.air.x;
    float phase = 6.2831853*dustRandom(instance,5u) + t*(.21 + .22*dustRandom(instance,6u));
    // Deriva lenta entre o teto e o piso; a volta ocorre fora da região iluminada.
    float3 world = float3(-2.32 + 4.64*seed.x, 2.84*frac(seed.y - t*(.002 + .005*size)), -.54 + 6.4*seed.z);
    world.xz += float2(.086*sin(phase), .073*cos(phase + 5.*seed.x));
    if (frame.dustFeet.w > 0.) world = dustPush(world);
    float4 clip = projectWorld(world);
    float2 extent = dustExtent(size,clip.w);
    g.axis = world;
    g.weight = (.36 + .64*size) * smoothstep(.23,.64,clip.w) *
               smoothstep(0.,.17,min(world.y,2.84-world.y));
    g.position = clip + float4(g.uv * extent,0.,0.);
    return g;
}
