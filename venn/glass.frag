#version 450
#extension GL_GOOGLE_include_directive : require
#include "light.glsl"
#include "rain.glsl"
layout(binding = 1) uniform sampler2DArray normalMap;
layout(location = 0) in vec2 pane;
layout(location = 1) flat in vec3 axis;
layout(location = 2) flat in float side;
layout(location = 0) out vec4 normalRough;
layout(location = 1) out vec4 baseMetal;

void main() {
    vec4 detail = texture(normalMap,vec3(pane,0.));
    vec2 pixel = fwidth(pane);
    vec4 water = vec4(0.);
    if (frame.weather.x > 0.)
        water = rainOnPane(pane,pixel,frame.air.x,frame.air.w,frame.weather.x);
    float wet = frame.weather.y;
    vec3 slope = mix(vec3(0.,0.,1.),2. * detail.xyz - 1.,wet * (1. - .72 * water.z));
    slope.xy += .82 * water.xy;
    // U acompanha a parede e V aponta para o peitoril nos dois lados.
    vec3 tangent = vec3(axis.z,0.,-axis.x);
    vec3 n = side * normalize(axis * slope.z + tangent * slope.x - vec3(0.,slope.y,0.));
    float film = clamp(wet * detail.a + .14 * frame.weather.x - .48 * water.z,0.,1.);
    normalRough = vec4(encodeNormal(n),0.,.055 + .46 * film);
    baseMetal = vec4(0.,0.,0.,water.w);
    if (frame.debug.x == 10)
        normalRough.rgb = mipColor(textureQueryLod(normalMap,pane).x,false);
}
