#include "light.slang"
#include "geometry.slang"

[shader("vertex")]
Geometry main(uint vertex : SV_VulkanVertexID, uint instance : SV_VulkanInstanceID) {
    Geometry g;
    const float2 corners[6] = {float2(-1,-1),float2(1,-1),float2(1,1),
                                   float2(1,1),float2(-1,1),float2(-1,-1)};
    g.uv = corners[vertex];
    float id = float(instance) + .5;
    float3 seed = frac(id * float3(.8191725,.6710436,.5497005));
    float size = frac(id * .433289);
    float t = frame.air.x;
    float phase = 6.2831853*seed.y + t*(.21 + .22*size);
    // Deriva lenta entre o teto e o piso; a volta ocorre fora da região iluminada.
    float3 world = float3(-2.32 + 4.64*seed.x, 2.84*frac(seed.y - t*(.002 + .005*size)), -.54 + 6.4*seed.z);
    world.xz += float2(.086*sin(phase), .073*cos(phase + 5.*seed.x));
    float4 clip = mul(frame.viewProjection, float4(world,1.));
    float radius = .0014 + .0027*size*size;
    float2 projected = radius*frame.air.yz;
    float2 pixel = 2.*max(clip.w,0.)/frame.screen.xy;
    float2 extent = clamp(projected,1.4*pixel,4.5*pixel);
    g.axis = world;
    g.weight = (.36 + .64*size) * smoothstep(.23,.64,clip.w) *
               smoothstep(0.,.17,min(world.y,2.84-world.y));
    g.position = clip + float4(g.uv * extent,0.,0.);
    return g;
}
