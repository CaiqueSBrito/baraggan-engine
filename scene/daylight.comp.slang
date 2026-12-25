// Luz indireta com raios na placa de vídeo: as mesmas fontes, amostras e rebotes de daylight.cpp.
// Todos os vértices avançam juntos, então a luz de cada casa já chega às vizinhas em cada rebote.
#include "daylight.slang"

static const float pi = 3.14159265f;
static const int samples = 64, rays = 256;

struct Point {
    float3 position;
    uint reflectance; // Raiz da refletância, 10 bits por cor.
    float3 normal;
    uint place; // Byte baixo: casa + 1, zero fora delas; bit 8, linho; bit 9, exterior.
};
struct Light { uint day0, day1, day2, night0, night1, night2; }; // Quatro fontes RGB em meia precisão.
struct Result { uint day, dusk, night, lamp, open; }; // `open`: céu e oclusão; alfa de `lamp`: enterrado.
struct Pane { float3 center, horizontal, vertical; };
struct House { float3 corner; uint at, depth, firstPane, panes; };
struct Lamp { float3 position; float power, radius; };

[[vk::binding(0)]] RaytracingAccelerationStructure scene;
[[vk::binding(1)]] StructuredBuffer<uint> indices;
[[vk::binding(2)]] StructuredBuffer<Point> points;
[[vk::binding(3)]] StructuredBuffer<Light> before;
[[vk::binding(4)]] RWStructuredBuffer<Light> after;
[[vk::binding(5)]] RWStructuredBuffer<Result> results;
[[vk::binding(6)]] StructuredBuffer<Pane> panes;
[[vk::binding(7)]] StructuredBuffer<House> houses;
[[vk::binding(8)]] StructuredBuffer<Lamp> lamps;
[[vk::binding(9)]] StructuredBuffer<float3> directions; // Hemisfério e, depois, esfera.
[[vk::binding(10)]] RWStructuredBuffer<uint> field;

struct Work {
    uint first, end;
    uint3 grid;
    uint houseCount, indoorLamps, streetLamps;
    float3 sun[3];
};
[[vk::push_constant]] ConstantBuffer<Work> work;

typealias Query = RayQuery<RAY_FLAG_FORCE_OPAQUE>;
typealias Shadow = RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH>;

bool blocked(float3 from, float3 along, float near, float far) {
    RayDesc ray = {from, near, along, far};
    Shadow query;
    query.TraceRayInline(scene, RAY_FLAG_NONE, 0xff, ray);
    query.Proceed();
    return query.CommittedStatus() != COMMITTED_NOTHING;
}

struct Seen { bool hit; float distance; uint3 face; float3 share; };
Seen look(float3 from, float3 along, float far) {
    RayDesc ray = {from, .0008, along, far};
    Query query;
    query.TraceRayInline(scene, RAY_FLAG_NONE, 0xff, ray);
    query.Proceed();
    Seen seen = {};
    seen.hit = query.CommittedStatus() != COMMITTED_NOTHING;
    if (!seen.hit) return seen;
    const uint at = 3 * query.CommittedPrimitiveIndex();
    const float2 uv = query.CommittedTriangleBarycentrics();
    seen.distance = query.CommittedRayT();
    seen.face = uint3(indices[at], indices[at+1], indices[at+2]);
    seen.share = float3(1. - uv.x - uv.y, uv);
    return seen;
}

float4x3 unpack(Light l) {
    const float2 a = unpackHalf2x16ToFloat(l.day0), b = unpackHalf2x16ToFloat(l.day1), c = unpackHalf2x16ToFloat(l.day2),
                 d = unpackHalf2x16ToFloat(l.night0), e = unpackHalf2x16ToFloat(l.night1), f = unpackHalf2x16ToFloat(l.night2);
    return float4x3(float3(a, b.x), float3(b.y, c), float3(d, e.x), float3(e.y, f));
}

uint half2(float x, float y) { return packHalf2x16(float2(x, y)); }
Light store(float4x3 m) {
    return {half2(m[0].x, m[0].y), half2(m[0].z, m[1].x), half2(m[1].y, m[1].z),
            half2(m[2].x, m[2].y), half2(m[2].z, m[3].x), half2(m[3].y, m[3].z)};
}

float4x3 leaving(Seen seen) {
    return unpack(before[seen.face.x]) * seen.share.x + unpack(before[seen.face.y]) * seen.share.y +
           unpack(before[seen.face.z]) * seen.share.z;
}

float3 reflectance(Point p) {
    const float3 root = float3(p.reflectance & 1023, p.reflectance >> 10 & 1023, p.reflectance >> 20) / 1023.;
    return root * root;
}

uint pack(float3 light, float alpha) {
    const uint4 q = uint4(round(saturate(float4(sqrt(max(light, 0.)), alpha)) * 255.));
    return q.x | q.y << 8 | q.z << 16 | q.w << 24;
}

