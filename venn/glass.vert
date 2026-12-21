#version 450
#extension GL_GOOGLE_include_directive : require
#include "light.glsl"
#include "wind.glsl"
layout(constant_id = 0) const int geometryDebug = 0;
layout(location = 0) in vec3 position;
layout(location = 1) in vec3 normal;
layout(location = 2) in vec2 uv;
layout(location = 3) in vec3 material;
layout(location = 6) in vec4 night;
layout(location = 0) out vec2 pane;
layout(location = 1) flat out vec3 axis;
layout(location = 2) flat out float side;

void main() {
    if (geometryDebug != 0) {
        vec3 p = position;
        if (geometryDebug == 1 && gl_InstanceIndex == 0) {
            vec3 unused = vec3(0.);
            p = deform(p,material.x,night.a,unused);
        }
        pane = vec2(0.);
        axis = normal; // A variante de linhas usa este atributo para a cor.
        side = 1.;
        gl_Position = frame.viewProjection * vec4(p,1.);
        return;
    }
    pane = uv;
    axis = normal;
    side = dot(normal,frame.eyeExposure.xyz - position) < 0. ? -1. : 1.;
    gl_Position = frame.viewProjection * vec4(position,1.);
}
