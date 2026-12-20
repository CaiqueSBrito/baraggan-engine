#version 450
#extension GL_GOOGLE_include_directive : require
#include "light.glsl"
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
layout(location = 3) out vec2 diffuse;
layout(location = 4) out vec3 shadow;
layout(location = 5) out vec3 indirect;
layout(location = 6) flat out float grainLayer;
void main() {
    world = position;
    n = normal;
    tex = vec3(uv, material.x);
    diffuse = material.yz;
    grainLayer = round(day.w * 255.);
    vec3 bounce = frame.air.w == 0. ? day.rgb : frame.air.w == 1. ? dusk.rgb : night.rgb;
    indirect = bounce * bounce + frame.lamp.w * bulb.rgb * bulb.rgb;
    shadow = sunCoord(position + .004 * normal);
#ifdef PROBE
    gl_Position = probe.vp * vec4(position, 1);
#else
    gl_Position = frame.viewProjection * vec4(position, 1);
#endif
}