struct Frame { float3 origin, n, u, w; };
Frame frame(Point p) {
    Frame f;
    f.n = p.normal;
    f.origin = p.position + f.n * .001;
    f.u = normalize(cross(abs(f.n.y) < .95 ? float3(0, 1, 0) : float3(1, 0, 0), f.n));
    f.w = cross(f.n, f.u);
    return f;
}
float3 ray(Frame f, int i) {
    const float3 h = directions[i];
    return f.u * h.x + f.w * h.y + f.n * h.z;
}

// Integração sobre a área do vidro; ver daylight.cpp.
float skylight(float3 position, float3 normal, bool linen, Pane pane) {
    const float3 area = cross(pane.horizontal, pane.vertical), center = pane.center - position;
    const float projected = -dot(area, center);
    if (projected <= 0.) return 0.;
    if (!linen && dot(center, normal) + abs(dot(pane.horizontal, normal)) + abs(dot(pane.vertical, normal)) <= 0.) return 0.;
    const float distance2 = dot(center, center);
    const int count = distance2 < 25. ? 64 : distance2 < 81. ? 16 : 8;
    float sum = 0.;
    for (int i = 0; i < count; ++i) {
        const float u = (2. * i + 1.) / count - 1., w = (2. * ((i * 39) % count) + 1.) / count - 1.;
        const float3 d = center + pane.horizontal * u + pane.vertical * w;
        const float cosine = dot(normal, d);
        if (cosine <= 0. && !linen) continue;
        const float d2 = dot(d, d), side = cosine < 0. ? -1. : 1.;
        if (blocked(position + normal * (.001 * side), d, .0008, 1. + .08 / sqrt(d2))) continue;
        sum += (.67 + .33 * d.y / sqrt(d2)) * max(cosine, -.32 * cosine) / (d2 * d2);
    }
    return min(1., sum * projected * (4. / (count * pi)));
}

float windows(float3 position, float3 normal, bool linen, House house) {
    float light = 0.;
    for (uint i = 0; i < house.panes; ++i) light += skylight(position, normal, linen, panes[house.firstPane + i]);
    return light;
}

// Céu que o vidro joga no ar para dentro e para baixo: um facho largo a 35 graus do horizonte.
float shaft(float3 position, Pane pane) {
    const float3 area = cross(pane.horizontal, pane.vertical), inward = normalize(area);
    const float depth = dot(inward, position - pane.center);
    if (depth < -.25) return 0.;
    // Junto ao vidro, dos dois lados, vale a luz de 20 cm para dentro: a interpolação não apaga a janela.
    position += inward * max(0., .2 - depth);
    const float3 center = pane.center - position, aim = normalize(float3(0., .57, 0.) - .82 * inward);
    const float distance2 = dot(center, center);
    const int count = distance2 < 25. ? 64 : distance2 < 81. ? 16 : 8;
    float sum = 0.;
    for (int i = 0; i < count; ++i) {
        const float u = (2. * i + 1.) / count - 1., w = (2. * ((i * 39) % count) + 1.) / count - 1.;
        const float3 d = center + pane.horizontal * u + pane.vertical * w;
        const float d2 = dot(d, d), away = sqrt(d2);
        if (blocked(position, d, .0008, 1. + .08 / away)) continue;
        float lobe = max(0., dot(d, aim) / away);
        lobe *= lobe; lobe *= lobe; lobe *= lobe; lobe *= lobe; lobe *= lobe;
        sum -= (.08 + 3. * lobe) * dot(d, inward) / (d2 * away);
    }
    return sum * 4. * length(area) / count;
}

