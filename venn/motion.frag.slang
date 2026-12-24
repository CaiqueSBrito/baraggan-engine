#include "light.slang"
[[vk::binding(8)]] Sampler2D<float4> depthMap;

// Movimento da câmera em cada pixel, em UV: de onde o ponto veio menos onde ele está.
[shader("fragment")]
float2 main(float4 position : SV_Position) : SV_Target0 {
    float2 uv = position.xy / frame.screen.xy;
    float z = depthMap.Load(int3(int2(position.xy),0)).r;
    float3 world = positionAt(uv,z);
    // O céu só acompanha a rotação.
    if (z <= 0.) world = frame.eyeExposure.xyz + normalize(world - frame.eyeExposure.xyz) * 1e4;
    float4 before = mul(frame.previousVP, float4(world,1.));
    return before.w > 0. ? before.xy * (.5/before.w) + .5 - uv : float2(0.);
}
