// Reflexos por raios: lê o G-buffer, lança um raio por pixel liso e sombreia o ponto atingido.
#define PROBE // Sombras com uma consulta só, como na sonda.
#include "light.slang"
#include "surface_families.slang"
[[vk::binding(0)]] Sampler2DArray<float4> colorMap;
[[vk::binding(1)]] Sampler2DArray<float4> normalMap;
[[vk::binding(3)]] SamplerCubeShadow lampMap;
[[vk::binding(4)]] Sampler2DShadow beamMap;
[[vk::binding(5)]] Sampler2D<float4> radiance;
[[vk::binding(6)]] Sampler2D<float4> surfaces;
[[vk::binding(7)]] Sampler2D<float4> pigments;
[[vk::binding(8)]] Sampler2D<float4> depthMap;
[[vk::binding(11)]] SamplerCube<float4> roomProbe;
[[vk::binding(17)]] Sampler3D<float4> irradiance;
[[vk::binding(19)]] Sampler2DArray<float4> smallColor;
[[vk::binding(20)]] Sampler2DArray<float4> smallNormal;
[[vk::binding(21)]] Sampler2DArray<float4> modelColor;
[[vk::binding(22)]] Sampler2DArray<float4> modelNormal;
[[vk::binding(24)]] SamplerCubeArrayShadow fixedMap;
[[vk::binding(25)]] Sampler3D<float4> bounceFrom;
[[vk::binding(26)]] Sampler3D<float4> bounceTo;
[[vk::binding(30)]] Sampler2DArray<float4> castColor;
[[vk::binding(31)]] Sampler2DArray<float4> castNormal;
#include "lights.slang"
#include "sun.slang"
#include "penumbra.slang"
#include "valley.slang"
#include "indirect.slang"
#include "shading.slang"
#include "runoff.slang"

