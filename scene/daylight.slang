// Mesmas fontes lineares no integrador offline (GLM) e nos shaders Vulkan.
#ifdef __cplusplus
using float3 = glm::vec3;
#endif
static const float3 tungsten = float3(1.f, .455f, .155f);

float3 skyColor(int period) {
    if (period == 1) return float3(.89f, .82f, .94f);
    if (period == 2) return float3(.057f, .105f, .195f);
    return float3(2.25f, 2.91f, 3.48f);
}

float3 sunColor(int period) {
    if (period == 1) return float3(3.45f, 1.20f, .39f);
    if (period == 2) return float3(.065f, .120f, .23f);
    return float3(2.90f, 2.54f, 1.94f);
}
