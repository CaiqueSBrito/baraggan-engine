#version 450
#extension GL_GOOGLE_include_directive : require
#include "light.glsl"
layout(location = 0) in vec3 position;
layout(location = 1) in vec3 normal;
layout(location = 2) in vec2 uv;
layout(location = 0) out vec2 pane;
layout(location = 1) flat out vec3 axis;
layout(location = 2) flat out float side;

void main() {
    pane = uv;
    axis = normal;
    side = dot(normal,frame.eyeExposure.xyz - position) < 0. ? -1. : 1.;
    gl_Position = frame.viewProjection * vec4(position,1.);
}
