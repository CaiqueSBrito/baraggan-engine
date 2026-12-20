#version 450
#extension GL_GOOGLE_include_directive : require
#include "light.glsl"
layout(binding = 2) uniform sampler2DShadow sunMap;
layout(binding = 4) uniform sampler2DShadow beamMap;
layout(binding = 8) uniform sampler2D depthMap;
layout(location = 0) in vec2 corner;
layout(location = 1) flat in vec3 world;
layout(location = 2) flat in float strength;
layout(location = 0) out vec4 scatter;

void main() {
    float z = texelFetch(depthMap,ivec2(gl_FragCoord.xy),0).r;
    float gap = linearDepth(z) - 1./gl_FragCoord.w;
    float edge = max(0.,1.-dot(corner,corner));
    vec3 lamp = frame.lamp.xyz - world;
    vec3 light = tungsten * (.046 * frame.lamp.w / (.23 + dot(lamp,lamp)));
    if (frame.sun.w > 0.) light += sunColor(int(frame.air.w)) * (.115*texture(sunMap,sunCoord(world)));
    if (frame.beam.w > 0.) {
        vec4 c = frame.flashVP * vec4(world,1.);
        if (c.z > 0.) {
            vec3 q = c.xyz/c.w;
            float cone = 1.-smoothstep(.06,1.,dot(q.xy,q.xy));
            float visibility = frame.sun.w == 0. ? 1. : texture(beamMap,vec3(q.xy*.5+.5,q.z));
            light += vec3(.38,.46,.54)*visibility*cone/(.8+c.w*c.w);
        }
    }
    scatter = vec4(light * (strength * edge * edge * smoothstep(0.,.045,gap)),0.);
}
