struct Placement {
    float4x4 vp;
    float4 positionScale;
    float4 rotation;
};
[[vk::push_constant]] ConstantBuffer<Placement> placement;

float2 rotateXZ(float2 v, float2 axis) {
    return axis * v.x + float2(-axis.y,axis.x) * v.y;
}

// O ar é tempo, rajada e chuva; a pose vale para portas e móveis (motion > 0).
// `placed` e `turn` são a posição/escala e a rotação da instância 2: se a escala é negativa, a rotação é um
// quaternion xyzw (peça da frota); senão, é o yaw de sempre, em xz.
float3 deformAt(float3 p, float layer, float motion, uint instance, float4 pose, float3 air, float4 placed, float4 turn,
                inout float3 normal) {
    if (instance >= 3) return p;
    if (instance == 2) {
        if (placed.w < 0.) {
            const float3 axis = turn.xyz;
            p = p + 2. * cross(axis, cross(axis,p) + turn.w * p);
            normal = normal + 2. * cross(axis, cross(axis,normal) + turn.w * normal);
            return placed.xyz + p;
        }
        float2 axis = turn.xy;
        normal.xz = rotateXZ(normal.xz,axis);
        p.xz = rotateXZ(p.xz,axis);
        return placed.xyz + p * placed.w;
    }
    if (motion > 0.) {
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
    float phase = 3.7 * air.x - 3.2 * p.y + 2.8 * u;
    float ripple = .23 * (.16 + .84 * air.z);
    float gust = air.y + ripple * sin(phase);
    float3 bend = inward * (.23 * abs(gust) + .77 * gust) + along * (.42 * gust);
    float3 derivative = (inward * (.23 * sign(gust) + .77) + .42 * along) * (ripple * cos(phase));
    normal.y -= dot(normal,slope * bend - 3.2 * weight * derivative);
    normal -= along * (2.8 * weight * dot(normal,derivative));
    return p + weight * bend;
}

int poseIndex(float motion) {
    return max(int(round(motion * 255.)) - 1,0);
}

float3 deform(float3 p, float layer, float motion, uint instance, inout float3 normal) {
    return deformAt(p,layer,motion,instance,frame.motion[poseIndex(motion)],
                    float3(frame.air.x,frame.air.w,frame.weather.x),placement.positionScale,placement.rotation,normal);
}

// Onde o mesmo ponto estava no quadro anterior. No passe de movimento o placement não traz vp: vp[0] leva a
// positionScale anterior e vp[1] a rotation anterior. A matriz vai em coluna (-matrix-layout-column-major), então a
// linha de transpose(vp) é a coluna que o C++ grava.
float3 deformBefore(float3 p, float layer, float motion, uint instance) {
    float3 normal = float3(0.);
    const float4x4 rows = transpose(placement.vp);
    return deformAt(p,layer,motion,instance,frame.previousMotion[poseIndex(motion)],frame.previousAir.xyz,
                    rows[0],rows[1],normal);
}
