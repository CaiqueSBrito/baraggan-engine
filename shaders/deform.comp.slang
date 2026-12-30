// Expressão, esqueleto e posição de um corpo por despacho. A saída é o Vertex que
// todos os passes já desenham; os layouts são os de Vertex, MeshVertex e Morph na CPU.
static const uint shapes = 12;

struct Body {
    uint source, count, target, palette; // Em vértices e em juntas.
    float3 origin;
    float collapse;                      // Altura relativa: achata a malha antes de girá-la.
    float3 gaze;                         // Quanto a íris anda sobre o olho, em metros no mundo.
    uint morphs;                         // Primeira palavra da tabela de expressões em `rest`.
    float expression[shapes];
    float3 sway;                         // Quanto a ponta solta do cabelo se afasta do repouso, em metros no mundo.
    uint surface;                        // Face::surface, um byte cada, com 2 valendo 255; no último byte, quantas marcas (4 bits baixos) e a roupa do matte (4 altos).
};
[[vk::push_constant]] ConstantBuffer<Body> body;
[[vk::binding(0)]] ByteAddressBuffer rest; // Aparência de 128 camadas, vértices e expressões.
[[vk::binding(1)]] StructuredBuffer<float4> palette;
[[vk::binding(2)]] RWByteAddressBuffer posed;

static const uint layers = 128, vertexBytes = 52, morphBytes = 4 + 24*shapes, posedBytes = 60;
static const float gazeRange = .0075; // Repetido em flesh.slang.
static const uint blood = 1, band = 1, whole = 2; // Mark e Marking em actors.cpp.
// Quanto cada expressão aprofunda as rugas da testa, entre as sobrancelhas, dos olhos e da boca, na ordem de Shape.
static const float4 folds[shapes] = {
    float4(0.,0.,0.,.10), float4(0.), float4(0.,.9,.5,.55), float4(.7,.35,0.,.15), float4(0.,1.,.55,.5), float4(0.,0.,1.,1.),
    float4(0.), float4(.25,0.,0.,0.), float4(0.), float4(0.,0.,0.,.2), float4(0.,0.,.1,.55), float4(.8,0.,0.,0.)};

