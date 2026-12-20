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
void main() {
    vec3 bent = normal;
    world = deform(position,material.x,night.a,bent);
    n = bent;
    tex = vec3(uv, material.x);
    diffuse = vec3(material.yz,dusk.a);
    grainLayer = round(day.w * 255.);
    vec3 bounce = day.rgb * day.rgb * frame.daylight.x + dusk.rgb * dusk.rgb * frame.daylight.y
                + night.rgb * night.rgb * frame.daylight.z;
    indirect = bounce * mix(vec3(1.),vec3(.37,.48,.61),frame.weather.x)
             + day.rgb * day.rgb * vec3(.76,1.14,1.74) * frame.daylight.w
             + frame.lamp.w * bulb.rgb * bulb.rgb;
    shadow = sunCoord(world + .004 * bent);
#ifdef PROBE
    gl_Position = probe.vp * vec4(world, 1);
#else
    gl_Position = frame.viewProjection * vec4(world, 1);
#endif
}
