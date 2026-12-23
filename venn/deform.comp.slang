// Expressão, esqueleto e posição de um corpo por despacho. A saída é o Vertex que
// todos os passes já desenham; os layouts são os de Vertex, MeshVertex e Morph na CPU.
struct Body {
    uint source, count, target, palette; // Em vértices e em juntas.
    float3 origin;
    float collapse;                      // Altura relativa: achata a malha antes de girá-la.
    float3 expression;
    uint morphs;                         // Primeira palavra da tabela de expressões em `rest`.
};
[[vk::push_constant]] ConstantBuffer<Body> body;
[[vk::binding(0)]] ByteAddressBuffer rest; // Aparência de 128 camadas, vértices e expressões.
[[vk::binding(1)]] StructuredBuffer<float4> palette;
[[vk::binding(2)]] RWByteAddressBuffer posed;

static const uint layers = 128, vertexBytes = 48, morphBytes = 76, posedBytes = 60;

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
    if (morph != 0 && any(body.expression != 0.)) {
        uint delta = 4*body.morphs + morphBytes*(morph - 1) + 4;
        for (uint j = 0; j < 3; ++j, delta += 24) {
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
    posed.Store4(to + 44,uint4(0,0,0,rest.Load(4*layer)));                  // Sem luz assada.
}