[shader("compute")]
[numthreads(64,1,1)]
void main(uint id : SV_DispatchThreadID) {
    if (id >= body.count) return;
    const uint at = 4*layers + vertexBytes*(body.source + id);
    float3 p = asfloat(rest.Load3(at)), n = asfloat(rest.Load3(at + 12));
    const uint2 uv = rest.Load2(at + 24);
    const uint tag = rest.Load(at + 32); // Camada nos 7 bits baixos; expressão + 1 nos demais.
    const uint occlusion = rest.Load(at + 36), joints = rest.Load(at + 40), weights = rest.Load(at + 44);
    const uint layer = tag % layers, morph = tag / layers;
    const float3 still = p; // Repouso: onde as marcas caem, antes das expressões e do collapse.
    if (morph != 0) {
        uint delta = 4*body.morphs + morphBytes*(morph - 1) + 4;
        for (uint j = 0; j < shapes; ++j, delta += 24) {
            if (body.expression[j] == 0.) continue;
            p += asfloat(rest.Load3(delta))*body.expression[j];
            n += asfloat(rest.Load3(delta + 12))*body.expression[j];
        }
    }
    p.y *= body.collapse;
    n.y /= body.collapse;
    float3 position = float3(0.), normal = float3(0.);
    for (uint k = 0; k < 32; k += 8) {
        const float weight = float((weights >> k) & 255u)/255.;
        if (weight == 0.) break;
        const uint row = 3*(body.palette + ((joints >> k) & 255u));
        const float4 x = palette[row], y = palette[row + 1], z = palette[row + 2];
        position += weight*float3(dot(x,float4(p,1.)),dot(y,float4(p,1.)),dot(z,float4(p,1.)));
        normal += weight*float3(dot(x.xyz,n),dot(y.xyz,n),dot(z.xyz,n));
    }
    const float size = dot(normal,normal);
    normal = size > 1e-12 ? normal/sqrt(size) : float3(0.,1.,0.);
    const uint to = posedBytes*(body.target + id);
    // No lugar da luz assada e do céu: força e espessura da superfície, para onde o olho aponta e a aparência da camada.
    const uint look = rest.Load(4*layer), kind = look >> 24;
    const uint power = kind == 0 ? body.surface >> 28 : (body.surface >> (8*(kind - 1))) & 255u; // Matte: a roupa, de 1 a 15.
    // Espessura negativa na pele é ruga: zona (0 testa, 1 entre as sobrancelhas, 2 olhos, 3 boca) e força até .996.
    // No cabelo, é quanto o fio balança.
    const float thinIn = asfloat(rest.Load(at + 48));
    const uint zone = min(uint(max(-thinIn, 0.)), 3u);
    const float force = kind == 1 && thinIn < 0. ? -thinIn - float(zone) : 0.;
    float crease = 0.;
    for (uint j = 0; j < shapes; ++j) crease += body.expression[j]*folds[j][zone];
    const uint crease8 = uint(255.*saturate(force*crease) + .5);
    const float sway = saturate(thinIn);
    posed.Store3(to,asuint(body.origin + position + (kind == 3 ? body.sway*(sway*sway) : float3(0.))));
    posed.Store3(to + 12,asuint(normal));
    posed.Store2(to + 24,uv);
    const uint thin = kind == 3 ? 0u : uint(255.*saturate(thinIn) + .5);
    const uint3 aim = uint3(255.*saturate(.5 + .5*body.gaze/gazeRange) + .5);
    uint sky = asuint(1.), day = power | (thin << 8) | (crease8 << 24), night = 0; // Céu inteiro, sem marca.
    uint dusk = aim.x | (aim.y << 8) | (aim.z << 16);
    const uint marks = (body.surface >> 24) & 15u;
    if (marks != 0 && kind != 2) { // O olho não se marca: a mesma palavra leva o olhar dele.
        float4 field = float4(0.);
        float age = 0., strongest = 0.;
        for (uint m = 0; m < marks; ++m) {
            const uint row = 3*body.palette - 6*(m + 1);
            const float4 spot = palette[row], toward = palette[row + 1], info = palette[row + 2];
            const uint what = asuint(info.x), shape = asuint(info.y);
            if (what <= blood && strongest == 0.) age = info.z; // Longe da marca também: a idade interpola.
            float inside = 0.;
            for (uint k = 0; k < 32; k += 8) {
                const uint share = (weights >> k) & 255u, joint = (joints >> k) & 255u;
                if (share == 0) break;
                const uint4 set = asuint(palette[row + 4 + joint/128]);
                if (((set[(joint/32) & 3u] >> (joint & 31u)) & 1u) != 0) inside += float(share)/255.;
            }
            if (inside == 0.) continue;
            float near = 1.;
            if (shape != whole) {
                float3 away = still - spot.xyz;
                if (what == blood && away.y < 0.) away.y *= .4; // Escorre.
                const float along = dot(away,toward.xyz);
                // Para fora, a marca atravessa a roupa até a pele; do meio para trás, some depressa.
                const float gap = shape == band ? abs(along) : length(away - abs(along)*toward.xyz);
                near = saturate(1. - .5*gap/spot.w);
            }
            const float value = near*inside*toward.w;
            if (what <= blood && value > strongest) { strongest = value; age = info.z; }
            field[what] = max(field[what],value);
        }
        // O repouso é interpolado entre os vértices: todo vértice do corpo grava a marca, não só os que a tocam.
        const float4 middle = palette[3*body.palette - 3]; // Centro e escala do corpo, iguais em todas as marcas.
        // O repouso, com o maior lado do corpo perto de 1,7, para o ruído das bordas.
        const float3 place = saturate(.5 + .5*(still - middle.xyz)*middle.w);
        const uint4 bytes = uint4(255.*field + .5);
        const uint2 plane = uint2(4095.*place.xy + .5);
        sky = asuint(float(plane.x | (plane.y << 12)));
        dusk = uint(255.*age + .5) | (uint(65535.*place.z + .5) << 8);
        day |= bytes.w << 16;
        night = bytes.x | (bytes.y << 8) | (bytes.z << 16);
    }
    posed.Store3(to + 32,uint3(asuint(float(layer)),occlusion,sky)); // Com marca, onde o ponto fica no repouso; sem ela, céu inteiro.
    posed.Store4(to + 44,uint4(day,dusk,night,look));
}
