#version 450
#extension GL_GOOGLE_include_directive : require
#include "light.glsl"
layout(location = 0) in vec3 position;
layout(location = 1) in vec3 normal;
layout(location = 2) in vec2 uv;
layout(location = 3) in vec2 material;
layout(location = 0) out vec3 world;
layout(location = 1) out vec3 n;
layout(location = 2) out vec3 tex;
layout(location = 3) out float occlusion;
layout(location = 4) out vec3 shadow;
void main() {
    world = position;
    n = normal;
    tex = vec3(uv, material.x);
    occlusion = material.y;
    shadow = (frame.sunVP * vec4(position + .004 * normal, 1)).xyz * vec3(.5,.5,1.) + vec3(.5,.5,0);
    gl_Position = frame.viewProjection * vec4(position, 1);
}
