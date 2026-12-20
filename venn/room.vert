#version 450
#extension GL_GOOGLE_include_directive : require
#include "light.glsl"
layout(location = 0) in vec3 position;
layout(location = 1) in vec3 normal;
layout(location = 2) in vec2 uv;
layout(location = 3) in vec3 material;
layout(location = 4) in vec4 bounce;
layout(location = 0) out vec3 world;
layout(location = 1) out vec3 n;
layout(location = 2) out vec3 tex;
layout(location = 3) out vec2 diffuse;
layout(location = 4) out vec3 shadow;
layout(location = 5) out vec3 indirect;
void main() {
    world = position;
    n = normal;
    tex = vec3(uv, material.x);
    diffuse = material.yz;
    indirect = bounce.rgb * bounce.rgb;
    shadow = sunCoord(position + .004 * normal);
    gl_Position = frame.viewProjection * vec4(position, 1);
}
