#include "light.slang"
#include "wind.slang"
#include "surface_families.slang"

[[vk::constant_id(0)]] const int solidSector = 0;

// Pose de uma planta do PCG: igual à de room.vert.slang.
struct PlantPose { float4 positionScale; float4 rotation; };
[[vk::binding(35)]] StructuredBuffer<PlantPose> plants;

#ifdef DEPTH_PREPASS
// Quanto resta da planta encostada na lente ou entre ela e o corpo que a câmera acompanha. `core` é o raio de
// madeira que a câmera não atravessa: ali só a folha se dissolve. Alcance das rampas repetido em Renderer::encode.
float plantShown(float3 p, float2 axis, float core, bool leaf) {
    if (core < 0.) return 1.;
    float3 eye = frame.eyeExposure.xyz, path = frame.clearing.xyz - eye;
    float along = saturate(dot(p - eye,path) / max(dot(path,path),1e-6));
    float left = min(smoothstep(.6,2.,distance(p,eye)),smoothstep(.35,.9,distance(p,eye + along*path)));
    if (!leaf) left = lerp(1.,left,saturate((distance(p.xz,axis) - core) / .1));
    return lerp(1.,left,frame.clearing.w);
}
#endif

struct DepthStage {
    [[vk::invariant]] float4 position : SV_Position;
    [[vk::location(0)]] float2 uv;
    [[vk::location(1)]] nointerpolation float layer;
    [[vk::location(2)]] nointerpolation float family;
#ifdef DEPTH_PREPASS
    [[vk::location(3)]] float shown; // Opacidade da folhagem junto à lente.
#endif
};

[shader("vertex")]
DepthStage main([[vk::location(0)]] float3 position, [[vk::location(3)]] float3 material,
                [[vk::location(6)]] float4 night, [[vk::location(2)]] float2 uv,
                [[vk::location(4)]] float4 day, uint instance : SV_VulkanInstanceID) {
    float3 unused = float3(0.);
    float card = 0.; // Direção do cartão, como em room.vert.slang.
    DepthStage o;
    float3 p;
#ifdef DEPTH_PREPASS
    o.shown = 1.;
#endif
    if (instance >= 1024 && solidSector == 0) {
        PlantPose pose = plants[instance - 1024];
        if (pose.rotation.z > 0.) card = -1. - 8.*frac(pose.rotation.w/8.);
        p = deformAt(position,material.x,night,2,float4(0.),float3(0.),pose.positionScale,pose.rotation,float4(0.),unused);
#ifdef DEPTH_PREPASS
        if (card == 0.) o.shown = plantShown(p,pose.positionScale.xz,pose.rotation.w,round(day.w * 255.) == leafFamily);
#endif
        instance = 2;
    } else {
        if (instance == 2 && solidSector == 0 && placement.positionScale.w > 0. && placement.rotation.z > 0.)
            card = -1. - 8.*frac(placement.rotation.w/8.);
        p = solidSector != 0 ? position : deform(position,material.x,night,instance,unused);
    }
#ifdef DEPTH_PREPASS
    o.position = projectWorld(p);
#else
    o.position = mul(placement.vp,float4(p,1.));
#endif
    o.uv = uv;
    o.layer = material.x + (instance == 2 ? float(modelBase) : 0.);
    o.family = card < 0. ? card : instance == 0 || instance == 2 || instance >= 8 ? round(day.w * 255.) : 0.;
    return o;
}
