// Chamar para todos os fragmentos antes de qualquer ramo/retorno por material.
// layer é a camada de microssuperfície (3/4/5; 6: reboco com tinta descascada),
// não a camada original do atlas.
// relief é a inclinação em espaço de mundo a somar à normal final.
void refine(inout float4 albedo, inout float4 detail, Surface s, float distanceToEye, out float3 relief) {
    relief = float3(0.);
    float2 uv = s.tex.xy;
    float layer = s.grainLayer;
    float3 world = s.world;
    float2 dx = ddx(uv), dy = ddy(uv);
    float3 worldDx = ddx(world), worldDy = ddy(world);
    if (s.tex.z < .5 || layer < 3. || layer > 6.)
        return;
    bool peeling = layer == 6.;
    if (peeling)
        layer = 4.;

    // Alguns atlas misturam madeira e ferragens; o A original continua intacto.
    float dielectric = 1. - smoothstep(.02, .15, detail.a);
    if (dielectric <= 0.)
        return;

    // Projeções oblíquas com orientações e escalas distintas: sem costuras do
    // atlas nem repetição em fase nas paredes e nas superfícies horizontais.
    const float2x3 broad = float2x3(float3(.27, .05, .20), float3(-.13, .29, .10));
    const float2x3 breakup = float2x3(float3(.30, -.16, .62), float3(.46, .52, -.09));
    float patchScale = layer == 3. ? 1.85 : layer == 5. ? 1.22 : 1.;
    float3 p = world * patchScale, px = worldDx * patchScale, py = worldDy * patchScale;
    float patches = normalMap.SampleGrad(float3(mul(broad,p), layer), mul(broad,px), mul(broad,py)).a;
    float flecks = normalMap.SampleGrad(float3(mul(breakup,p), layer), mul(breakup,px), mul(breakup,py)).a;
    float wear = dielectric * smoothstep(.34, .68, lerp(patches, flecks, .30));

    // O micro mantém seu fade original por distância e cobertura do pixel.
    // Madeira/reboco: ladrilho de 12,5 cm; no atlas têxtil o relevo é subfio.
    float tiling = layer == 5. ? 18. : 8.;
    float weight = 0.;
    if (distanceToEye < 1.65) {
        dx *= tiling;
        dy *= tiling;
        float footprint = sqrt(max(dot(dx, dx), dot(dy, dy)));
        weight = dielectric * (1. - smoothstep(.55, 1.65, distanceToEye))
                            * (1. - smoothstep(.003, .010, footprint));
    }
    float peeled = 0., rim = 0., stain = 0.;
    if (layer == 4.) {
        // Plano da face em metros do mundo: não repete com o ladrilho do atlas
        // nem estica como as projeções oblíquas.
        float3 n = normalize(s.n), facing = abs(n);
        bool level = facing.y > .7;
        float side = facing.x > facing.z ? 1. : 0.;
        float2 q = level ? world.xz : float2(lerp(world.x,world.z,side) + 1.7 * side,world.y);
        float2 qx = level ? worldDx.xz : float2(lerp(worldDx.x,worldDx.z,side),worldDx.y);
        float2 qy = level ? worldDy.xz : float2(lerp(worldDy.x,worldDy.z,side),worldDy.y);
        float footprint = max(length(qx),length(qy));
        const float2x2 trowel = float2x2(.6884, -.5798, .5798, .6884);
        const float2x2 swell = float2x2(-.1666, -.2849, .2849, -.1666);
        float3 w = normalMap.SampleGrad(float3(mul(trowel,q) + .1, 4.), mul(trowel,qx), mul(trowel,qy)).xyz;
        float4 w2 = normalMap.SampleGrad(float3(mul(swell,q) + .6, 4.), mul(swell,qx), mul(swell,qy));
        // Calombos da desempenadeira: a inclinação volta ao plano da face e ao mundo.
        float2 slope = mul(2. * (w.xy - .502),trowel) * .6 + mul(2. * (w2.xy - .502),swell) / .33;
        slope *= .65 * dielectric * (1. - smoothstep(.01,.05,footprint));
        relief = level ? float3(slope.x,0.,slope.y) : side > 0. ? float3(0.,slope.y,slope.x) : float3(slope,0.);
        if (peeling) {
            const float2x2 islands = float2x2(.31, 0., 0., .31);
            const float2x2 tears = float2x2(.5159, -.6502, .6502, .5159);
            const float2x2 chips = float2x2(-1.3126, -2.2443, 2.2443, -1.3126);
            const float2x2 broadStain = float2x2(.0428, -.1542, .1542, .0428);
            // A deformação pelo relevo rasga o contorno, que deixa de ser arredondado.
            // Níveis de mip mínimos: poros e grãos não podem pontilhar a borda.
            float level0 = log2(max(footprint,1e-6) * 1024.);
            float2 r = q + (normalMap.SampleLevel(float3(mul(trowel,q) + .1, 4.),max(4.5,level0)).xy - .502) * .9
                         + (normalMap.SampleLevel(float3(mul(swell,q) + .6, 4.),max(3.5,level0 - 1.6)).xy - .502) * 1.6;
            float grouping = normalMap.SampleLevel(float3(mul(broadStain,r) + .05, 4.),max(2.,level0 - 2.6)).a;
            float field = .34 * normalMap.SampleLevel(float3(mul(islands,r) + .2, 4.),max(3.,level0 - 1.7)).a
                        + .30 * normalMap.SampleLevel(float3(mul(tears,r) + .4, 4.),max(3.6,level0 - .3)).a
                        + .28 * normalMap.SampleLevel(float3(mul(chips,r) + .7, 4.),max(4.,level0 + 1.)).a
                        // O campo largo agrupa as falhas e deixa trechos conservados;
                        // o teto sofre menos atrito que as paredes.
                        + .62 * grouping - (level ? .81 : .75);
            float edge = .02 + 1.4 * footprint;
            peeled = dielectric * smoothstep(-edge,edge,field);
            rim = dielectric * smoothstep(-.055,0.,field) * (1. - peeled);
            stain = dielectric * smoothstep(.50,.72,.5 * grouping + .5 * w2.a);
            // A tinta é mais alta que a massa: a borda inclina para a falha.
            float3 r1 = cross(worldDy,n), r2 = cross(n,worldDx);
            float det = dot(worldDx,r1);
            float3 gradient = (r1 * ddx(field) + r2 * ddy(field)) * (det < 0. ? -1. : 1.);
            float steep = dot(gradient,gradient);
            if (steep > 1e-20)
                relief += (2. * peeled * (1. - peeled) * (1. - smoothstep(.004,.02,footprint)) / sqrt(steep)) * gradient;
        }
    }
    if (weight <= 0. && wear <= 0. && peeled <= 0. && rim <= 0. && stain <= 0.)
        return;

    float3 atlas = 2. * detail.rgb - 1.;
    if (wear > 0.) {
        float3 tint;
        float roughness, bump;
        float up = normalize(s.n).y;
        if (layer == 4.) {
            // A parte baixa do reboco recebe mais marcas; o teto fica mais íntegro.
            float low = 1. - smoothstep(1.10, 2.55, world.y);
            wear *= (.38 + .62 * low) * (1. - .70 * abs(up));
            tint = float3(-.047, -.052, -.058);
            roughness = .024;
            bump = .10;
        } else {
            // A altura e a orientação só pesam manchas existentes: não pintam
            // uma faixa de contato nem dependem da posição de um móvel.
            float reach = smoothstep(.08, .42, world.y) * (1. - smoothstep(.90, 1.55, world.y));
            float top = smoothstep(-.35, .85, up);
            if (layer == 3.) {
                wear *= (.38 + .62 * top) * (.65 + .35 * reach);
                tint = float3(.039, .031, .023);
                roughness = .042;
                bump = -.12;
            } else {
                wear *= (.35 + .65 * top) * (.18 + .82 * reach);
                tint = float3(.041, .044, .046);
                roughness = -.031;
                bump = -.16;
            }
        }
        albedo.rgb *= 1. + wear * tint;
        albedo.a += wear * roughness;
        atlas.xy *= 1. + wear * bump;
    }
    // Umidade antiga escurece trechos largos da tinta.
    albedo.rgb *= 1. - float3(.17,.19,.23) * stain;
    // Sob a tinta fica a massa escura; a borda solta apanha pó e clareia.
    float grey = dot(albedo.rgb,float3(.2126,.7152,.0722));
    albedo.rgb = lerp(albedo.rgb * (1. + .10 * rim),lerp(float3(grey),albedo.rgb,.55) * float3(.64,.60,.55) * (.86 + .28 * flecks),peeled);
    albedo.a += .05 * peeled;
    if (weight > 0.) {
        float3 coord = float3(uv * tiling, layer);
        // Sem fract: o sampler repete e os gradientes não saltam na borda.
        float4 grainBase = colorMap.SampleGrad(coord, dx, dy);
        float3 grainNormal = normalMap.SampleGrad(coord, dx, dy).rgb;
        const float neutralByte = 128. / 255.;
        const float neutralLinear = .2158605; // sRGB byte 128 convertido pelo sampler.
        albedo.rgb *= 1. + (.65 * weight) * (grainBase.rgb / neutralLinear - 1.);
        albedo.a += (.60 * weight) * (grainBase.a - neutralByte);
        // Soma de derivadas sem assumir que a normal do atlas seja plana.
        float2 slope = (2. * (grainNormal.xy - neutralByte)) / max(2. * grainNormal.z - 1., .1);
        atlas.xy += (weight * atlas.z) * slope;
    }
    albedo.a = clamp(albedo.a, 0., 1.);
    detail.rgb = .5 + .5 * normalize(atlas);
}
