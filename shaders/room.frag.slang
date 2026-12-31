#include "light.slang"
#include "surface_families.slang"
[[vk::binding(0)]] Sampler2DArray<float4> colorMap;
[[vk::binding(1)]] Sampler2DArray<float4> normalMap;
[[vk::binding(3)]] SamplerCubeShadow lampMap;
[[vk::binding(4)]] Sampler2DShadow beamMap;
#if defined(ACTOR) && !defined(PROBE)
[[vk::binding(11)]] SamplerCube<float4> roomProbe;
#endif
[[vk::binding(19)]] Sampler2DArray<float4> smallColor;
[[vk::binding(20)]] Sampler2DArray<float4> smallNormal;
[[vk::binding(21)]] Sampler2DArray<float4> modelColor;
[[vk::binding(22)]] Sampler2DArray<float4> modelNormal;
[[vk::binding(24)]] SamplerCubeArrayShadow fixedMap;
[[vk::binding(30)]] Sampler2DArray<float4> castColor;
[[vk::binding(31)]] Sampler2DArray<float4> castNormal;
[[vk::binding(36)]] Sampler2DArray<float4> highColor2k;
[[vk::binding(37)]] Sampler2DArray<float4> highNormal2k;
[[vk::binding(38)]] Sampler2DArray<float4> highColor4k;
[[vk::binding(39)]] Sampler2DArray<float4> highNormal4k;

#include "room.slang"
#include "lights.slang"
#include "sun.slang"
#include "penumbra.slang"
#include "runoff.slang"
#ifndef PROBE
#include "valley.slang"
#include "grain.slang"
#endif

// Os corpos do elenco têm a própria variante: a casa não paga pelo que só eles usam.
#ifdef ACTOR
static const bool cast = true;
#else
static const bool cast = false;
#endif

struct Targets {
    float4 color : SV_Target0;
#if !defined(PROBE) && !defined(BLEND)
    float4 normalRough : SV_Target1;
    float4 baseMetal : SV_Target2;
#endif
};

struct SurfaceFrame {
    float3 n, t, b;
    float area;
};

SurfaceFrame surfaceFrame(float3 n, float3 worldDx, float3 worldDy, float2 dx, float2 dy) {
    float3 a = cross(worldDy,n), b = cross(n,worldDx);
    SurfaceFrame basis = {n, a * dx.x + b * dy.x, a * dx.y + b * dy.y, dot(a,worldDx)};
    return basis;
}

float3 surfaceNormal(SurfaceFrame basis, float3 detail) {
    float scale = rsqrt(max(max(dot(basis.t,basis.t), dot(basis.b,basis.b)), 1e-18));
    scale *= sign(basis.area);
    return normalize((detail.x * basis.t + detail.y * basis.b) * scale + detail.z * basis.n);
}

float4 atlasNormal(float3 address, float2 dx, float2 dy, bool thumbnail) {
    return thumbnail ? smallNormal.SampleGrad(address,dx,dy) : normalMap.SampleGrad(address,dx,dy);
}

// Manter o filtro dentro do quadrante, sem repetir a borda oposta da página.
void closeScan(int first, float2 uv, float2 dx, float2 dy, float weight,
               inout float4 albedo, inout float4 detail, int roadPage = 0) {
    float2 q = frac(uv) * 2.;
    float2 local = frac(q);
    float2 margin = min(float2(.22),abs(dx)*2. + abs(dy)*2. + .001);
    local = clamp(local,margin,1.-margin);
    if (weight <= 0.) return;
    int id = first + int(q.x) + 2*int(q.y);
    int page = atlasTable[id].x;
    float3 p = float3(local,page < 0 ? -page-1 : page);
    float4 color = page < 0 ? smallColor.SampleGrad(p,2.*dx,2.*dy) : colorMap.SampleGrad(p,2.*dx,2.*dy);
    if (roadPage != 0) {
        // O último mip guarda a média. A variação fina é a mesma no asfalto,
        // nos remendos e na sarjeta; o tom e a rugosidade vêm da faixa original.
        float3 base = float3(.5,.5,roadPage < 0 ? -roadPage-1 : roadPage);
        float4 target = roadPage < 0 ? smallColor.SampleLevel(base,8.) : colorMap.SampleLevel(base,10.);
        float4 source = page < 0 ? smallColor.SampleLevel(p,8.) : colorMap.SampleLevel(p,10.);
        color.rgb *= target.rgb / max(source.rgb,float3(.001));
        color.a = saturate(color.a + target.a - source.a);
    }
    albedo = lerp(albedo,color,weight);
    detail = lerp(detail,atlasNormal(p,2.*dx,2.*dy,page < 0),weight);
}

float scanHeight(int first, float2 uv, float2 dx, float2 dy) {
    float2 q = frac(uv)*2.;
    int id = first + int(q.x) + 2*int(q.y);
    int page = atlasTable[id].x;
    float2 margin = min(float2(.22),abs(dx)*2. + abs(dy)*2. + .001);
    return atlasNormal(float3(clamp(frac(q),margin,1.-margin),page < 0 ? -page-1 : page),
                       dx*2.,dy*2.,page < 0).a;
}

