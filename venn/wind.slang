struct Placement {
    float4x4 vp;
    float4 positionScale;
    float4 rotation;
};
[[vk::push_constant]] ConstantBuffer<Placement> placement;

float2 rotateXZ(float2 v, float2 axis) {
    return axis * v.x + float2(-axis.y,axis.x) * v.y;
}

float3 deform(float3 p, float layer, float motion, uint instance, inout float3 normal) {
    if (instance >= 3) return p;
    if (instance == 2) {
        float2 axis = placement.rotation.xy;
        normal.xz = rotateXZ(normal.xz,axis);
        p.xz = rotateXZ(p.xz,axis);
        return placement.positionScale.xyz + p * placement.positionScale.w;
    }
    if (motion > 0.) {
        float4 pose = frame.motion[int(round(motion * 255.)) - 1];
        normal.xz = rotateXZ(normal.xz,pose.xy);
        p.xz = rotateXZ(p.xz,pose.xy) + pose.zw;
        return p;
    }
    // O painel, a bainha e o vivo têm UVs independentes. O deslocamento
    // em metros mantém as costuras unidas, inclusive nas projeções de sombra.
    if (layer != 1.) return p;
    bool side = p.x < -2.;
    float3 inward = side ? float3(1,0,0) : float3(0,0,1);
    float3 along = side ? float3(0,0,-1) : float3(1,0,0);
    float u = dot(p,along);
    // Faixa de amarração a 1,645 m e argolas no varão imóveis.
    float low = clamp((1.61 - p.y) / .4,0.,1.);
    float high = clamp((p.y - 1.68) / .91,0.,1.);
    float arch = high * (1. - high);
    float weight = .059 * low * low + .43 * arch * arch;
    float slope = -.295 * low + (.86 / .91) * arch * (1. - 2. * high);
    float phase = 3.7 * frame.air.x - 3.2 * p.y + 2.8 * u;
    float ripple = .23 * (.16 + .84 * frame.weather.x);
    float gust = frame.air.w + ripple * sin(phase);
    float3 bend = inward * (.23 * abs(gust) + .77 * gust) + along * (.42 * gust);
    float3 derivative = (inward * (.23 * sign(gust) + .77) + .42 * along) * (ripple * cos(phase));
    normal.y -= dot(normal,slope * bend - 3.2 * weight * derivative);
    normal -= along * (2.8 * weight * dot(normal,derivative));
    return p + weight * bend;
}
