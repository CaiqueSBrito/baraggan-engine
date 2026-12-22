#include "light.slang"

// Porte de unity/Assets/Resources/Fuligem/Programa.shader.
// A Unity usa uma RenderTexture 496×376 a 24 Hz como _EmissiveColorMap e
// _EmissiveColor branco × 16. O abajur Unity usa _EmissiveColor (45,27,10)
// (VennRoom.cs:627), luminância Rec.709 29,604. No nativo o abajur visível
// (room.frag.slang:240) é tungsten*(.64+1.45*albedo)*lamp.w; para o linho
// neutro albedo≈0,78, o pico é (1,77; 0,805; 0,274), luminância≈0,973.
// A razão nativa/Unity da emissão é 0,973/29,604≈0,0329, portanto o branco
// ×16 da TV vale 16*0,0329≈0,526 em unidades lineares nativas. O fator único
// abaixo arredonda essa calibração; o ajuste fino será feito na captura.
static const float tvEmission = .50;
static const float tvRate = 24.;

float noise(float2 p) {
    float3 a = frac(p.xyx * float3(.1031,.103,.0973));
    a += dot(a, a.yzx + 33.33);
    return frac((a.x + a.y) * a.z);
}

// Vinheta musical: vinil girando sobre o espectro da emissora.
float3 music(float2 p, float t) {
    float bar = floor(p.x * 23.);
    float height = .09 + .22 * abs(sin(bar * 21. + t * 3.) * cos(bar * .23 - t * 2.));
    float3 c = lerp(float3(.025,.035,.12), float3(.32,.09,.115), p.y + .5);
    if (abs(p.y) < height && frac(p.x * 23.) < .72 && frac(p.y * 48.) < .78)
        c = lerp(float3(.15,.55,.65), float3(1.,.41,.09), abs(p.y) * 3.);
    float r = length(p);
    if (r < .295) {
        float angle = atan2(p.y, p.x) + t * 3.49;
        float shine = pow(abs(cos(angle + .3)), 10.);
        c = float3(.015,.021,.036) + (.7 + .3 * cos(r * 400.)) * (.009 + .19 * shine);
        if (r > .284) c = float3(.86,.57,.25);
        if (r < .106) c = sin(angle) > .32 ? float3(1.,.68,.25) : float3(.78,.115,.041);
        if (r < .017) c = .015;
    }
    return c;
}

// Intervalo: sol sobre a serra, refletido na água.
float3 interval(float2 p, float t) {
    float water = -.135;
    bool reflection = p.y < water;
    float2 q = p;
    if (reflection) {
        q.y = 2. * water - q.y;
        q.x += .055 * (noise(float2(floor(q.y * 230.), floor(t * 9.))) - .5);
    }
    float3 c = lerp(float3(1.,.42,.12), float3(.035,.10,.24), saturate(1.7 * (q.y + .1)));
    float sun = length(q - float2(.14, .085 + .035 * sin(t * .42)));
    if (sun < .135) c = float3(1.,.85,.43);
    for (int i = 0; i < 3; ++i) {
        float x = q.x * 8. + i * 17. + t * .06;
        float ridge = .045 * sin(x) + .019 * sin(2.7 * x) + .009 * cos(9. * x) + .003 * sin(36. * x);
        if (q.y < ridge + .16 * abs(q.x) - i * .053 - .02)
            c = float3(.16,.145,.21) * (1. - i * .39);
    }
    return reflection ? c * float3(.43,.58,.8) : c;
}

struct Screen {
    float4 center; // XYZ em metros; W = ligada e alimentada.
    float4 right;  // Meia-haste em metros; W = avanço do meio do vidro.
    float4 up;     // Meia-haste em metros; W = canal 0/1/2.
};
[[vk::push_constant]] ConstantBuffer<Screen> screen;

struct ScreenVertex {
    float4 position : SV_Position;
    [[vk::location(0)]] float2 uv;
    [[vk::location(1)]] nointerpolation float2 state; // Ligada, canal.
};

[shader("vertex")]
ScreenVertex vertexMain(uint vertex : SV_VulkanVertexID) {
    const float2 corners[6] = {float2(-1.,-1.), float2(1.,-1.), float2(1.,1.),
                                float2(1.,1.), float2(-1.,1.), float2(-1.,-1.)};
    // Grade 8 × 8 que acompanha a curva do vidro.
    uint cell = vertex / 6;
    float2 corner = (float2(cell % 8, cell / 8) + corners[vertex % 6] * .5 + .5) * .25 - 1.;
    float2 curve = 1. - corner * corner;
    float3 front = normalize(cross(screen.right.xyz, screen.up.xyz));
    float3 world = screen.center.xyz + corner.x * screen.right.xyz + corner.y * screen.up.xyz
        + front * (screen.right.w * curve.x * curve.y);
    ScreenVertex o;
    o.position = mul(frame.viewProjection, float4(world, 1.));
    o.uv = float2(corner.x * .5 + .5, .5 - corner.y * .5);
    o.state = float2(screen.center.w, screen.up.w);
    return o;
}

[shader("fragment")]
float4 fragmentMain(ScreenVertex i) : SV_Target0 {
    float2 p = (i.uv - .5) * float2(1.33, 1.);
    float2 edge = max(abs(p) - float2(.53,.365), 0.);
    if (length(edge) > .132) discard; // Cantos redondos: aparece o vidro do modelo.
    if (i.state.x <= 0.) return float4(0., 0., 0., 1.);
    float t = floor(frame.air.x * tvRate) / tvRate;
    float channel = i.state.y;
    float grain = noise(floor(i.uv * float2(350., 260.)) + floor(t * 24.));
    p *= 1. + .09 * dot(p, p);
    float3 c;
    if (channel > 1.5) c = .025 + .4 * grain * grain;
    else c = channel < .5 ? music(p, t) : interval(p, t);
    c *= .85 + .15 * sin(p.y * 940. + t * 4.);
    c = (c + .033 * grain) * saturate(1.13 - dot(p, p));
    return float4(c * tvEmission, 1.);
}