float2 reliefOffset(float3 address, float2 dx, float2 dy, bool thumbnail,
                    float2 slope, float gain, float uvScale, SurfaceFrame basis, float3 view) {
    float nv = dot(basis.n,view);
    if (abs(basis.area) < 1e-12 || nv <= 0.) return float2(0.);
    // O atlas guarda inclinações, não altura. A curvatura local é uma
    // aproximação de relevo; o A (metalicidade) não participa.
    const float2 axis = float2(.707107,.707107);
    float3 neighbor = address + float3(.002 * axis,0.);
    float2 otherSlope = atlasNormal(neighbor,dx,dy,thumbnail).xy;
    float lift = .0015 * gain * clamp(6. * dot(otherSlope - slope,axis),-.65,.65);
    float2 travel = float2(dot(basis.t,view),dot(basis.b,view)) * (uvScale / (basis.area * max(nv,.25)));
    return clamp(lift * travel,float2(-.004),float2(.004));
}

#if !defined(PROBE) && !defined(BLEND) && !defined(ACTOR)
float2 concreteRelief(float3 address, float2 dx, float2 dy, float encoded, SurfaceFrame basis, float3 V, float away) {
    float nv = dot(basis.n,V);
    float footprint = max(length(dx),length(dy));
    float fade = (1. - smoothstep(3.,7.,away)) * (1. - smoothstep(.006,.017,footprint));
    if (fade <= 0. || nv <= .12 || abs(basis.area) < 1e-12 || encoded < .10) return float2(0.);
    float2 travel = float2(dot(basis.t,V),dot(basis.b,V)) * (.006 * fade / (basis.area * max(nv,.28)));
    travel = clamp(travel,float2(-.009),float2(.009));
    const float stepSize = 1./6.;
    float2 stepUV = -travel * stepSize;
    float2 uv = address.xy;
    float below = -concreteDepth(encoded);
    if (below >= 0.) return float2(0.);
    float depth = 0.;
    for (int i = 0; i < 6; ++i) {
        uv += stepUV;
        depth += stepSize;
        float current = depth - concreteDepth(normalMap.SampleGrad(float3(uv,address.z),dx,dy).a);
        if (current >= 0. || i == 5) {
            float between = saturate(current / max(current - below,1e-5));
            return uv - stepUV * between - address.xy;
        }
        below = current;
    }
    return uv - address.xy;
}
#endif

#include "shading.slang"

#include "flesh.slang"

// Roupas gastas dos anos 2000, em cor linear; o figurante escolhe uma pelo byte de power do matte.
static const float3 clothes[15] = {float3(.20,.30,.42), float3(.06,.09,.15), float3(.36,.33,.20), float3(.72,.66,.52),
    float3(.27,.27,.27), float3(.09,.09,.10), float3(.13,.07,.04), float3(.19,.04,.06), float3(.13,.16,.07),
    float3(.03,.05,.14), float3(.34,.16,.10), float3(.33,.27,.12), float3(.48,.26,.24), float3(.21,.27,.32),
    float3(.66,.64,.58)};

#ifdef MIRROR
[[vk::binding(6)]] Sampler2D<float4> mirrorSurface;
[[vk::binding(7)]] Sampler2D<float4> mirrorPigment;
#endif

