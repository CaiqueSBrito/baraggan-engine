// Sectors classifica os lotes ao carregá-los. Só os imóveis, sem recorte e fora de fade.
#if !defined(ACTOR) && !defined(BLEND)
[[vk::constant_id(0)]] const int solidSector = 0;
#else
static const int solidSector = 0;
#endif

struct Surface {
    [[vk::invariant]] float4 position : SV_Position; // Igual, bit a bit, à de depth.vert: ver Pass::Settled.
    [[vk::location(0)]] float3 world;
    [[vk::location(1)]] float3 n;
    [[vk::location(2)]] float3 tex;
    [[vk::location(3)]] float3 diffuse; // Oclusão, céu visível e alcance da condensação.
    [[vk::location(4)]] float3 shadow;
    [[vk::location(5)]] float3 indirect;
    [[vk::location(6)]] nointerpolation float grainLayer;
    [[vk::location(7)]] nointerpolation float auxLayer;
    [[vk::location(8)]] nointerpolation float blend;
    [[vk::location(9)]] nointerpolation float fade; // Blocos do exterior em transição: opacidade, ou a negativa do que os cobre.
    [[vk::location(18)]] nointerpolation uint sector;
    [[vk::location(20)]] nointerpolation float emission; // Ganho da luz própria: instrumentos do veículo.
#ifndef ACTOR
    [[vk::location(10)]] float3 soilA; // Pesos do solo pintado, canais 0 a 2.
    [[vk::location(11)]] float3 soilB; // Pesos do solo pintado, canais 3 a 5.
    [[vk::location(19)]] nointerpolation uint soilRow; // Linha da região em atlasTable: o material de cada canal.
#endif
#ifdef ACTOR
    [[vk::location(10)]] nointerpolation float cutout;
    [[vk::location(11)]] nointerpolation float cutoutRoughness;
    [[vk::location(12)]] nointerpolation float2 flesh; // Tipo de superfície e força dela.
    [[vk::location(13)]] nointerpolation float3 gaze;  // Quanto a íris anda, em metros.
    [[vk::location(14)]] float thin;                   // Quanto a luz de trás atravessa a pele.
    [[vk::location(15)]] float4 marks;                 // Ferida, sangue, curativo e sujeira: meio na borda de cada marca.
    [[vk::location(16)]] float4 rest;                  // Onde o ponto fica no corpo em repouso, de -1 a 1, e a idade do sangue.
    [[vk::location(17)]] float crease;                 // Quanto a expressão enruga a pele aqui.
    [[vk::location(19)]] nointerpolation float held;   // 1 no modelo de vista, preso à câmera.
#endif
};
