// Os mesmos mapas são consultados sem comparação na busca do bloqueador
// e com PCF de hardware ao integrar a área aparente da fonte.
[[vk::binding(12)]] Sampler2D<float4> sunDepth;
[[vk::binding(13)]] SamplerCube<float4> lampDepth;
[[vk::binding(14)]] Sampler2D<float4> beamDepth;

float2 diskAxis(float2 pixel) {
    float phase = frac(dot(pixel,float2(.75488,.56984)) + frame.screen.z*.618034);
    return float2(cos(6.2831853*phase),sin(6.2831853*phase));
}

float filterDisk(Sampler2DShadow map, float3 coord, float2 radius, float2 axis) {
    int count = frame.meter.w > 0. ? 6 : 12;
    float sum = 0.;
    for (int i=0; i<count; ++i) {
        float2 offset = radius * axis * sqrt((float(i)+.5)/float(count));
        sum += map.SampleCmpLevelZero(coord.xy + offset,coord.z);
        axis = rotateDisk(axis);
    }
    return sum / float(count);
}

float nearSun(float3 shadow, float2 pixel) {
    float3 coord = shadow - float3(0,0,.0176/frame.sunScale.z);
#ifdef PROBE
    return sunMap.SampleCmpLevelZero(coord.xy,coord.z);
#else
    float2 scale = frame.sunScale.xy;
    float2 axis = diskAxis(pixel);
    float2 blockers = float2(0.);
    for (int i=0; i<5; ++i) {
        float2 q = coord.xy + scale * axis * (.008 * float(i));
        float gap = frame.sunScale.z * (coord.z - sunDepth.SampleLevel(q,0.).r);
        if (gap > 0.) blockers += float2(gap,1.);
        axis = rotateDisk(axis);
    }
    float radius = min(.038,.009 * blockers.x / max(1.,blockers.y));
    if (radius < .002) return sunMap.SampleCmpLevelZero(coord.xy,coord.z);
    return filterDisk(sunMap,coord,scale*radius,axis);
#endif
}

float visibility(float3 shadow, float3 world, float3 n, float2 pixel) {
    if (frame.sun.w == 0.) return 1.;
    float far = sunEdge(shadow.xy);
    float clear = far < 1. ? nearSun(shadow,pixel) : 0.;
    return far > 0. ? lerp(clear,distantSun(world,n),far) : clear;
}

// d: da luz ao ponto; n: normal geométrica. Todas as camadas usam near 5 cm e far 12 m.
float fixedVisibility(int layer, float3 d, float3 n, float2 pixel) {
    if (frame.sun.w == 0.) return 1.;
    float3 a = abs(d);
    float major = max(max(a.x,a.y),a.z);
    d += n * (.004 + .004 * major);
#ifdef PROBE
    a = abs(d);
    return fixedMap.SampleCmpLevelZero(float4(d,layer),1.0041841 - .0502092 / max(max(max(a.x,a.y),a.z),.0501));
#else
    float3 u = normalize(cross(a.y < .95 * length(d) ? float3(0,1,0) : float3(1,0,0),d));
    float3 v = cross(normalize(d),u);
    float2 axis = diskAxis(pixel);
    float plane = dot(d,n), sum = 0.;
    int count = frame.meter.w > 0. ? 4 : 10;
    for (int i=0; i<count; ++i) {
        float3 q = d + (u*axis.x + v*axis.y) * (.022 * major * sqrt((float(i)+.5)/float(count)));
        // Cada amostra compara a profundidade do plano iluminado, não a do centro do disco.
        float t = plane / min(dot(q,n),-1e-4);
        if (t > .5 && t < 2.) q *= t;
        a = abs(q);
        sum += fixedMap.SampleCmpLevelZero(float4(q,layer),1.0041841 - .0502092 / max(max(max(a.x,a.y),a.z),.0501));
        axis = rotateDisk(axis);
    }
    return sum / float(count);
#endif
}

float lampVisibility(float3 d, float2 pixel) {
    float major = max(max(abs(d.x),abs(d.y)),abs(d.z));
    float z = frame.projection.z + frame.projection.w / max(major - .004,.001);
    if (frame.sun.w == 0. || z <= 0.) return 1.;
#ifdef PROBE
    return lampMap.SampleCmpLevelZero(d,z);
#else
    // É a componente dominante, não a distância euclidiana, que o cubo armazena.
    float3 u = normalize(cross(abs(d.y) < .95 * length(d) ? float3(0,1,0) : float3(1,0,0),d));
    float3 v = cross(normalize(d),u);
    float2 axis = diskAxis(pixel);
    float2 blockers = float2(0.);
    for (int i=0; i<4; ++i) {
        float3 q = d + (u*axis.x + v*axis.y) * (float(i) * .012);
        float depth = lampDepth.SampleLevel(q,0.).r;
        if (depth < z) blockers += float2(frame.projection.w / (depth - frame.projection.z),1.);
        axis = rotateDisk(axis);
    }
    if (blockers.y == 0.) return lampMap.SampleCmpLevelZero(d,z);
    float radius = min(.045 * major,.038 * (major * blockers.y / blockers.x - 1.));
    if (radius < .0015 * major) return lampMap.SampleCmpLevelZero(d,z);
    float sum = 0.;
    int count = frame.meter.w > 0. ? 6 : 12;
    for (int i=0; i<count; ++i) {
        float3 offset = (u*axis.x + v*axis.y) * (radius * sqrt((float(i)+.5)/float(count)));
        sum += lampMap.SampleCmpLevelZero(d + offset,z);
        axis = rotateDisk(axis);
    }
    return sum / float(count);
#endif
}

float flashlight(float3 p, float2 pixel, out float clear) {
    clear = 0.;
    float4 clip = mul(frame.flashVP, float4(p,1.));
    if (clip.z <= 0.) return 0.;
    float3 c = clip.xyz / clip.w;
    float r = dot(c.xy,c.xy);
    if (r >= 1.) return 0.;
    // Centro forte e queda contínua, sem disco de borda uniforme.
    float cone = (1. - smoothstep(.05,1.,r)) * (.22 + .78 * exp(-4.5 * r));
    if (frame.sun.w == 0.) {
        clear = 1.;
        return cone;
    }
    float3 coord = float3(c.xy * .5 + .5,c.z - .000025);
    float2 axis = diskAxis(pixel);
    float2 blockers = float2(0.);
    for (int i=0; i<4; ++i) {
        float z = beamDepth.SampleLevel(coord.xy + axis * (.0015*float(i)),0.).r;
        if (z < coord.z) blockers += float2(z,1.);
        axis = rotateDisk(axis);
    }
    // Em perspectiva, Δz é proporcional à diferença dos inversos das
    // distâncias (lente de 1 cm e plano próximo de 4 cm).
    float radius = min(.009,.21 * (coord.z - blockers.x / max(1.,blockers.y)));
    clear = blockers.y == 0. || radius < .0004 ? beamMap.SampleCmpLevelZero(coord.xy,coord.z) :
            filterDisk(beamMap,coord,float2(radius),axis);
    return cone * clear;
}