[shader("fragment")]
Targets main(Surface s, bool frontFace : SV_IsFrontFace) {
#ifdef MIRROR
    // Só onde a tela mostra metal liso: a moldura e o que está na frente do espelho ficam como estão.
    float4 mirrorTint = mirrorPigment.Load(int3(int2(s.position.xy),0));
    if (mirrorTint.a < .4 || mirrorSurface.Load(int3(int2(s.position.xy),0)).a > .16) discard;
    frontFace = !frontFace; // A imagem rebatida inverte as faces.
#endif
    Targets result;
#if defined(OPAQUE_ATLAS) || defined(OPAQUE_MODEL)
    // Instância 0 ou modelo 2 sem vidro, cartão ou transição. O vértice ainda deforma normalmente.
    const bool canDiscard = false;
    s.sector = 0u;
#elif defined(OPAQUE_SECTOR)
    const bool canDiscard = false; // Rua e fachadas, sem recorte nem solo pintado; ver Sectors::lot.
#else
    const bool canDiscard = solidSector == 0;
#endif
#ifndef BLEND
    // Transparentes apenas no passe BLEND, sobre o lit já formado.
    if (canDiscard && s.blend > .5) discard;
#else
    if (s.blend < .5) discard;
#endif
    // Pontilhado que muda a cada quadro: o acúmulo temporal o vê como transparência.
    float grain = frac(52.982 * frac(dot(s.position.xy,float2(.06711056,.00583715))) + frame.screen.z*.618034);
    if (canDiscard && s.fade != 0. && (s.fade > 0. ? grain >= s.fade : grain < -s.fade)) discard;
#if defined(ACTOR) && !defined(PROBE)
    // O que encosta na lente se dissolve; o modelo de vista é feito para ficar ali.
    if (s.held == 0. && frame.bounce.x == 0. && grain >= smoothstep(.12,.32,distance(s.world,frame.eyeExposure.xyz))) discard;
#endif
    float3 world = s.world;
    float3 tex = s.tex;
    bool terrain = !cast && s.grainLayer == 12. && (s.sector != 0 || tex.x >= 64.);
    if (terrain) tex.xy = world.xz * float2(1.,-1.) / .75;
    float3 diffuse = s.diffuse;
    float2 pixel = s.position.xy;
#ifdef PROBE
    float3 eye = frame.probeCenter.xyz;
#else
    float3 eye = frame.eyeExposure.xyz;
#endif
    float3 V = normalize(eye - world);
    int layer = int(round(tex.z));
#if defined(OPAQUE_ATLAS) || defined(OPAQUE_SECTOR)
    const bool model = false;
#elif defined(OPAQUE_MODEL)
    const bool model = true;
#else
    bool model = layer >= modelBase && !cast;
#endif
#if defined(ACTOR) || defined(OPAQUE_SECTOR)
    bool paintedSoil = false;
#else
    bool paintedSoil = !cast && s.sector != 0u && s.grainLayer == 240.;
#endif
    bool editable = !model && !paintedSoil && layer >= 6 && layer < 80;
    int sourceLayer = layer;
    float4 params = float4(0.,-1.,-1.,0.);
    float3 tint = float3(1.);
    bool unitySource = false;
    if (editable && frame.finish.flags.x > 0) {
        params = frame.finish.materials[layer].params;
        if (params.w > 0.) {
            float4 finishTint = frame.finish.materials[layer].tint;
            tint = finishTint.rgb;
            if (finishTint.w != 0.) {
                int chosen = int(round(abs(finishTint.w))) - 1;
                if (chosen >= 0 && chosen < atlasLayers) {
                    sourceLayer = chosen;
                    unitySource = finishTint.w < 0.;
                }
            }
        }
    }
    bool editedMaterial = params.w > 0.;
    int page = layer - (cast ? castBase : modelBase);
    if (!model && !cast) page = atlasTable[sourceLayer].x;
    float3 address = float3(tex.xy, page < 0 ? -page-1 : page);
    float2 dx = ddx(tex.xy), dy = ddy(tex.xy);
    float3 worldDx = ddx(world), worldDy = ddy(world);
    SurfaceFrame basis = surfaceFrame(normalize(s.n),worldDx,worldDy,dx,dy);
    Flesh flesh = {matte,0.,0.,basis.n,float3(0.),basis.n};
#ifdef ACTOR
    flesh.kind = int(s.flesh.x);
    flesh.power = s.flesh.y;
    flesh.thin = s.thin;
    // Curvatura da malha: é onde a pele dobra que a luz espalhada aparece.
    float bend = (length(ddx(s.n)) + length(ddy(s.n))) / max(length(worldDx) + length(worldDy),1e-6);
    if (flesh.kind == skin)
        flesh.spread = flesh.power * clamp(bend,14.,70.) * float3(.0042,.0016,.0007);
    else if (flesh.kind == eyeball) address.xy = lookThrough(address.xy,s.gaze,V,basis,flesh.axis,flesh.thin);
    else if (flesh.kind == hair) {
        float size = length(basis.b);
        flesh.axis = size > 1e-12 ? basis.b * (sign(basis.area) / size) : float3(0.,1.,0.);
    }
    if (s.cutout > 0.) {
        // Atenua gradientes para preservar fios finos nos mips distantes.
        dx *= .65;
        dy *= .65;
    }
#endif
    if (editedMaterial) {
        address.xy *= params.w;
        dx *= params.w;
        dy *= params.w;
    }
    int high = 0;
#if !defined(PROBE) && !defined(BLEND) && !defined(ACTOR)
    if (!model && !editedMaterial && !paintedSoil && s.sector != 2u && sourceLayer >= 0 && sourceLayer < atlasLayers)
        high = atlasTable[sourceLayer].y;
#endif
    float3 highAddress = float3(address.xy,max(0,high > 4 ? high-5 : high-1));
    float4 detail = cast ? castNormal.SampleGrad(address,dx,dy) :
                    model ? modelNormal.SampleGrad(address,dx,dy) :
                    high > 4 ? highNormal4k.SampleGrad(highAddress,dx,dy) :
                    high > 0 ? highNormal2k.SampleGrad(highAddress,dx,dy) : atlasNormal(address,dx,dy,page < 0);
    bool pavementHeight = !cast && !model && sourceLayer == layer && s.grainLayer == concreteReliefFamily;
#if !defined(PROBE) && !defined(BLEND) && !defined(ACTOR)
    if (pavementHeight && page >= 0 && s.sector != 2u) {
        float2 offset = concreteRelief(address,dx,dy,detail.a,basis,V,distance(eye,world));
        if (any(offset != float2(0.))) {
            address.xy += offset;
            detail = atlasNormal(address,dx,dy,false);
        }
    }
#endif
    float recess = pavementHeight ? concreteDepth(detail.a) : 0.;
    if (pavementHeight) detail.a = 0.;
    if (editedMaterial && params.x > 1. && !unitySource && !pavementHeight) {
        float2 offset = reliefOffset(address,dx,dy,page < 0,detail.xy,params.x - 1.,params.w,basis,V);
        if (any(offset != float2(0.))) {
            address.xy += offset;
            detail = atlasNormal(address,dx,dy,page < 0);
        }
    }
    bool leaf = canDiscard && !cast && s.grainLayer == leafFamily;
    if (leaf) {
        if ((model ? leafCoverage(detail.a,dx,dy,256.) : detail.a) < leafCutoff) discard;
        detail.a = 0.;
    }
    float4 albedo = cast ? castColor.SampleGrad(address,dx,dy) : model ? modelColor.SampleGrad(address,dx,dy) :
                  high > 4 ? highColor4k.SampleGrad(highAddress,dx,dy) :
                  high > 0 ? highColor2k.SampleGrad(highAddress,dx,dy) :
                  page < 0 ? smallColor.SampleGrad(address,dx,dy) : colorMap.SampleGrad(address,dx,dy);
#ifdef ACTOR
    if (s.cutout > 0.) {
        float limit = s.cutout;
        // Com acúmulo temporal, o limiar varia a cada quadro e a ponta dos fios fica translúcida.
        if (flesh.kind == hair && frame.meter.w > 0.)
            limit *= .45 + .95 * frac(52.982 * frac(dot(pixel,float2(.06711056,.00583715))) + frame.screen.z*.618034);
        if (albedo.a < limit) discard;
        albedo.a = s.cutoutRoughness;
    }
    if (flesh.kind == eyeball) albedo.rgb *= .38 + .5 * flesh.thin; // Sombra das pálpebras, que nenhum mapa alcança.
#endif
#ifndef ACTOR
    if (canDiscard && model && s.grainLayer < 0.) {
        // Sorteio independente da troca malha/cartão: interpola vistas sem duplicar silhuetas.
        float3 at = cardAddress(-1. - s.grainLayer,tex.xy,dx,dy,pixel,frame.screen.z);
        albedo = modelColor.SampleLevel(float3(at.xy,address.z),at.z);
        if (albedo.a < cardCutoff) discard;
        // RGB pré-multiplicado pela cobertura na filtragem linear sobre texels vazios pretos.
        albedo.rgb /= albedo.a;
        albedo.a = .85;
    }
    if (paintedSoil) {
        // Seis canais de solo: cor linear, rugosidade em A e normal, misturados pelos pesos do vértice.
        float3 wp = pow(abs(basis.n),float3(4.));
        wp /= max(wp.x + wp.y + wp.z,1e-6);
        float3 tangentT = normalize(basis.t), tangentB = normalize(basis.b);
        float4 soilColor = float4(0.);
        float3 soilNormal = float3(0.);
        float weightSum = 0.;
        // Duas escalas do mesmo solo, em proporção que varia devagar no mundo, escondem a repetição do ladrilho.
        float mixSoil = .47 + .19*sin(dot(world,float3(.431,.17,.257))) + .12*sin(dot(world,float3(-.619,.312,.73)));
        // O canal i desenha o material i da linha da região; o tile dele é a camada de mesmo índice.
        uint2 drawn = uint2(atlasTable[atlasLayers + s.soilRow].xy);
        for (int i = 0; i < 6; ++i) {
            float w = i < 3 ? s.soilA[i] : s.soilB[i - 3];
            if (w <= 0.) continue;
            float tile = float((drawn[i / 4] >> (8 * (i % 4))) & 255u);
            float scale = pow(10.,3.*modelNormal.SampleLevel(float3(0.,0.,tile),0.).a - 1.);
            for (int p = 0; p < 3; ++p) {
                // Projeção triplanar: p=0 é o chão (x,-z); p=1, a escarpa em X; p=2, a escarpa em Z.
                float pw = w * (p == 0 ? wp.y : p == 1 ? wp.x : wp.z);
                if (pw < 1e-3) continue;
                float3 tu = p == 1 ? float3(0.,0.,1.) : float3(1.,0.,0.);
                float3 tv = p == 0 ? float3(0.,0.,-1.) : float3(0.,1.,0.);
                float3 tn = p == 0 ? float3(0.,1.,0.) : p == 1 ? float3(1.,0.,0.) : float3(0.,0.,1.);
                float2 puv = p == 0 ? float2(world.x,-world.z) : p == 1 ? float2(world.z,world.y) : float2(world.x,world.y);
                float2 pdx = p == 0 ? float2(worldDx.x,-worldDx.z) : p == 1 ? float2(worldDx.z,worldDx.y) : float2(worldDx.x,worldDx.y);
                float2 pdy = p == 0 ? float2(worldDy.x,-worldDy.z) : p == 1 ? float2(worldDy.z,worldDy.y) : float2(worldDy.x,worldDy.y);
                float3 addr = float3(puv / scale, tile);
                float4 c = modelColor.SampleGrad(addr,pdx/scale,pdy/scale);
                float3 nt = 2. * modelNormal.SampleGrad(addr,pdx/scale,pdy/scale).xyz - 1.;
                float scale2 = .537/scale;
                float3 addr2 = float3(puv*scale2 + float2(.317,.711), tile);
                c = lerp(c,modelColor.SampleGrad(addr2,pdx*scale2,pdy*scale2),mixSoil);
                // LOD distante conserva a variação de cor do solo e a normal da primeira escala.
                if (s.sector != 2u) nt = lerp(nt,2. * modelNormal.SampleGrad(addr2,pdx*scale2,pdy*scale2).xyz - 1.,mixSoil);
                // Normal da projeção vai ao mundo e depois à base do SurfaceFrame, antes de misturar.
                float3 W = nt.x * tu + nt.y * tv + nt.z * tn;
                soilColor += pw * c;
                soilNormal += pw * float3(dot(W,tangentT),dot(W,tangentB),dot(W,basis.n));
                weightSum += pw;
            }
        }
        if (weightSum > 0.) {
            albedo = soilColor / weightSum;
            detail = float4(normalize(soilNormal) * .5 + .5,0.);
        }
    }
#endif
    int auxCode = int(round(s.auxLayer));
    // Camada trocada ou nova, ou além do que o byte guarda: a tabela diz onde estão as auxiliares.
    if (!cast && !model && !paintedSoil && atlasTable[layer].z != 0) auxCode = atlasTable[layer].z;
    bool scanned = !cast && !model && auxCode > 0 &&
                   (s.grainLayer == 4. || s.grainLayer == 6. || (s.grainLayer >= 12. && s.grainLayer <= 15.));
    int heightPage = auxCode - 1;
    float heightScale = 1.;
    if (scanned && sourceLayer == layer) {
        float near = 1. - smoothstep(4.,7.5,distance(eye,world));
        int first = auxCode - 1;
        bool road = s.grainLayer == 14. || s.grainLayer == 15.;
        closeScan(first,address.xy,dx,dy,near,albedo,detail,road ? page : 0);
        if (terrain) {
            float2 paint = s.tex.xy - float2(64.,0.);
            float grainNoise = rainSmoothNoise(world.xz*17.) - .5;
            float patchNoise = rainSmoothNoise(world.xz*2.7) - .5;
            if (s.sector != 0) {
                float patch = rainSmoothNoise(world.xz*.38);
                paint = float2(.62*patch,.72*(1.-patch));
            }
            float sand = smoothstep(.08,.81,paint.x + .39*patchNoise + .24*grainNoise);
            float gravel = smoothstep(.14,.92,paint.y - .44*patchNoise + .38*grainNoise);
            float a = .75/.94, b = .75/1.12;
            closeScan(first+4,address.xy*a,dx*a,dy*a,sand*near,albedo,detail);
            closeScan(first+8,address.xy*b,dx*b,dy*b,gravel*near,albedo,detail);
            if (gravel > .5) { heightPage += 8; heightScale = b; }
            else if (sand > .5) { heightPage += 4; heightScale = a; }
            albedo.rgb *= .96 + .24*patchNoise + .09*grainNoise;
        }
    }
    float scannedHeight = detail.a;
    if (scanned) {
        auxCode = 0;
        if (sourceLayer == layer) detail.a = 0.;
    }
    float4 aux = float4(0.,0.,0.,1.);
    if (auxCode > 0) {
        int auxLayer = auxCode - 1;
        if (model) {
            aux = modelColor.SampleGrad(float3(address.xy,float(auxLayer)),dx,dy);
        } else {
            int auxPage = atlasTable[auxLayer].x;
            aux = auxPage >= 0
                ? colorMap.SampleGrad(float3(address.xy,float(auxPage)),dx,dy)
                : smallColor.SampleGrad(float3(address.xy,float(-auxPage-1)),dx,dy);
        }
    }
    float3 relief = float3(0.);
#if !defined(PROBE) && !defined(BLEND) && !defined(ACTOR)
    // Assoalho de tábuas: a mancha troca a tábua por outra do atlas, quebrando a repetição.
    if (!unitySource && (s.grainLayer == 8. || s.grainLayer == 24.))
        boards(albedo,detail,world,address,dx,dy,page < 0);
#endif
#ifndef PROBE
    if (!unitySource && !paintedSoil) refine(albedo,detail,s,distance(eye,world),relief);
#endif
    if (s.grainLayer == facadeFamily) {
        s.grainLayer = 6.;
        diffuse.z = 0.; // Aqui o byte é desgaste, não condensação.
    }
#ifdef ACTOR
    // Rugas de expressão: a pele tem a altura no alfa da normal, e não tem metal.
    if (flesh.kind == skin) {
        if (s.crease > .01) creased(address,dx,dy,detail.a,s.crease,basis,worldDx,worldDy,albedo,relief);
        detail.a = 0.;
    }
    // Derivadas fora do ramo, onde os quatro pontos vizinhos as calculam.
    float4 marksDx = ddx(s.marks), marksDy = ddy(s.marks);
    float3 restDx = ddx(s.rest.xyz), restDy = ddy(s.rest.xyz);
    if (any(s.marks > 0.) && flesh.kind != eyeball)
        marked(s.marks,s.rest,marksDx,marksDy,restDx,restDy,basis,worldDx,worldDy,albedo,detail,flesh,relief);
    // Fios do cabelo: largura fixa no mundo, que a textura do cartão não tem.
    if (flesh.kind == hair) {
        const float width = abs(basis.area) / max(length(basis.t),1e-12); // Metros por unidade de u.
        const float2 strand = strands(address.x,width,length(float2(dx.x,dy.x)));
        albedo.rgb *= 1. + .34*strand.x + .22*strand.y;
        flesh.axis = normalize(flesh.axis + basis.n*(.16*strand.x + .14*strand.y)); // O brilho se quebra de fio a fio.
    }
    // Roupa do figurante: a camada fosca troca de cor e mantém a luz do tecido; o byte vem de deform.comp.slang.
    if (flesh.kind == matte && flesh.power > 0.) {
        const uint cloth = uint(round(flesh.power*127.5));
        const float3 color = clothes[(cloth + 7u*uint(layer)) % 15u];
        albedo.rgb = lerp(albedo.rgb,color*clamp(luminance(albedo.rgb)/.06,.55,1.35),.9);
    }
#endif
    float unityOcclusion = unitySource ? saturate(detail.b) : 1.;
    if (editedMaterial) {
        albedo.rgb *= tint;
        if (params.y >= 0.) albedo.a = params.y;
        if (params.z >= 0.) detail.a = params.z;
    }
    float3 emitted = float3(0.);
    if (s.grainLayer == 32.) emitted = albedo.rgb * 1.6; // Lente acesa do veículo.
    if (s.grainLayer == 7.) {
        // Janela acesa ou luminária da rua: a cor da camada é a luz; por baixo dela, vidro escuro.
        emitted = albedo.rgb * (.8 * frame.exterior.z);
        albedo.rgb = float3(.03,.032,.034);
    }
    float3 sky = skyLight();
    float wet = frame.weather.y;
    if (diffuse.z * wet > 0.) {
        // Verniz úmido junto ao vidro: preservar o relevo das fibras.
        float coat = saturate(wet * diffuse.z * (.32 + .63 * max(s.n.y,0.)));
        albedo.rgb *= 1. - .23 * coat;
        albedo.a = lerp(albedo.a,.105,coat);
        detail.xy = lerp(detail.xy,float2(.5),.55 * coat);
    }
    bool editedDecal = false;
    int firstDecal = paintedSoil ? frame.finish.flags.z >> 2 : 0;
    if ((editable || paintedSoil) && frame.finish.flags.y > firstDecal)
        editedDecal = applyDecals(albedo,world,basis.n,firstDecal,frame.finish.flags.y);
    float3 normalDetail;
    if (unitySource) {
        // Fonte Unity: RG é o normal codificado; B é AO e A é metalicidade.
        float2 slope = detail.rg * 2. - 1.;
        if (editedMaterial && params.x != 1.) slope *= params.x;
        normalDetail = float3(slope,sqrt(saturate(1. - dot(slope,slope))));
    } else {
        normalDetail = 2. * detail.xyz - 1.;
        if (editedMaterial && params.x != 1.) {
            normalDetail.xy *= params.x;
            normalDetail.z = max(normalDetail.z,.001);
        }
    }
    exteriorWet(albedo,normalDetail,world,basis.n,diffuse.y,basis.t,basis.b,
                s.grainLayer,s.sector != 0u,diffuse.x,frame.air.x,frame.weather.x,frame.weather.y);
#if defined(ACTOR) && !defined(PROBE)
    // A vista recebe só as fontes da cena. Alargar os brilhos mais estreitos antes da BRDF e da reflexão,
    // sem transformar metal em tecido nem apagar a variação de rugosidade da textura.
    if (s.held > 0.) albedo.a = sqrt(lerp(albedo.a * albedo.a,1.,.10));
#endif
    float3 N = surfaceNormal(basis,normalDetail);
    if (any(relief != float3(0.))) N = normalize(N + relief);
    // Cartões de cabelo/barba são dupla-face: inverter normal no verso para não escurecer. Roupa também tem avesso, e o
    // de pele é o vão da boca ou dos olhos.
    if (cast && !frontFace) {
        // Membrana fina tem dois lados: só a pele grossa e a ruga (thin < .5) escurecem pelo avesso.
        if (flesh.kind == skin && flesh.thin < .5) {
            albedo.rgb *= .06;
            albedo.a = 1.;
            flesh.power = 0.;
        }
        N = -N;
        flesh.facing = -flesh.facing;
    }
    if (leaf) N = leafFacing(N,V);
    float3 bias = .003 * basis.n;
    float contact = frame.effects.y > 0. ? pow(diffuse.x,1.4) * (1. - .24 * recess * recess) : 1.;
    // Só o que vem de uma fonte: um cômodo sem janela nem lâmpada fica preto.
    float3 ambient = (sky * diffuse.y + frame.effects.x * s.indirect) * unityOcclusion;
#if defined(ACTOR) && !defined(PROBE)
    // A sonda da rua é centrada no olho, onde o corpo de terceira pessoa pode cobrir a cúpula.
    float viewDay = s.held > 0. && frame.exterior.x > 0. && frame.probeExtent.x == 0. ?
                    frame.exterior.w * frame.daylight.x : 0.;
    // Na rua a grade da casa termina na fachada: o céu através das janelas não representa a vista.
    // Aproximar a cúpula do preparo pela fração do hemisfério acima do horizonte e o rebote do chão.
    if (s.held > 0. && frame.exterior.x > 0. && frame.exterior.w > 0.) {
        float upper = saturate(.5 + .5 * N.y);
        float3 street = sky * lerp(.16 * frame.effects.x,.67,upper);
        // A sonda só acompanha a câmera com reflexos ativos. O mip amplo traz a sombra e a cor locais;
        // limitar pelo céu evita que uma lâmpada vire uma segunda luz direta sobre as mãos.
        if (frame.effects.x > 0. && frame.effects.z > 0.)
            street = lerp(street,min(sky,roomProbe.SampleLevel(N,7.).rgb),.35);
        if (viewDay > 0.) {
            // A cúpula aberta integra .67 + .33 * cos(theta) com peso cosseno: .89 no topo.
            // Embaixo, a luz diurna rebatida no chão e nas fachadas, ausente na grade da casa.
            float3 dome = sky * lerp(.36 * frame.effects.x,.89,upper);
            street = lerp(street,max(street,dome),frame.daylight.x);
        }
        ambient = lerp(ambient,street,frame.exterior.w);
    }
#endif
    float3 light = albedo.rgb * (1. - detail.a) * ambient * contact;
    float3 clear = float3(0.);
    // Frente e contraluz compartilham o mesmo filtro. Uma sombra fechada
    // também dispensa a marcha no relevo, que só pode atenuar a luz direta.
    bool frontSun = lit(flesh,N,frame.sun.xyz);
    bool throughLeaf = !frontSun && leaf && dot(N,frame.sun.xyz) < 0.;
    if (frontSun || throughLeaf) {
        float3 shift = throughLeaf ? .004 * frame.sun.xyz : emerges(flesh,frame.sun.xyz);
        clear.r = visibility(any(shift != 0.) ? sunCoord(world + shift) : s.shadow,
                             world + shift,throughLeaf ? -N : basis.n,pixel);
    }
    if (clear.r > 0. && frontSun) {
        if (scanned && sourceLayer == layer) {
            // Marcha curta rumo ao sol no mapa de altura, só na luz direta rasante.
            float3 L = frame.sun.xyz;
            float nl = dot(basis.n,L);
            float grazing = 1. - smoothstep(.15,.72,nl);
            if (abs(basis.area) > 1e-12 && nl > 0. && grazing > 0. && distance(eye,world) < 3.) {
                float2 slope = float2(dot(basis.t,L),dot(basis.b,L)) / basis.area;
                float stepLength = terrain ? .0016 : .0008;
                float obstacle = 0.;
                for (int j = 1; j <= 4; ++j) {
                    float travel = stepLength * j;
                    float h = scanHeight(heightPage,(address.xy + slope*travel)*heightScale,
                                         dx*heightScale,dy*heightScale);
                    obstacle = max(obstacle,h - scannedHeight - nl*travel/(terrain ? .012 : .006));
                }
                clear.r *= 1. - .68 * grazing * smoothstep(.01,.14,obstacle) *
                           (1. - smoothstep(1.5,3.,distance(eye,world)));
            }
        }
        light += respond(flesh,N,V,frame.sun.xyz,albedo.rgb,albedo.a,detail.a,unityOcclusion) * directLight() *
                 bled(flesh,clear.r);
    } else if (clear.r > 0. && throughLeaf) {
        light += leafTransmission(N,V,frame.sun.xyz,albedo.rgb) * directLight() * clear.r;
    }
    if (tex.z < 1.5) {
        // O linho recebe também luz pelo avesso, com a trama ainda visível.
        light += albedo.rgb * sky * (.036*openness(diffuse.y) + .62*diffuse.y) * contact;
    }
    float4 lamp = effectiveLamp();
    if (lamp.w > 0.) {
        float3 delta = lamp.xyz - world;
        float r2 = dot(delta,delta);
        float3 L = normalize(delta);
        float transmission = .32 + .68 * smoothstep(.32,.78,abs(L.y));
        if (lit(flesh,N,L)) {
            clear.g = lampVisibility(bias + emerges(flesh,L) - delta,pixel);
            light += respond(flesh,N,V,L,albedo.rgb,albedo.a,detail.a,unityOcclusion) * bled(flesh,clear.g) *
                     frame.lampColor.rgb * (1.21 * transmission * lamp.w / (.07 + r2));
        }
        // O tecido da cúpula difunde a luz por dentro, sem acender a haste de metal.
        float cloth = smoothstep(.12,.22,length(delta.xz)) * (1. - smoothstep(.375,.40,length(delta.xz)));
        light += frame.lampColor.rgb * (lamp.w * cloth) * (1. - detail.a) * exp(-9. * delta.y * delta.y) * (.64 + 1.45 * albedo.rgb);
    }
    float glow = 1.;
    uint2 near = lightsAt(world);
    for (uint item = near.x; item < near.x + near.y; ++item) {
        ScreenLight lamp = screenLights[lightLists[item]];
        float3 delta = lamp.position.xyz - world;
        float r2 = dot(delta,delta);
        if (lamp.position.w < 0.) {
            // O bulbo pertence à fonte que está dentro dele e apaga com ela.
            if (r2 < bulbReach*bulbReach) glow = 0.;
            continue;
        }
        float4 color = lamp.color;
        float reach = color.w * color.w;
        if (r2 < reach && (leaf || (lit(flesh,N,normalize(delta)) && (flesh.kind != matte || dot(basis.n,delta) > 0.)))) {
            // O brilho cheio termina em 5/7 do alcance.
            float power = 1.6 * lamp.position.w * (1. - smoothstep(reach * (25./49.),reach,r2)) / (.16 + r2);
            float4 cone = lamp.cone;
            float3 L = normalize(delta);
            power *= smoothstep(cone.w,lerp(cone.w,1.,.25),-dot(L,cone.xyz));
            if (power <= 0.) continue;
            float3 from = emerges(flesh,L) - delta;
            float seen = localVisibility(lamp.shadow,from,basis.n,pixel,diffuse.y);
            if (power * seen > 0.) {
                if (leaf && dot(N,L) < 0.)
                    light += leafTransmission(N,V,L,albedo.rgb) * color.rgb * (power * seen);
                else
                    light += respond(flesh,N,V,L,albedo.rgb,albedo.a,detail.a,unityOcclusion) * bled(flesh,seen) *
                             color.rgb * power;
            }
        }
    }
#ifndef PROBE
    float beamLight = 0.;
    if (frame.beam.w > 0.) {
        float3 delta = frame.beam.xyz - world;
        float3 L = normalize(delta);
        if (lit(flesh,N,L)) {
            // De perto a pupila se fecharia: sem o piso, o rosto a um metro fica branco.
            float reach = cast ? max(dot(delta,delta),5.) : dot(delta,delta);
            float intensity = 14. * flashlight(world + bias + emerges(flesh,L),pixel,clear.b) / (.24 + reach);
            light += respond(flesh,N,V,L,albedo.rgb,albedo.a,detail.a,unityOcclusion) * torch * intensity;
            beamLight = max(dot(N,L),0.) * intensity * (1. - detail.a);
        }
    }
#endif
#ifdef BLEND
    // O vidro liso quase não espalha luz direta: sobra só a película de sujeira.
    light *= lerp(.12,1.,saturate(albedo.a * 1.4));
    // O reflexo direto da fonte ofusca sem apagar o que está atrás do vidro.
    light /= 1. + 2.5 * luminance(light);
#endif
    if (any(aux.rgb > 0.)) light += aux.rgb * (glow * s.emission);
    light += emitted;
#ifdef BLEND
    float nv = max(dot(N,V),0.);
    float3 f0 = lerp(float3(.04),albedo.rgb,detail.a);
    float3 fresnel = f0 + (1. - f0) * pow(1. - nv,5.);
    if (s.grainLayer == exteriorGlassFamily) {
        // Sobre o fundo opaco do vão: a transmissão domina de frente e o reflexo, de raspão.
        aux.a = lerp(.18,1.,luminance(fresnel) * frame.effects.z);
        if (frame.effects.z > 0.) {
            float3 ray = reflect(-V,N);
            float2 uv = valleyUV(ray,world);
            float2 dx = ddx(uv), dy = ddy(uv);
            float3 reflected = climateReflection(landscape(uv,dx,dy,1.7*albedo.a,false),ray,albedo.a);
            light += reflected * fresnel * (.75 * frame.effects.z / aux.a);
        }
    } else {
        light += fresnel * sky * ((1. - saturate(albedo.a)) * .35 * frame.effects.z * openness(diffuse.y));
    }
#endif
#ifndef PROBE
    light = horizon(light,world,eye);
#endif
#if !defined(PROBE) && !defined(BLEND)
    // O reflexo do olho é o da lágrima, liso e curvo.
    if (flesh.kind == eyeball) {
        N = flesh.axis;
        albedo.a = lerp(.6,lerp(albedo.a,.16,min(flesh.power,1.)),flesh.thin);
    }
    // Pele e cabelo refletem o cômodo sem nitidez, e quem está num vão, como os dentes, quase não o vê.
    float outRough = flesh.kind == hair || flesh.kind == skin ? max(albedo.a,.8) : albedo.a;
    if (cast && flesh.kind != eyeball) outRough = lerp(1.,outRough,smoothstep(.2,.9,diffuse.x));
#ifdef ACTOR
    if (viewDay > 0.) {
        // O termo difuso zera no metal. Integrar também o reflexo largo do céu diurno, sem
        // repetir a radiância que lighting.frag já vai buscar na sonda nessa direção.
        float3 ray = reflect(-V,N);
        float3 dome = sky * lerp(.30 * frame.effects.x,.80,saturate(.5 + .5 * ray.y));
        if (frame.effects.z > 0.) {
            float3 captured = roomProbe.SampleLevel(ray,7. * outRough).rgb * skyReflectionScale(N,outRough,detail.a);
            dome = max(dome - captured,float3(0.));
        }
        float3 f0 = lerp(float3(.04),albedo.rgb,detail.a);
        light += dome * f0 * (viewDay * (1. - .94 * outRough * outRough));
    }
#endif
    result.normalRough = float4(encodeNormal(N),sqrt(min(1.,beamLight * .25)),outRough);
    float3 pigment = sqrt(albedo.rgb);
    // O vidro reserva RGB zero no G-buffer UNORM8; manter o preto opaco distinguível.
    if ((editedMaterial || editedDecal) && all(pigment < float3(.5 / 255.)))
        pigment = float3(1. / 255.);
    result.baseMetal = float4(pigment, detail.a);
    if (frame.debug.x == 5) light = clear;
    if (frame.debug.x == 6)
        light = albedo.rgb * (1. - detail.a) * (frame.effects.x * s.indirect) * contact;
    if (frame.debug.x == 10) {
        // Consultar em fluxo uniforme, sem derivar o deslocamento de paralaxe.
        float2 mipUV = tex.xy * (editedMaterial ? params.w : 1.);
        float modelMip = cast ? castColor.CalculateLevelOfDetail(mipUV) : modelColor.CalculateLevelOfDetail(mipUV);
        float smallMip = smallColor.CalculateLevelOfDetail(mipUV);
        float atlasMip = colorMap.CalculateLevelOfDetail(mipUV);
        float mip = model || cast ? modelMip : page < 0 ? smallMip : atlasMip;
        light = mipColor(mip,page < 0);
    }
#endif
#ifdef BLEND
    result.color = float4(light, saturate(aux.a));
#else
#ifdef MIRROR
    light *= mirrorTint.rgb * mirrorTint.rgb;
#endif
    result.color = float4(light, 1.);
#endif
    return result;
}
