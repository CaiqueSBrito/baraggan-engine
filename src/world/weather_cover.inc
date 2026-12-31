// Bordas inferiores inclusivas; superiores exclusivas em zonas e inclusivas em lajes.
WEATHER_COVER_INLINE bool weatherCoverContains(float3 p, float4 rect, float level, bool slab) {
    if (p.x < rect.x || p.z < rect.y) return false;
    if (slab) return p.x <= rect.z && p.z <= rect.w && level > p.y + .02f;
    return p.x < rect.z && p.z < rect.w && p.y >= level && p.y < level + 3.f;
}
