struct Placement {
    float4x4 vp;
    float4 positionScale;
    float4 rotation;
};
[[vk::push_constant]] ConstantBuffer<Placement> placement;
static const int windSlot = 123; // Como em sectors.hpp.
static const int rigSlot = 200; // Como em visibility.hpp.

float2 rotateXZ(float2 v, float2 axis) {
    return axis * v.x + float2(-axis.y,axis.x) * v.y;
}

// Balanço do tecido: `inward` aponta para dentro do cômodo, `along` corre pela parede e `height` é sobre o piso.
float3 sway(float3 p, float3 inward, float3 along, float height, float3 air, float4 wind, inout float3 normal) {
    float u = dot(p,along);
    // Faixa de amarração a 1,645 m e argolas no varão imóveis.
    float low = clamp((1.61 - height) / .4,0.,1.);
    float high = clamp((height - 1.68) / .91,0.,1.);
    float arch = high * (1. - high);
    float weight = .059 * low * low + .43 * arch * arch;
    float slope = -.295 * low + (.86 / .91) * arch * (1. - 2. * high);
    float phase = 3.7 * air.x - 3.2 * height + 2.8 * u;
    float3 bend, derivative;
    if (wind.w > 0.) {
        float speed = length(wind.xy);
        float3 direction = float3(wind.x,0.,wind.y) / max(.01,speed);
        float3 drift = inward * dot(direction,inward) + .60 * along * dot(direction,along);
        float pulse = .33 * clamp(wind.z / 12.,0.,1.);
        bend = drift * (min(speed / 12.,1.5) + pulse * (.5 + .5 * sin(phase)));
        derivative = drift * (.5 * pulse * cos(phase));
    } else {
        float ripple = .23 * (.16 + .84 * air.z);
        float gust = air.y + ripple * sin(phase);
        bend = inward * (.23 * abs(gust) + .77 * gust) + along * (.42 * gust);
        derivative = (inward * (.23 * sign(gust) + .77) + .42 * along) * (ripple * cos(phase));
    }
    normal.y -= dot(normal,slope * bend - 3.2 * weight * derivative);
    normal -= along * (2.8 * weight * dot(normal,derivative));
    return p + weight * bend;
}

// O ar é tempo, vento legado e chuva; a pose vale para portas e móveis (motion > 0).
// `placed` e `turn` são a posição/escala e a rotação da instância 2: se a escala é negativa, a rotação é um
// quaternion xyzw (peça da frota); senão, é o yaw de sempre, em xz.
// `night.a` é o byte de movimento. De 8 em diante a instância é um bloco do exterior; neles só as casas o usam.
float3 deformAt(float3 p, float layer, float4 night, uint instance, float4 pose, float3 air, float4 placed, float4 turn,
                float4 wind, inout float3 normal) {
    const bool sector = instance >= 8;
    if (instance >= 3 && !sector) return p;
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
    // Tecido de casa em setor (byte 123): a parede pode estar virada para qualquer lado e o piso, a qualquer altura;
    // night.r traz o rumo para dentro, em voltas/256, e night.gb, a altura sobre o piso em milímetros.
    if (sector && int(round(night.a * 255.)) == windSlot) {
        float yaw = night.r * (255. / 256.) * 6.2831853;
        float3 inward = float3(sin(yaw),0.,cos(yaw));
        float height = (round(night.g * 255.) + 256. * round(night.b * 255.)) * .001;
        return sway(p,inward,float3(inward.z,0.,-inward.x),height,air,wind,normal);
    }
    if (night.a > 0.) {
        normal.xz = rotateXZ(normal.xz,pose.xy);
        p.xz = rotateXZ(p.xz,pose.xy) + pose.zw;
        return p;
    }
    // O painel, a bainha e o vivo têm UVs independentes. O deslocamento
    // em metros mantém as costuras unidas, inclusive nas projeções de sombra.
    if (layer != 1. || sector) return p;
    bool side = p.x < -2.;
    return sway(p,side ? float3(1,0,0) : float3(0,0,1),side ? float3(0,0,-1) : float3(1,0,0),p.y,air,wind,normal);
}

int poseIndex(float motion) {
    return clamp(int(round(motion * 255.)) - 1,0,127);
}

// Peça articulada do veículo, só nas malhas das casas; -1 nas demais.
int rigIndex(float motion, uint instance) {
    const int code = int(round(motion * 255.));
    return code >= rigSlot && (instance < 2 || instance >= 8) ? min(code - rigSlot,24) : -1;
}

float3 rigged(float3 p, float4 turn, float3 at, inout float3 normal) {
    normal += 2. * cross(turn.xyz, cross(turn.xyz,normal) + turn.w * normal);
    return p + 2. * cross(turn.xyz, cross(turn.xyz,p) + turn.w * p) + at;
}

float3 deform(float3 p, float layer, float4 night, uint instance, inout float3 normal) {
    const int part = rigIndex(night.a,instance);
    if (part >= 0) return rigged(p,frame.rigTurn[part],frame.rigAt[part].xyz,normal);
    return deformAt(p,layer,night,instance,frame.motion[poseIndex(night.a)],
                    float3(frame.air.x,frame.air.w,frame.weather.x),placement.positionScale,placement.rotation,
                    frame.localWind,normal);
}

// Onde o mesmo ponto estava no quadro anterior. No passe de movimento o placement não traz vp: vp[0] leva a
// positionScale anterior e vp[1] a rotation anterior. A matriz vai em coluna (-matrix-layout-column-major), então a
// linha de transpose(vp) é a coluna que o C++ grava.
float3 deformBefore(float3 p, float layer, float4 night, uint instance) {
    float3 normal = float3(0.);
    const int part = rigIndex(night.a,instance);
    if (part >= 0) return rigged(p,frame.previousRigTurn[part],frame.previousRigAt[part].xyz,normal);
    const float4x4 rows = transpose(placement.vp);
    return deformAt(p,layer,night,instance,frame.previousMotion[poseIndex(night.a)],frame.previousAir.xyz,
                    rows[0],rows[1],frame.previousLocalWind,normal);
}
