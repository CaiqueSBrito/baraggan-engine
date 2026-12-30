// Overdraw e linhas combinam o vértice do vidro com o fragmento da poeira.
[[vk::constant_id(0)]] const int geometryDebug = 0;
struct Geometry {
    float4 position : SV_Position;
    [[vk::location(0)]] float2 uv; // Vidro ou canto da partícula.
    [[vk::location(1)]] nointerpolation float3 axis; // Normal, centro da partícula ou cor da linha.
    [[vk::location(2)]] nointerpolation float weight; // Lado do vidro ou força da partícula.
#ifdef GLASS_PANE
    // Saída no mesmo bloco: um parâmetro out separado desloca as outras locations no Slang.
    [[vk::location(3)]] float4 rest; // Ponto em repouso no pacote; W = 1 no veículo.
#endif
};
