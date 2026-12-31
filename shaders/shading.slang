// Decalques do acabamento e a BRDF comum. room.frag e o raio de reflexo incluem este arquivo.
// Os dependentes (frame, FinishDecal) vêm de room.slang, incluído antes.

bool applyDecals(inout float4 albedo, float3 world, float3 normal, int first, int count) {
    bool changed = false;
    for (int i = first; i < count; ++i) {
        FinishDecal decal = frame.finish.decals[i];
        float radius = decal.position.w;
        float3 delta = world - decal.position.xyz;
        float thickness = min(.08,.25 * radius);
        if (dot(delta,delta) > radius * radius + thickness * thickness) continue;
        float facing = dot(normal,decal.normal.xyz);
        float depth = dot(delta,decal.normal.xyz);
        if (facing <= .5 || abs(depth) >= thickness) continue;
        float3 planar = (delta - depth * decal.normal.xyz) / radius;
        float r2 = dot(planar,planar);
        if (r2 >= 1.) continue;
        float edge = .86 + .07 * sin(dot(planar,float3(13.,-8.,6.)))
                         + .05 * sin(dot(planar,float3(-4.,15.,19.)));
        float weight = decal.color.w * smoothstep(.5,.88,facing)
                     * (1. - smoothstep(.2,1.,abs(depth) / thickness))
                     * (1. - smoothstep(edge - .23,edge,sqrt(r2)));
        albedo.rgb = lerp(albedo.rgb,decal.color.rgb,weight);
        changed = changed || weight > 0.;
    }
    return changed;
}

// Distribuição GGX, visibilidade de Smith e Fresnel de Schlick.
// A oclusão modula apenas a difusão; o especular nativo permanece intacto.
float3 shade(float3 N, float3 V, float3 L, float3 base, float rough, float metal, float occlusion) {
    float3 H = normalize(V + L);
    float nl = max(dot(N,L), 0.), nv = max(dot(N,V), .001);
    float nh = max(dot(N,H), 0.), vh = max(dot(V,H), 0.);
    float a = max(.045, rough * rough);
    float denom = nh * nh * (a*a - 1.) + 1.;
    float d = a*a / (denom * denom);
    float g = .5 / lerp(2. * nl * nv, nl + nv, a);
    float3 f0 = lerp(float3(.04), base, metal);
    float3 f = f0 + (1. - f0) * pow(1. - min(vh,1.), 5.);
    return nl * ((1. - metal) * (1. - f) * base * occlusion + f * (d*g));
}
