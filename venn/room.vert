#version 450
#extension GL_GOOGLE_include_directive : require
#include "light.glsl"
#include "wind.glsl"
layout(location = 0) in vec3 position;
layout(location = 1) in vec3 normal;
layout(location = 2) in vec2 uv;
layout(location = 3) in vec3 material;
layout(location = 4) in vec4 day;
layout(location = 5) in vec4 dusk;
layout(location = 6) in vec4 night;
layout(location = 7) in vec4 bulb;
layout(binding = 17) uniform sampler3D irradiance;
#ifdef PROBE
layout(push_constant) uniform Probe { mat4 vp; } probe;
#endif
layout(location = 0) out vec3 world;
layout(location = 1) out vec3 n;
layout(location = 2) out vec3 tex;
layout(location = 3) out vec3 diffuse;
layout(location = 4) out vec3 shadow;
layout(location = 5) out vec3 indirect;
layout(location = 6) flat out float grainLayer;

// VIG6: seis faces por fonte empilhadas em Z, com interpolação trilinear
// entre células, nunca entre faces. O alfa diurno mede o céu visível.
vec4 ambientCube(vec3 p, int source) {
    vec4 sum = vec4(0.);
    for (int axis = 0; axis < 3; ++axis) {
        float weight = n[axis] * n[axis];
        if (weight == 0.) continue;
        int face = 2*axis + int(n[axis] < 0.);
        vec3 uv = vec3(p.xy, (p.z + float(6*source + face)) / 24.);
        vec4 light = textureLod(irradiance,uv,0.);
        sum += weight * vec4(light.rgb * light.rgb, light.a);
    }
    return sum;
}

void main() {
    vec3 bent = normal;
    world = deform(position,material.x,night.a,bent);
    n = bent;
    tex = vec3(uv, material.x);
    diffuse = vec3(material.yz,dusk.a);
    grainLayer = round(day.w * 255.);
    vec3 sunBounce, lampBounce;
    if (night.a > 0.) {
        vec3 size = vec3(textureSize(irradiance,0)) / vec3(1,1,24);
        vec3 cell = (world - vec3(-2.5,0.,-.75)) * 4.;
        vec3 p = clamp(cell,vec3(.5),size-.5) / size;
        vec4 sky = ambientCube(p,0);
        diffuse.y = sky.a;
        sunBounce = sky.rgb;
        indirect = sky.rgb * frame.daylight.x;
        if (frame.daylight.y > 0.) indirect += ambientCube(p,1).rgb * frame.daylight.y;
        if (frame.daylight.z > 0.) indirect += ambientCube(p,2).rgb * frame.daylight.z;
        lampBounce = frame.lamp.w > 0. ? ambientCube(p,3).rgb : vec3(0.);
    } else {
        sunBounce = day.rgb * day.rgb;
        indirect = sunBounce * frame.daylight.x + dusk.rgb * dusk.rgb * frame.daylight.y
                 + night.rgb * night.rgb * frame.daylight.z;
        lampBounce = bulb.rgb * bulb.rgb;
    }
    indirect = indirect * mix(vec3(1.),vec3(.37,.48,.61),frame.weather.x)
             + sunBounce * vec3(.76,1.14,1.74) * frame.daylight.w
             + frame.lamp.w * lampBounce;
    shadow = sunCoord(world + .004 * bent);
#ifdef PROBE
    gl_Position = probe.vp * vec4(world, 1);
#else
    gl_Position = frame.viewProjection * vec4(world, 1);
#endif
}
