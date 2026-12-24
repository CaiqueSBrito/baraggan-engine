// Expressão, esqueleto e posição de um corpo por despacho. A saída é o Vertex que
// todos os passes já desenham; os layouts são os de Vertex, MeshVertex e Morph na CPU.
static const uint shapes = 9;

struct Body {
    uint source, count, target, palette; // Em vértices e em juntas.
    float3 origin;
    float collapse;                      // Altura relativa: achata a malha antes de girá-la.
    float3 gaze;                         // Quanto a íris anda sobre o olho, em metros no mundo.
    uint morphs;                         // Primeira palavra da tabela de expressões em `rest`.
    float expression[shapes];
    uint surface;                        // Força da pele, dos olhos e do cabelo, um byte cada.
};
[[vk::push_constant]] ConstantBuffer<Body> body;
[[vk::binding(0)]] ByteAddressBuffer rest; // Aparência de 128 camadas, vértices e expressões.
[[vk::binding(1)]] StructuredBuffer<float4> palette;
[[vk::binding(2)]] RWByteAddressBuffer posed;

static const uint layers = 128, vertexBytes = 52, morphBytes = 4 + 24*shapes, posedBytes = 60;
static const float gazeRange = .0075; // Repetido em flesh.slang.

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
    posed.Store3(to,asuint(body.origin + position));
    posed.Store3(to + 12,asuint(normal));
    posed.Store2(to + 24,uv);
    posed.Store3(to + 32,uint3(asuint(float(layer)),occlusion,asuint(1.))); // Céu inteiro.
    // No lugar da luz assada: força e espessura da superfície, para onde o olho aponta e a aparência da camada.
    const uint look = rest.Load(4*layer), kind = look >> 24;
    const uint power = kind == 0 ? 0 : (body.surface >> (8*(kind - 1))) & 255u;
    const uint thin = uint(255.*saturate(asfloat(rest.Load(at + 48))) + .5);
    const uint3 aim = uint3(255.*saturate(.5 + .5*body.gaze/gazeRange) + .5);
    posed.Store4(to + 44,uint4(power | (thin << 8),aim.x | (aim.y << 8) | (aim.z << 16),0,look));
}