// Luz que chega sem rebater, céu visível e oclusão próxima.
[shader("compute")]
[numthreads(64, 1, 1)]
void direct(uint3 id : SV_DispatchThreadID) {
    const uint i = work.first + id.x;
    if (i >= work.end) return;
    const Point p = points[i];
    const Frame f = frame(p);
    const float3 n = f.n, own = reflectance(p);
    const uint place = p.place & 255;
    const bool street = (p.place & 512) != 0;

    float light = place == 0 ? 0. : windows(p.position, n, (p.place & 256) != 0, houses[place - 1]);
    float near = 0.;
    int inner = 0;
    for (int j = 0; j < samples; ++j) {
        const float3 d = ray(f, j);
        const Seen seen = look(f.origin, d, 32.);
        if (!seen.hit) {
            if (place == 0 && d.y > 0.) light += (.67 + .33 * d.y) / samples;
            continue;
        }
        const float close = max(0., 1. - seen.distance / .46);
        near += close * close;
        inner += int(dot(points[seen.face.x].normal, d) > 0.);
    }

    float4x3 leaves;
    for (int k = 0; k < 3; ++k) {
        float3 incident = light * skyColor(k);
        const float cosine = dot(n, work.sun[k]);
        if (cosine > 0. && !blocked(f.origin, work.sun[k], .0008, 36.)) incident += cosine * sunColor(k);
        leaves[k] = own * incident;
    }

    // Só alimenta os rebotes: a chegada direta das lâmpadas é calculada por pixel no jogo.
    float3 bulbs = 0.;
    const uint from = street ? work.indoorLamps : 0, to = street ? work.indoorLamps + work.streetLamps : work.indoorLamps;
    for (uint j = from; j < to; ++j) {
        const Lamp lamp = lamps[j];
        const float3 d = f.origin - lamp.position;
        const float d2 = dot(d, d), distance = sqrt(d2), facing = -dot(n, d);
        if (lamp.power <= 0. || facing <= 0.) continue;
        if (j == 0) {
            // Começar fora da cúpula, com a mesma exclusão do cubo de sombras.
            const float major = max(abs(d.x), max(abs(d.y), abs(d.z)));
            if (major <= lamp.radius || blocked(lamp.position, d, lamp.radius / major, .9999)) continue;
            const float transmission = .32 + .68 * smoothstep(.32, .78, abs(d.y) / distance);
            bulbs += tungsten * (lamp.power * transmission * facing / (distance * (.07 + d2)));
            continue;
        }
        if (d2 > (street ? 196. : 49.) || street && -d.y < .3 * distance) continue; // Fora do cone do poste.
        if (distance > lamp.radius && blocked(lamp.position, d, lamp.radius / distance, .9999)) continue;
        bulbs += tungsten * (lamp.power * facing / (distance * (.16 + d2)));
    }
    leaves[3] = own * bulbs;

    after[i] = store(leaves);
    results[i].open = half2(light, 1. - .84 * near / samples);
    results[i].lamp = inner * 4 >= samples ? 1 : 0;
}

float4x3 arriving(Frame f) {
    float4x3 light = float4x3(0.);
    for (int j = 0; j < samples; ++j) {
        const Seen seen = look(f.origin, ray(f, j), 32.);
        if (seen.hit) light += leaving(seen);
    }
    return light * (1. / samples);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void bounce(uint3 id : SV_DispatchThreadID) {
    const uint i = work.first + id.x;
    if (i >= work.end) return;
    const float4x3 light = arriving(frame(points[i]));
    const float3 own = reflectance(points[i]);
    float4x3 leaves = unpack(before[i]);
    for (int k = 0; k < 4; ++k) leaves[k] += own * light[k];
    after[i] = store(leaves);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void receive(uint3 id : SV_DispatchThreadID) {
    const uint i = work.first + id.x;
    if (i >= work.end) return;
    const float4x3 light = arriving(frame(points[i]));
    const uint buried = results[i].lamp;
    results[i].day = pack(light[0], 0.);
    results[i].dusk = pack(light[1], 0.);
    results[i].night = pack(light[2], 0.);
    results[i].lamp = pack(light[3], buried);
}

// Cubo ambiente em cada célula de 25 cm. O alfa do plano do dia guarda o céu visível; o do entardecer, a raiz da luz de janela no ar.
[shader("compute")]
[numthreads(64, 1, 1)]
void cell(uint3 id : SV_DispatchThreadID) {
    const uint i = work.first + id.x, cells = work.grid.x * work.grid.y * work.grid.z;
    if (i >= work.end) return;
    const uint x = i % work.grid.x, z = i / (work.grid.x * work.grid.y);
    uint owner = work.houseCount - 1;
    while (houses[owner].at > x) --owner;
    const House house = houses[owner];
    if (z >= house.depth) {
        for (uint plane = 0; plane < 24; ++plane) field[plane * cells + i] = 0;
        return;
    }
    const float3 p = house.corner + .125 + .25 * float3(x - house.at, i / work.grid.x % work.grid.y, z);
    float4x3 sum[6];
    for (int face = 0; face < 6; ++face) sum[face] = float4x3(0.);
    for (int j = 0; j < rays; ++j) {
        const float3 d = directions[samples + j];
        const Seen seen = look(p, d, 12.);
        if (!seen.hit) continue;
        const float4x3 light = leaving(seen);
        for (int axis = 0; axis < 3; ++axis) sum[2 * axis + int(d[axis] < 0.)] += light * abs(d[axis]);
    }
    float air = 0.;
    for (uint j = 0; j < house.panes; ++j) air += shaft(p, panes[house.firstPane + j]);
    for (int face = 0; face < 6; ++face) {
        float3 normal = 0.;
        normal[face / 2] = face % 2 == 1 ? -1. : 1.;
        const float sky = windows(p, normal, false, house);
        for (int k = 0; k < 4; ++k)
            field[(6 * k + face) * cells + i] = pack(sum[face][k] * (4. / rays), k == 0 ? sky : k == 1 ? sqrt(air) : 0.);
    }
}
