#version 450
#extension GL_GOOGLE_include_directive : require
#include "light.glsl"
layout(location = 0) out vec2 corner;
layout(location = 1) flat out vec3 world;
layout(location = 2) flat out float strength;

void main() {
    const vec2 corners[6] = vec2[](vec2(-1,-1),vec2(1,-1),vec2(1,1),
                                   vec2(1,1),vec2(-1,1),vec2(-1,-1));
    corner = corners[gl_VertexIndex];
    float id = float(gl_InstanceIndex) + .5;
    vec3 seed = fract(id * vec3(.8191725,.6710436,.5497005));
    float size = fract(id * .433289);
    float t = frame.air.x;
    float phase = 6.2831853*seed.y + t*(.21 + .22*size);
    // Deriva lenta entre o teto e o piso; a volta ocorre fora da região iluminada.
    world = vec3(-2.32 + 4.64*seed.x, 2.84*fract(seed.y - t*(.002 + .005*size)), -.54 + 6.4*seed.z);
    world.xz += vec2(.086*sin(phase), .073*cos(phase + 5.*seed.x));
    vec4 clip = frame.viewProjection * vec4(world,1.);
    float radius = .0014 + .0027*size*size;
    vec2 projected = radius*frame.air.yz;
    vec2 pixel = 2.*max(clip.w,0.)/frame.screen.xy;
    vec2 extent = clamp(projected,1.4*pixel,4.5*pixel);
    strength = (.36 + .64*size) * smoothstep(.23,.64,clip.w) *
               smoothstep(0.,.17,min(world.y,2.84-world.y));
    gl_Position = clip + vec4(corner * extent,0.,0.);
}
