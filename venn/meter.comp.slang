#include "light.slang"
[[vk::binding(9)]] Sampler2D<float4> lighting;
[[vk::binding(16)]] RWStructuredBuffer<float> exposure;
groupshared float2 sums[128];

// Um grupo mede a imagem HDR antes do TAA, da curva tonal e do painel.
// Peso central e média logarítmica limitam a influência de janelas e brilhos.
[shader("compute")]
[numthreads(128,1,1)]
void main(uint id : SV_GroupIndex) {
    float2 sum = float2(0.);
    for (uint i = id; i < 64*36; i += 128) {
        float2 uv = (float2(i % 64, i / 64) + .5) / float2(64,36);
        float luma = luminance(lighting.SampleLevel(uv,0.).rgb);
        float2 q = uv - .5;
        float weight = 1. / (1. + 5. * dot(q,q));
        sum += float2(log2(clamp(luma,.002,1.5)),1.) * weight;
    }
    sums[id] = sum;
    for (uint stride = 64; stride > 0; stride >>= 1) {
        GroupMemoryBarrierWithGroupSync();
        if (id < stride) sums[id] += sums[id + stride];
    }
    if (id == 0) {
        // Correção parcial: preservar o contraste entre o dia e uma sala apagada.
        float target = clamp(.58 * (log2(.055) - sums[0].x / sums[0].y), -1.6, 1.45);
        if (frame.meter.z > 0.) exposure[0] = target;
        else {
            float speed = target < exposure[0] ? 3.6 : 1.25;
            exposure[0] = lerp(exposure[0],target,1. - exp(-speed * frame.meter.x));
        }
    }
}
