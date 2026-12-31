#include "light.slang"

[[vk::binding(0)]] Sampler2D<float4> source;
[[vk::binding(1)]] Sampler2D<float4> lowRes;
[[vk::binding(16)]] StructuredBuffer<float> exposure;

// Modes especializados por pipeline: 0 pré-filtro com limiar, 1 downsample, 2 upsample.
[[vk::constant_id(0)]] const int mode = 0;

struct Push {
    float2 invDst;  // 1 / dimensões da saída em pixels.
    float2 srcSize; // Dimensões da fonte em pixels (lit no pré-filtro; mip menor no upsample).
};
[[vk::push_constant]] Push push;

// Limiar e joelho suaves depois da exposição equivalente do resolve.
float3 thresholded(float3 c, float scale) {
    // Um único valor não finito contaminaria todos os níveis da pirâmide.
    // Trabalhe no domínio de radiância representável pelo alvo RGBA16F.
    c = select((asuint(c) < 0x7f800000u), c, float3(0.));
    c = min(c * scale, float3(65504.));
    float br = max(c.r, max(c.g, c.b));
    float threshold = max(frame.bloom.z, 0.);
    float knee = max(threshold * .5, 1e-4);
    float soft = clamp(br - threshold + knee, 0., 2. * knee);
    soft = soft * soft / (4. * knee);
    float contribution = max(soft, br - threshold) / max(br, 1e-5);
    return c * contribution;
}

// Peso de Karis: brilhos isolados perdem peso sem apagar fontes contínuas.
float4 collect(float2 uv, float2 offset, float weight, float scale) {
    float3 c = thresholded(source.SampleLevel(uv + offset, 0.).rgb, scale);
    float kw = weight / (1. + luminance(c));
    return float4(c * kw, kw);
}

float3 tent(float2 uv, float2 texel) {
    float3 sum = 0.;
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x) {
            float w = float((x == 0 ? 2 : 1) * (y == 0 ? 2 : 1));
            sum += lowRes.SampleLevel(uv + float2(x, y) * texel, 0.).rgb * w;
        }
    return sum / 16.;
}

[shader("fragment")]
float4 main(float4 position : SV_Position) : SV_Target0 {
    float2 uv = position.xy * push.invDst;
    float2 t = float2(1., 1.) / push.srcSize;
    if (mode == 0) {
        float scale = frame.eyeExposure.w * (frame.meter.y > 0. ? exp2(exposure[0]) : 1.);
        // 13-tap de Jimenez com média de Karis em cada amostra.
        float4 a = collect(uv, t * float2(-2., 2.), .03125, scale);
        float4 b = collect(uv, t * float2(0., 2.), .0625, scale);
        float4 c = collect(uv, t * float2(2., 2.), .03125, scale);
        float4 d = collect(uv, t * float2(-2., 0.), .0625, scale);
        float4 e = collect(uv, float2(0., 0.), .125, scale);
        float4 f = collect(uv, t * float2(2., 0.), .0625, scale);
        float4 g = collect(uv, t * float2(-2., -2.), .03125, scale);
        float4 h = collect(uv, t * float2(0., -2.), .0625, scale);
        float4 i = collect(uv, t * float2(2., -2.), .03125, scale);
        float4 j = collect(uv, t * float2(-1., 1.), .125, scale);
        float4 k = collect(uv, t * float2(1., 1.), .125, scale);
        float4 l = collect(uv, t * float2(-1., -1.), .125, scale);
        float4 m = collect(uv, t * float2(1., -1.), .125, scale);
        float4 s = a + b + c + d + e + f + g + h + i + j + k + l + m;
        return float4(s.rgb / max(s.a, 1e-5), 1.);
    } else if (mode == 1) {
        float3 a = source.SampleLevel(uv + t * float2(-2., 2.), 0.).rgb;
        float3 b = source.SampleLevel(uv + t * float2(0., 2.), 0.).rgb;
        float3 c = source.SampleLevel(uv + t * float2(2., 2.), 0.).rgb;
        float3 d = source.SampleLevel(uv + t * float2(-2., 0.), 0.).rgb;
        float3 e = source.SampleLevel(uv, 0.).rgb;
        float3 f = source.SampleLevel(uv + t * float2(2., 0.), 0.).rgb;
        float3 g = source.SampleLevel(uv + t * float2(-2., -2.), 0.).rgb;
        float3 h = source.SampleLevel(uv + t * float2(0., -2.), 0.).rgb;
        float3 i = source.SampleLevel(uv + t * float2(2., -2.), 0.).rgb;
        float3 j = source.SampleLevel(uv + t * float2(-1., 1.), 0.).rgb;
        float3 k = source.SampleLevel(uv + t * float2(1., 1.), 0.).rgb;
        float3 l = source.SampleLevel(uv + t * float2(-1., -1.), 0.).rgb;
        float3 m = source.SampleLevel(uv + t * float2(1., -1.), 0.).rgb;
        float3 out = e * .125 + (a + c + g + i) * .03125 + (b + d + f + h) * .0625
                   + (j + k + l + m) * .125;
        return float4(out, 1.);
    }
    // Upsample: tenda 9-tap no mip menor, misturada ao mip atual pelo espalhamento.
    float3 broad = tent(uv, t);
    float3 current = source.SampleLevel(uv, 0.).rgb;
    return float4(lerp(current, broad, clamp(frame.bloom.w, 0., 1.)), 1.);
}
