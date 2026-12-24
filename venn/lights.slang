// As luzes escolhidas para o quadro e a grade do chão que as reparte; ver screen_lights.hpp.
static const int lightCells = 128;
static const float bulbReach = .45;

struct ScreenLight {
    float4 position; // W: potência; negativa, apagada.
    float4 color;    // RGB linear, alcance em metros.
    float4 cone;     // Direção e cosseno da borda do cone; -2 ilumina em volta.
    float4 shadow;   // Cubo de sombra ou -1, quanto ele vale e luz da rua.
};
[[vk::binding(27)]] StructuredBuffer<ScreenLight> screenLights;
[[vk::binding(28)]] StructuredBuffer<uint> lightLists;

// Primeiro item e quantidade da célula deste ponto.
uint2 lightsAt(float3 p) {
    int2 cell = int2(floor((p.xz - frame.lightGrid.xy) * frame.lightGrid.z));
    if (any(cell < 0) || any(cell >= lightCells)) return uint2(0);
    uint entry = lightLists[cell.y*lightCells + cell.x];
    return uint2(uint(lightCells*lightCells) + (entry >> 9u),entry & 511u);
}
