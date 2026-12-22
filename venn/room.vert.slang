#include "light.slang"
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

[shader("vertex")]
Surface main(Vertex v, uint instance : SV_VulkanInstanceID) {
    Surface s;
    float3 bent = v.normal;
    s.world = deform(v.position,v.material.x,v.night.a,instance,bent);
    s.n = bent;
    float offset = instance == 3 ? 128. + float(frame.debug.w) : instance == 2 ? 128. : 0.;
    s.tex = float3(v.uv, v.material.x + offset);
    s.diffuse = float3(v.material.yz,v.dusk.a);
    s.grainLayer = round(v.day.w * 255.);
    s.auxLayer = round(v.bulb.a * 255.);
    // A instância 1 é o vidro da própria casa; o byte 58 só é flag BLEND nas instâncias Studio (2).
    s.blend = instance == 1 || (instance == 2 && v.bulb.b > .5) ? 1. : 0.;
    // Nas instâncias de atores (instance 3), bulb.r = rugosidade e bulb.g = limiar de recorte alpha.
    s.cutout = instance == 3 ? v.bulb.g : 0.;
    s.cutoutRoughness = instance == 3 ? v.bulb.r : 0.;
    float3 sunBounce, lampBounce;
    if (v.night.a > 0. || instance >= 2) {
        uint width, height, depth;
        irradiance.GetDimensions(width,height,depth);
        float3 size = float3(width,height,depth) / float3(1,1,24);
        float3 cell = (s.world - frame.gridOrigin.xyz) * 4.;
        float3 p = clamp(cell,float3(.5),size-.5) / size;
        float4 sky = ambientCube(p,bent,0);
        s.diffuse.y = sky.a;
        sunBounce = sky.rgb;
        s.indirect = sky.rgb * (dayBounce * frame.daylight.x);
        if (frame.daylight.y > 0.) s.indirect += ambientCube(p,bent,1).rgb * frame.daylight.y;
        if (frame.daylight.z > 0.) s.indirect += ambientCube(p,bent,2).rgb * frame.daylight.z;
        lampBounce = frame.debug.z != 0 ? ambientCube(p,bent,3).rgb : float3(0.);
    } else {
        sunBounce = v.day.rgb * v.day.rgb;
        s.indirect = sunBounce * (dayBounce * frame.daylight.x) + v.dusk.rgb * v.dusk.rgb * frame.daylight.y
                 + v.night.rgb * v.night.rgb * frame.daylight.z;
        lampBounce = v.bulb.rgb * v.bulb.rgb;
    }
    s.indirect = s.indirect * lerp(float3(1.),float3(.37,.48,.61),frame.weather.x)
             + sunBounce * float3(.76,1.14,1.74) * frame.daylight.w
             + float(frame.debug.z) * lampBounce;
    s.shadow = sunCoord(s.world + .004 * bent);
#ifdef PROBE
    s.position = mul(placement.vp, float4(s.world,1.));
#else
    s.position = mul(frame.viewProjection, float4(s.world,1.));
#endif
    return s;
}
