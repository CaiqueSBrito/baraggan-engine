#version 450
#extension GL_GOOGLE_include_directive : require
#include "light.glsl"
layout(location = 0) in vec3 position;
void main() {
    gl_Position = vec4(sunClip(position), 1);
}
