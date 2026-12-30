// Sombra do sol: um mapa nítido em volta da vista e, com exterior, dois largos até o fim da visão.
[[vk::binding(2)]] Sampler2DShadow sunMap;
[[vk::binding(29)]] Sampler2DArrayShadow sunFarMap;

// 0 no miolo do mapa próximo, 1 na borda, onde os mapas largos assumem.
float sunEdge(float2 uv) {
    float2 d = abs(uv - .5);
    return frame.exterior.x > 0. ? smoothstep(.42,.49,max(d.x,d.y)) : 0.;
}

float distantSun(float3 p, float3 n) {
    for (int i = 0; i < 2; ++i) {
        // O deslocamento acompanha o tamanho do texel de cada mapa.
        float3 c = mul(frame.sunFarVP[i],float4(p + n * (i == 0 ? .08 : .34),1.)).xyz;
        if (any(abs(c.xy) > .985)) continue;
        return sunFarMap.SampleCmpLevelZero(float3(c.xy * .5 + .5,float(i)),c.z);
    }
    return 1.;
}