// Um por malha dentro da estrutura; como Rays::Piece.
struct Piece {
    uint* vertices;
    uint* indices;
    uint kind;
    uint unused;
};
static const uint House = 0, Model = 1, Cast = 2, Loose = 3, Street = 4;
[[vk::binding(0,1)]] RaytracingAccelerationStructure world;
[[vk::binding(1,1)]] StructuredBuffer<Piece> pieces;
[[vk::binding(2,1)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> reflected;

static const float reach = 120.;             // m
static const float smooth = .25, rough = .57; // Rugosidade em que o raio começa a ceder à sonda e em que ela o substitui.

// Vertex em scene/vertex.hpp, em palavras de 32 bits.
static const uint words = 15;
float3 vector(uint* v, uint at) { return float3(asfloat(v[at]),asfloat(v[at+1]),asfloat(v[at+2])); }
float2 pair(uint* v, uint at) { return float2(asfloat(v[at]),asfloat(v[at+1])); }
float4 bytes(uint* v, uint at) {
    uint c = v[at];
    return float4(c & 255u,(c >> 8) & 255u,(c >> 16) & 255u,c >> 24) / 255.;
}
struct Corners {
    uint* a;
    uint* b;
    uint* c;
    float3 weight;
    float3 blend3(uint at) { return vector(a,at)*weight.x + vector(b,at)*weight.y + vector(c,at)*weight.z; }
    float2 blend2(uint at) { return pair(a,at)*weight.x + pair(b,at)*weight.y + pair(c,at)*weight.z; }
    float4 blend4(uint at) { return bytes(a,at)*weight.x + bytes(b,at)*weight.y + bytes(c,at)*weight.z; }
};
Corners cornersOf(Piece piece, uint triangle, float2 at) {
    uint* i = piece.indices + 3*triangle;
    Corners k;
    k.a = piece.vertices + words*i[0];
    k.b = piece.vertices + words*i[1];
    k.c = piece.vertices + words*i[2];
    k.weight = float3(1. - at.x - at.y,at);
    return k;
}

// O raio atravessa o vidro dos modelos e os vãos entre os fios.
bool solid(Piece piece, uint triangle, float2 at) {
    Corners k = cornersOf(piece,triangle,at);
    float4 look = bytes(k.a,14);
    float family = round(bytes(k.a,11).w*255.);
    if (piece.kind == Model) return look.b <= .5 && (family != leafFamily ||
        modelNormal.SampleLevel(float3(k.blend2(6),asfloat(k.a[8])),1.).a >= leafCutoff);
    if (piece.kind == Street && family == exteriorGlassFamily) return false;
    if (piece.kind == Street && family == leafFamily) {
        int layer = int(round(asfloat(k.a[8])));
        int page = atlasTable[layer].x;
        float2 uv = k.blend2(6);
        return (page < 0 ? smallNormal.SampleLevel(float3(uv,-page-1),1.).a :
                           normalMap.SampleLevel(float3(uv,page),2.).a) >= leafCutoff;
    }
    if (piece.kind != Cast || look.g == 0.) return true;
    return castColor.SampleLevel(float3(k.blend2(6),asfloat(k.a[8])),1.).a >= look.g;
}

float3 probeAt(float3 p, float3 ray, float blur) {
    float3 halfSize = frame.probeExtent.xyz;
    if (halfSize.x == 0.) return roomProbe.SampleLevel(ray,blur*7.).rgb;
    float3 local = clamp(p - frame.probeCenter.xyz,-halfSize,halfSize);
    float3 distances = abs(select(ray >= 0.,halfSize,-halfSize) - local) / max(abs(ray),float3(1e-6));
    return roomProbe.SampleLevel(local + min(distances.x,min(distances.y,distances.z))*ray,blur*7.).rgb;
}
// O brilho do ambiente no ponto atingido, que a luz direta não traz.
float3 gloss(float3 p, float3 N, float3 V, float3 base, float blur, float metal) {
    float3 f0 = lerp(float3(.04),base,metal);
    float grazing = pow(1. - saturate(dot(N,V)),5.);
    return frame.effects.z * probeAt(p,reflect(-V,N),blur) * lerp(f0,max(f0,float3(1. - blur)),grazing) * (1. - .94*blur*blur);
}

// O que já está na tela vem pronto dela, com todo o detalhe.
bool shown(float3 p, float3 ray, out float3 light) {
    light = float3(0.);
    float4 clip = projectWorld(p);
    if (clip.w <= .05) return false;
    float2 uv = .5 + .5*clip.xy/clip.w;
    if (any(clamp(uv,0.,1.) != uv)) return false;
    float z = depthMap.SampleLevel(uv,0.).r;
    if (z <= 0. || abs(linearDepth(z) - clip.w) > .012 + .006*clip.w) return false;
    float4 pigment = pigments.SampleLevel(uv,0.);
    float4 surface = surfaces.SampleLevel(uv,0.);
    float3 N = decodeNormal(surface.xy);
    if (all(pigment.rgb == 0.) || dot(N,ray) > -.05) return false;
    light = radiance.SampleLevel(uv,0.).rgb + gloss(p,N,-ray,pigment.rgb*pigment.rgb,surface.a,pigment.a);
    return true;
}

// Mesmas contas de room.vert e room.frag, sem o que só se nota de perto.
// `cone`: largura do raio ao chegar, em metros.
float3 shadeHit(Piece piece, uint triangle, float2 at, float3x4 place, float3 p, float3 ray, float cone, float2 pixel) {
    Corners k = cornersOf(piece,triangle,at);
    bool cast = piece.kind == Cast, model = piece.kind == Model;
    float3 n = normalize(mul(place,float4(k.blend3(3),0.)));
    float2 uv = k.blend2(6);
    float3 material = k.blend3(8);
    int layer = int(round(asfloat(k.a[8])));
    float4 day = k.blend4(11), dusk = k.blend4(12), night = k.blend4(13), bulb = k.blend4(14);
    float4 look = bytes(k.a,14);
    // Ponto do ladrilho visível pelo cone do raio e base da tangente.
    float3 origin = vector(k.a,0);
    float3 e1 = mul(place,float4(vector(k.b,0) - origin,0.)), e2 = mul(place,float4(vector(k.c,0) - origin,0.));
    float2 d1 = pair(k.b,6) - pair(k.a,6), d2 = pair(k.c,6) - pair(k.a,6);
    float density = sqrt(abs(d1.x*d2.y - d1.y*d2.x) / max(length(cross(e1,e2)),1e-9));

    bool editable = !cast && !model && layer >= 6 && layer < 80;
    float4 params = float4(0.,-1.,-1.,0.);
    float3 tint = float3(1.);
    int source = layer;
    bool unitySource = false;
    if (editable && frame.finish.flags.x > 0) {
        params = frame.finish.materials[layer].params;
        if (params.w > 0.) {
            float4 finishTint = frame.finish.materials[layer].tint;
            tint = finishTint.rgb;
            int chosen = int(round(abs(finishTint.w))) - 1;
            if (chosen >= 0 && chosen < atlasLayers) {
                source = chosen;
                unitySource = finishTint.w < 0.;
            }
        }
    }
    bool edited = params.w > 0.;
    if (edited) {
        uv *= params.w;
        density *= params.w;
    }
    int page = cast || model ? layer : atlasTable[source].x;
    float3 address = float3(uv,page < 0 ? -page-1 : page);
    float lod = log2(max(cone*density*(page < 0 || model ? 256. : 1024.),1e-6));
    float4 albedo, detail;
    if (cast) { albedo = castColor.SampleLevel(address,lod); detail = castNormal.SampleLevel(address,lod); }
    else if (model) { albedo = modelColor.SampleLevel(address,lod); detail = modelNormal.SampleLevel(address,lod); }
    else if (page < 0) { albedo = smallColor.SampleLevel(address,lod); detail = smallNormal.SampleLevel(address,lod); }
    else { albedo = colorMap.SampleLevel(address,lod); detail = normalMap.SampleLevel(address,lod); }
    if (cast && look.g > 0.) albedo.a = look.r;
    if (cast && round(look.a*255.) == 1.) detail.a = 0.; // Pele (skin em flesh.slang): o alfa é a altura das rugas, não metal.
    float3 aux = float3(0.);
    int auxCode = cast ? 0 : int(round(look.a*255.));
    // Como em room.frag: a tabela vale no lugar do byte, menos no solo pintado.
    if (!cast && !model && atlasTable[layer].z != 0 && round(bytes(k.a,11).w*255.) != 240.) auxCode = atlasTable[layer].z;
    if (auxCode > 0) {
        if (model) aux = modelColor.SampleLevel(float3(uv,float(auxCode-1)),lod).rgb;
        else {
            int auxPage = atlasTable[auxCode-1].x;
            aux = auxPage >= 0 ? colorMap.SampleLevel(float3(uv,float(auxPage)),lod).rgb
                               : smallColor.SampleLevel(float3(uv,float(-auxPage-1)),lod-2.).rgb;
        }
    }
    float family = cast ? 0. : round(bytes(k.a,11).w*255.);
    if (model && family != leafFamily) family = 0.;
    if (family == facadeFamily) family = 6.;
    // Como em room.vert: os instrumentos do veículo (peças, byte 200 em diante) só acendem com alimentação.
    if (piece.kind == House && family != 32. && round(bytes(k.a,13).w*255.) >= 200.) aux *= frame.cabin.w;
    bool pavementHeight = source == layer && family == concreteReliefFamily;
    float recess = pavementHeight ? concreteDepth(detail.a) : 0.;
    if (pavementHeight) detail.a = 0.;
    float occlusion = unitySource ? saturate(detail.b) : 1.;
    if (edited) {
        albedo.rgb *= tint;
        if (params.y >= 0.) albedo.a = params.y;
        if (params.z >= 0.) detail.a = params.z;
    }
    float3 emitted = float3(0.);
    if (!cast && round(bytes(k.a,11).w*255.) == 32.) emitted = albedo.rgb*1.6;
    if (!cast && round(bytes(k.a,11).w*255.) == 7.) {
        emitted = albedo.rgb*(.8*frame.exterior.z);
        albedo.rgb = float3(.03,.032,.034);
    }
    if (editable && frame.finish.flags.y > 0) applyDecals(albedo,p,n,0,frame.finish.flags.y);

    float3 N = n;
    float3 slope = 2.*detail.xyz - 1.;
    if (unitySource) slope.z = sqrt(saturate(1. - dot(slope.xy,slope.xy)));
    if (edited && params.x != 1.) slope.xy *= params.x;
    float3 a = cross(e2,n), b = cross(n,e1);
    float3 t = a*d1.x + b*d2.x, u = a*d1.y + b*d2.y;
    float size = max(dot(t,t),dot(u,u));
    if (size > 1e-18) N = normalize((slope.x*t + slope.y*u)*(rsqrt(size)*sign(dot(a,e1))) + max(slope.z,.001)*n);
    float3 V = -ray;
    bool leaf = (piece.kind == Street || model) && family == leafFamily;
    if (leaf) detail.a = 0.;
    if (leaf) {
        n = leafFacing(n,V);
        N = leafFacing(N,V);
    } else if (cast && dot(n,V) < 0.) { // Verso de tecido ou mecha.
        n = -n;
        N = -N;
    }

    Bounce bounce = bounceAt(p,n,piece.kind == House ? 0u : piece.kind == Street ? 8u : piece.kind == Model ? 2u : 3u,
                             material.z,day,dusk,night,bulb);
    float2 water = exteriorMoisture(albedo,p,n,bounce.sky,family,piece.kind == Street,material.y,frame.weather.y);
    if (water.x > 0.) N = normalize(lerp(N,n,.96 * water.x));
    float3 sky = skyLight();
    float contact = frame.effects.y > 0. ? pow(material.y,1.4) * (1. - .24 * recess * recess) : 1.;
    float3 light = albedo.rgb*(1. - detail.a)*(sky*bounce.sky + frame.effects.x*bounce.indirect)*occlusion*contact;
    if (dot(N,frame.sun.xyz) > 0.)
        light += shade(N,V,frame.sun.xyz,albedo.rgb,albedo.a,detail.a,occlusion)*directLight()
               * visibility(sunCoord(p + .004*n),p,n,pixel);
    else if (leaf && dot(N,frame.sun.xyz) < 0.) {
        float3 toward = p + .004 * frame.sun.xyz;
        light += leafTransmission(N,V,frame.sun.xyz,albedo.rgb) * directLight() *
                 visibility(sunCoord(toward),toward,-N,pixel);
    }
    if (!cast && !model && layer < 2) light += albedo.rgb*sky*(.036*openness(bounce.sky) + .62*bounce.sky)*contact;

    float4 lamp = effectiveLamp();
    if (lamp.w > 0.) {
        float3 delta = lamp.xyz - p;
        float3 L = normalize(delta);
        if (dot(N,L) > 0.)
            light += shade(N,V,L,albedo.rgb,albedo.a,detail.a,occlusion)*frame.lampColor.rgb
                   * ((1.21*lamp.w)*(.32 + .68*smoothstep(.32,.78,abs(L.y)))/(.07 + dot(delta,delta))*lampVisibility(.003*n - delta,pixel));
        float cloth = smoothstep(.12,.22,length(delta.xz))*(1. - smoothstep(.375,.40,length(delta.xz)));
        light += frame.lampColor.rgb*(lamp.w*cloth)*(1. - detail.a)*exp(-9.*delta.y*delta.y)*(.64 + 1.45*albedo.rgb);
    }
    float glow = 1.;
    uint2 near = lightsAt(p);
    for (uint item = near.x; item < near.x + near.y; ++item) {
        ScreenLight source = screenLights[lightLists[item]];
        float3 delta = source.position.xyz - p;
        float r2 = dot(delta,delta);
        if (source.position.w < 0.) {
            if (r2 < bulbReach*bulbReach) glow = 0.;
            continue;
        }
        float limit = source.color.w*source.color.w;
        if (r2 >= limit) continue;
        float3 L = normalize(delta);
        if (!leaf && (dot(N,L) <= 0. || dot(n,L) <= 0.)) continue;
        float power = 1.6*source.position.w*(1. - smoothstep(limit*(25./49.),limit,r2))/(.16 + r2)
                    * smoothstep(source.cone.w,lerp(source.cone.w,1.,.25),-dot(L,source.cone.xyz));
        if (power <= 0.) continue;
        float clear = localVisibility(source.shadow,-delta,n,pixel,bounce.sky);
        float3 response = leaf && dot(N,L) < 0. ? leafTransmission(N,V,L,albedo.rgb) :
                          shade(N,V,L,albedo.rgb,albedo.a,detail.a,occlusion);
        light += response * source.color.rgb * (power*clear);
    }
    if (frame.beam.w > 0.) {
        float3 delta = frame.beam.xyz - p;
        float3 L = normalize(delta);
        float clear;
        if (dot(N,L) > 0.)
            light += shade(N,V,L,albedo.rgb,albedo.a,detail.a,occlusion)*torch
                   * (14.*flashlight(p + .003*n,pixel,clear)/(.24 + dot(delta,delta)));
    }
    light += aux*glow + emitted + gloss(p,N,V,albedo.rgb,albedo.a,detail.a);
    return horizon(light,p,frame.eyeExposure.xyz);
}

// Normal do próprio triângulo, pelos vizinhos de profundidade mais próxima.
float3 facet(float2 uv, float3 p, float3 n) {
    float2 step = 1./frame.screen.xy;
    float3 side[2];
    for (int axis = 0; axis < 2; ++axis) {
        float2 to = axis == 0 ? float2(step.x,0.) : float2(0.,step.y);
        float3 ahead = positionAt(uv + to,depthMap.SampleLevel(uv + to,0.).r) - p;
        float3 behind = p - positionAt(uv - to,depthMap.SampleLevel(uv - to,0.).r);
        side[axis] = dot(ahead,ahead) < dot(behind,behind) ? ahead : behind;
    }
    float3 g = cross(side[0],side[1]);
    float size = dot(g,g);
    if (size < 1e-20) return n;
    g *= rsqrt(size);
    return dot(g,n) < 0. ? -g : g;
}

[shader("compute")]
[numthreads(8,8,1)]
void main(uint2 id : SV_DispatchThreadID) {
    if (any(float2(id) >= frame.screen.xy)) return;
    float2 pixel = float2(id) + .5, uv = pixel/frame.screen.xy;
    float z = depthMap.SampleLevel(uv,0.).r;
    float4 surface = surfaces.SampleLevel(uv,0.);
    float3 eye = frame.eyeExposure.xyz;
    if (z <= 0. || surface.a >= rough || frame.effects.z <= 0.) {
        reflected[id] = float4(0.);
        return;
    }
    float3 p = positionAt(uv,z);
    float away = distance(p,eye);
    float weight = (1. - smoothstep(smooth,rough,surface.a))*(1. - smoothstep(30.,45.,away));
    if (weight <= 0.) {
        reflected[id] = float4(0.);
        return;
    }
    float3 V = (eye - p)/away, n = decodeNormal(surface.xy);
    if (dot(n,V) < 0.) n = -n;
    // Oito bits por eixo dobram a imagem de um espelho: quase plano, vale o triângulo.
    if (surface.a < .15) {
        float3 flat = facet(uv,p,n);
        bool mirror = surface.a < .06 && pigments.SampleLevel(uv,0.).a > .5; // Nele, o próprio relevo gravado é ruído.
        n = normalize(lerp(n,flat,mirror ? smoothstep(.985,.9962,dot(n,flat)) : smoothstep(.9985,.9999,dot(n,flat))));
    }
    float3 mirror = reflect(-V,n);
    float blur = surface.a*surface.a;
    float3 u = normalize(cross(abs(mirror.y) > .95 ? float3(1,0,0) : float3(0,1,0),mirror));
    float seed = frac(52.982*frac(dot(pixel,float2(.06711056,.00583715))) + frame.screen.z*.618034);
    float2 noise = float2(seed,frac(seed*19.33))*2. - 1.;
    // O vidro não treme: a película é lisa e o fundo atravessa.
    if (all(pigments.SampleLevel(uv,0.).rgb == 0.)) noise = float2(0.);

    RayDesc ray;
    ray.Origin = p + n*.018;
    ray.Direction = normalize(mirror + .52*blur*(u*noise.x + cross(mirror,u)*noise.y));
    ray.TMin = 0.;
    ray.TMax = reach;
    RayQuery<RAY_FLAG_NONE> query;
    query.TraceRayInline(world,RAY_FLAG_NONE,0xff,ray);
    while (query.Proceed())
        if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE &&
            solid(pieces[query.CandidateInstanceID() + query.CandidateGeometryIndex()],
                  query.CandidatePrimitiveIndex(),query.CandidateTriangleBarycentrics()))
            query.CommitNonOpaqueTriangleHit();

    float3 light;
    if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
        float t = query.CommittedRayT();
        float3 hit = ray.Origin + t*ray.Direction;
        if (!shown(hit,ray.Direction,light)) {
            float cone = 2.*(away + t)/(frame.screen.y*frame.air.z) + .5*blur*t;
            light = shadeHit(pieces[query.CommittedInstanceID() + query.CommittedGeometryIndex()],
                             query.CommittedPrimitiveIndex(),query.CommittedTriangleBarycentrics(),
                             query.CommittedObjectToWorld3x4(),hit,ray.Direction,cone,pixel);
        }
        if (frame.debug.x == 0) light = weatherFogAlong(light,ray.Origin,hit);
    } else {
        // Onde a superfície já borra a paisagem, o mesmo céu liso da sonda.
        float misty = smoothstep(.08,.30,surface.a);
        light = misty < 1. ? landscape(valleyUV(ray.Direction,eye),float2(.002,0.),float2(0.,.002),0.,false) : float3(0.);
        light = climateReflection(lerp(light,skyLight(),misty),ray.Direction,surface.a) *
                skyReflectionScale(n,surface.a,pigments.SampleLevel(uv,0.).a);
    }
    // Um ponto muito claro não vira faísca numa superfície que o espalharia.
    light *= min(1.,lerp(60.,1.5,smoothstep(.1,.35,surface.a))/max(luminance(light),1e-4));
    reflected[id] = float4(light,weight);
}
