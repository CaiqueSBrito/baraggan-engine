// Mesmas fontes lineares no integrador offline (GLM) e nos shaders Vulkan.
const vec3 tungsten = vec3(1.f, .455f, .155f);

vec3 skyColor(int period) {
    if (period == 1) return vec3(.89f, .82f, .94f);
    if (period == 2) return vec3(.057f, .105f, .195f);
    return vec3(2.25f, 2.91f, 3.48f);
}

#ifdef __cplusplus
inline
#endif
vec3 sunColor(int period) {
    if (period == 1) return vec3(3.45f, 1.20f, .39f);
    if (period == 2) return vec3(.065f, .120f, .23f);
    return vec3(2.90f, 2.54f, 1.94f);
}
