struct Surface {
    float4 position : SV_Position;
    [[vk::location(0)]] float3 world;
    [[vk::location(1)]] float3 n;
    [[vk::location(2)]] float3 tex;
    [[vk::location(3)]] float3 diffuse; // Oclusão, céu visível e alcance da condensação.
    [[vk::location(4)]] float3 shadow;
    [[vk::location(5)]] float3 indirect;
    [[vk::location(6)]] nointerpolation float grainLayer;
};
