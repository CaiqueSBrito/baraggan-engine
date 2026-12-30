[[vk::binding(30)]] Sampler2DArray<float4> castColor;

struct ShadowStage {
    float4 position : SV_Position;
    [[vk::location(0)]] float2 uv;
    [[vk::location(1)]] nointerpolation float layer;
    [[vk::location(2)]] nointerpolation float cutoff;
};

[shader("fragment")]
void main(ShadowStage s) {
    if (s.cutoff > 0.) {
        float a = castColor.Sample(float3(s.uv, s.layer)).a;
        if (a < s.cutoff) discard;
    }
}
