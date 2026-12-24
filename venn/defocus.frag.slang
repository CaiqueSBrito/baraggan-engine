// Profundidade de campo em meia resolução. O desfoque é um raio em pixels dela: positivo atrás do foco, negativo antes.
[[vk::binding(0)]] Sampler2D<float4> first;
[[vk::binding(1)]] Sampler2D<float4> second;
[[vk::binding(2)]] Sampler2D<float4> third;

// 0 reduz, 1 acha o maior desfoque de cada bloco, 2 o espalha aos vizinhos, 3 compõe sobre a cena.
[[vk::constant_id(0)]] const int mode = 0;
static const int block = 16; // repetido em defocus.cpp

struct Push {
    float2 lens;  // Desfoque = x + y * profundidade guardada.
    float2 texel; // 1 / tamanho da meia resolução.
    float most;   // Maior raio.
    float front;  // 1 desfoca também antes do foco.
    float turn;   // Giro das amostras neste quadro, em radianos.
};
[[vk::push_constant]] Push push;

float blur(float z) {
    return clamp(push.lens.x + push.lens.y * z, -push.most * push.front, push.most);
}

// Abaixo disto a imagem inteira é mais nítida que a reduzida.
float strength(float radius) { return smoothstep(.35, 1.2, radius); }

#ifdef GATHER
struct Output {
    float4 behind : SV_Target0; // Cor pré-multiplicada pela cobertura.
    float4 before : SV_Target1;
};

// Voltas de 6, 12 e 18 amostras: com o centro, cada uma cobre a mesma área do disco.
static const float2 steps[3] = { float2(.5,.8660254), float2(.8660254,.5), float2(.9396926,.3420201) };
static const float taps = 37.;

float2 rotate(float2 v, float2 by) { return float2(v.x*by.x - v.y*by.y, v.x*by.y + v.y*by.x); }

// Quanto uma amostra `c` antes do foco, à distância `r`, cobre este ponto.
float covers(float c, float r, float area) {
    const float wide = max(c,1.);
    return saturate(c - r + 1.) * strength(c) * area / (wide * wide);
}

[shader("fragment")]
Output main(float4 position : SV_Position) {
    Output result;
    result.behind = result.before = float4(0.);
    const int2 p = int2(position.xy);
    const float2 uv = position.xy * push.texel;
    const float2 reach = second.Load(int3(p / block,0)).rg; // Antes e atrás do foco, nos blocos vizinhos.
    const float4 own = first.Load(int3(p,0));
    const float2 start = float2(cos(push.turn),sin(push.turn));
    if (reach.y > .35) {
        // Um ponto nítido recebe o fundo em volta: a borda interpola com ele, e não com o próprio rosto.
        const float radius = own.a > .35 ? own.a : reach.y;
        float4 sum = float4(own.rgb,1.) * saturate(2. * own.a);
        for (int ring = 1; ring <= 3; ++ring) {
            float2 axis = start;
            const float r = radius * float(ring) / 3.;
            for (int i = 0; i < 6 * ring; ++i) {
                const float4 s = first.SampleLevel(uv + axis * r * push.texel,0.);
                // O nítido não vaza para o fundo: cada ponto só alcança o próprio raio.
                sum += float4(s.rgb,1.) * (saturate(s.a - r + 1.) * saturate(2. * s.a));
                axis = rotate(axis,steps[ring-1]);
            }
        }
        result.behind = float4(sum.rgb / max(sum.a,1e-3),1.) * saturate(sum.a);
    }
    if (reach.x > .35) {
        const float radius = max(reach.x,1.);
        const float area = radius * radius / taps;
        float4 sum = float4(own.rgb,1.) * covers(-own.a,0.,area);
        for (int ring = 1; ring <= 3; ++ring) {
            float2 axis = start;
            const float r = radius * float(ring) / 3.;
            for (int i = 0; i < 6 * ring; ++i) {
                const float4 s = first.SampleLevel(uv + axis * r * push.texel,0.);
                sum += float4(s.rgb,1.) * covers(-s.a,r,area);
                axis = rotate(axis,steps[ring-1]);
            }
        }
        // Meia cobertura já esconde a silhueta nítida que está embaixo.
        result.before = float4(sum.rgb / max(sum.a,1e-4),1.) * saturate(2. * sum.a);
    }
    return result;
}
#else
// Tenda de 3 x 3 com quatro leituras lineares.
float4 soften(Sampler2D<float4> image, float2 uv) {
    const float2 t = .5 * push.texel;
    return .25 * (image.SampleLevel(uv + t,0.) + image.SampleLevel(uv - t,0.)
                + image.SampleLevel(uv + float2(t.x,-t.y),0.) + image.SampleLevel(uv + float2(-t.x,t.y),0.));
}

[shader("fragment")]
float4 main(float4 position : SV_Position) : SV_Target0 {
    const int2 p = int2(position.xy);
    if (mode == 0) {
        uint w, h;
        second.GetDimensions(w,h);
        const int2 last = int2(w,h) - 1;
        float3 colors[4];
        float blurs[4];
        float c = 0.;
        for (int i = 0; i < 4; ++i) {
            const int3 at = int3(min(2 * p + int2(i & 1,i >> 1),last),0);
            colors[i] = first.Load(at).rgb;
            blurs[i] = blur(second.Load(at).r);
            if (abs(blurs[i]) > abs(c)) c = blurs[i];
        }
        // Só a cor de quem está no mesmo plano: a borda não mistura rosto e fundo.
        float4 sum = float4(0.);
        for (int j = 0; j < 4; ++j) sum += float4(colors[j],1.) * saturate(1. - abs(blurs[j] - c));
        return float4(sum.rgb / max(sum.a,1e-3),c);
    }
    if (mode == 1) {
        uint w, h;
        first.GetDimensions(w,h);
        const int2 from = p * block, to = min(from + block,int2(w,h));
        float2 most = float2(0.);
        for (int y = from.y; y < to.y; ++y)
            for (int x = from.x; x < to.x; ++x) {
                const float c = first.Load(int3(x,y,0)).a;
                most = max(most,float2(-c,c));
            }
        return float4(most,0.,0.);
    }
    if (mode == 2) {
        uint w, h;
        first.GetDimensions(w,h);
        float2 most = float2(0.);
        for (int y = -1; y <= 1; ++y)
            for (int x = -1; x <= 1; ++x)
                most = max(most,first.Load(int3(clamp(p + int2(x,y),int2(0),int2(w,h) - 1),0)).rg);
        return float4(most,0.,0.);
    }
    const float2 uv = .5 * position.xy * push.texel;
    const float4 behind = soften(first,uv), before = soften(second,uv);
    const float back = strength(blur(third.Load(int3(p,0)).r)) * saturate(4. * behind.a) * (1. - before.a);
    const float cover = back + before.a;
    if (cover < 1. / 256.) discard;
    return float4(behind.rgb / max(behind.a,1e-3) * back + before.rgb,cover);
}
#endif
