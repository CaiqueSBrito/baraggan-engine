#version 450
#extension GL_GOOGLE_include_directive : require
#include "light.glsl"
#include "wind.glsl"
layout(push_constant) uniform Shadow { mat4 vp; } light;
layout(location = 0) in vec3 position;
layout(location = 3) in vec3 material;
layout(location = 6) in vec4 night;
void main() {
    vec3 unused = vec3(0.);
    gl_Position = light.vp * vec4(deform(position,material.x,night.a,unused),1.);
}
