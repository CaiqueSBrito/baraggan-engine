// Névoa em volume: colunas de 8 pixels por fatias exponenciais na distância ao plano da câmera.
static const int fogSlices = 64; // repetidos em fog.hpp
static const float fogNear = .3, fogFar = 60.;
static const float fogRate = 7.6438562 / float(fogSlices); // log2(fogFar/fogNear) por fatia.

// Da câmera ao fim de cada fatia: luz somada e transmitância.
[[vk::binding(32)]] Sampler3D<float4> airMap;
// Luz espalhada por metro e por unidade de densidade; A é só a lanterna, negativo onde não foi calculada.
[[vk::binding(33)]] Sampler3D<float4> mistMap;
// Profundidade antes dos vidros; só é escrita quando há vidro no pacote.
[[vk::binding(34)]] Sampler2D<float4> opaqueMap;

float fogSlice(float away) { return log2(max(away,1e-4) / fogNear) / fogRate; }
float fogDistance(float slice) { return fogNear * exp2(slice * fogRate); }

float4 airAt(float2 uv, float away) {
    float slice = fogSlice(away);
    float4 air = airMap.SampleLevel(float3(uv,(max(slice,1.) - .5) / float(fogSlices)),0.);
    // A primeira fatia começa no olho.
    return slice < 1. ? lerp(float4(0.,0.,0.,1.),air,away / fogDistance(1.)) : air;
}

float4 mistAt(float2 uv, float away) {
    return mistMap.SampleLevel(float3(uv,fogSlice(away) / float(fogSlices)),0.);
}
