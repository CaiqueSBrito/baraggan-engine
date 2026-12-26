#include "light.slang"
[[vk::binding(0)]] Sampler2DArray<float4> colorMap;
[[vk::binding(1)]] Sampler2DArray<float4> normalMap;
[[vk::binding(3)]] SamplerCubeShadow lampMap;
[[vk::binding(4)]] Sampler2DShadow beamMap;
[[vk::binding(19)]] Sampler2DArray<float4> smallColor;
[[vk::binding(20)]] Sampler2DArray<float4> smallNormal;
[[vk::binding(21)]] Sampler2DArray<float4> modelColor;
[[vk::binding(22)]] Sampler2DArray<float4> modelNormal;
[[vk::binding(24)]] SamplerCubeArrayShadow fixedMap;
[[vk::binding(30)]] Sampler2DArray<float4> castColor;
[[vk::binding(31)]] Sampler2DArray<float4> castNormal;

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
#ifndef BLEND
    // Transparentes apenas no passe BLEND, sobre o lit já formado.
    if (s.blend > .5) discard;
#else
    if (s.blend < .5) discard;
#endif
    // Pontilhado que muda a cada quadro: o acúmulo temporal o vê como transparência.
    float grain = frac(52.982 * frac(dot(s.position.xy,float2(.06711056,.00583715))) + frame.screen.z*.618034);
    if (s.fade != 0. && (s.fade > 0. ? grain >= s.fade : grain < -s.fade)) discard;
#if defined(ACTOR) && !defined(PROBE)
    if (frame.bounce.x == 0. && grain >= smoothstep(.12,.32,distance(s.world,frame.eyeExposure.xyz))) discard; // O que encosta na lente se dissolve.
#endif
    float3 world = s.world;
    float3 tex = s.tex;
    float3 diffuse = s.diffuse;
    float2 pixel = s.position.xy;
#ifdef PROBE
    float3 eye = frame.probeCenter.xyz;
#else
    float3 eye = frame.eyeExposure.xyz;
#endif
    float3 V = normalize(eye - world);
    int layer = int(round(tex.z));
    bool model = layer >= modelBase && !cast;
    bool editable = layer >= 6 && layer < 80;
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
    if (!model && !cast) page = frame.pages[sourceLayer/4][sourceLayer%4];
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
    float4 detail = cast ? castNormal.SampleGrad(address,dx,dy) :
                    model ? modelNormal.SampleGrad(address,dx,dy) : atlasNormal(address,dx,dy,page < 0);
    if (editedMaterial && params.x > 1. && !unitySource) {
        float2 offset = reliefOffset(address,dx,dy,page < 0,detail.xy,params.x - 1.,params.w,basis,V);
        if (any(offset != float2(0.))) {
            address.xy += offset;
            detail = atlasNormal(address,dx,dy,page < 0);
        }
    }
    float4 albedo = cast ? castColor.SampleGrad(address,dx,dy) : model ? modelColor.SampleGrad(address,dx,dy) :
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
    int auxCode = int(round(s.auxLayer));
    float4 aux = float4(0.,0.,0.,1.);
    if (auxCode > 0) {
        int auxLayer = auxCode - 1;
        if (model) {
            aux = modelColor.SampleGrad(float3(address.xy,float(auxLayer)),dx,dy);
        } else {
            int auxPage = frame.pages[auxLayer/4][auxLayer%4];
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
    if (!unitySource) refine(albedo,detail,s,distance(eye,world),relief);
#endif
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
    if (editable && frame.finish.flags.y > 0)
        editedDecal = applyDecals(albedo,world,basis.n,frame.finish.flags.y);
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
                frame.air.x,frame.weather.x,frame.weather.y);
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
    float3 bias = .003 * basis.n;
    float contact = frame.effects.y > 0. ? pow(diffuse.x,1.4) : 1.;
    // Só o que vem de uma fonte: um cômodo sem janela nem lâmpada fica preto.
    float3 ambient = (sky * diffuse.y + frame.effects.x * s.indirect) * unityOcclusion;
    float3 light = albedo.rgb * (1. - detail.a) * ambient * contact;
    float3 clear = float3(0.);
    if (lit(flesh,N,frame.sun.xyz)) {
        float3 shift = emerges(flesh,frame.sun.xyz);
        clear.r = visibility(any(shift != 0.) ? sunCoord(world + shift) : s.shadow,world + shift,basis.n,pixel);
        light += respond(flesh,N,V,frame.sun.xyz,albedo.rgb,albedo.a,detail.a,unityOcclusion) * directLight() *
                 bled(flesh,clear.r);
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
        if (r2 < reach && lit(flesh,N,normalize(delta)) && (flesh.kind != matte || dot(basis.n,delta) > 0.)) {
            // O brilho cheio termina em 5/7 do alcance.
            float power = 1.6 * lamp.position.w * (1. - smoothstep(reach * (25./49.),reach,r2)) / (.16 + r2);
            float4 cone = lamp.cone;
            float3 L = normalize(delta);
            power *= smoothstep(cone.w,lerp(cone.w,1.,.25),-dot(L,cone.xyz));
            float3 from = emerges(flesh,L) - delta;
            float seen = 1.;
            if (power > 0. && lamp.shadow.z > 0. && lamp.shadow.y < 1.) {
                // Luz da rua ainda sem mapa de sombra: não entra onde não se vê o céu.
                seen = smoothstep(.02,.16,diffuse.y);
                if (lamp.shadow.y > 0.) seen = lerp(seen,fixedVisibility(int(lamp.shadow.x),from,basis.n,pixel),lamp.shadow.y);
            } else if (power > 0.) seen = fixedVisibility(int(lamp.shadow.x),from,basis.n,pixel);
            if (power * seen > 0.)
                light += respond(flesh,N,V,L,albedo.rgb,albedo.a,detail.a,unityOcclusion) * bled(flesh,seen) *
                         color.rgb * power;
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
    if (any(aux.rgb > 0.)) light += aux.rgb * glow;
    light += emitted;
#ifdef BLEND
    float nv = max(dot(N,V),0.);
    float3 f0 = lerp(float3(.04),albedo.rgb,detail.a);
    float3 fresnel = f0 + (1. - f0) * pow(1. - nv,5.);
    light += fresnel * sky * ((1. - saturate(albedo.a)) * .35 * frame.effects.z * openness(diffuse.y));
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
