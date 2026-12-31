// Chamar para todos os fragmentos antes de qualquer ramo/retorno por material.
// Código da camada: família 3 madeira, 4 reboco, 5 trama, 6 reboco com tinta descascada,
// 8 assoalho de tábuas, 9 madeira pintada; +16 marca aresta gasta (só 3, 8 e 9).
// 22 é a 6 na fachada: só descasca na base e onde o vértice marca desgaste.
// 7 é luz e fica fora. layer é a camada de microssuperfície (3/4/5), não a do atlas.
// relief é a inclinação em espaço de mundo a somar à normal final.

// Limiares medidos sobre o campo de falhas e a pátina da madeira (ver grain.py).
// WALL/CEIL: quantis 0.90 e 0.95 do campo de falhas; VARNISH: percentil 40 dos texels positivos.
static const float WALL_FAIL = .8753;
static const float CEIL_FAIL = .9535;
static const float VARNISH = .2627;

// Campo do reboco na base: G são as falhas da tinta, B as trincas.
float4 plasterField(float2 q, float2x2 map, float2 offset, float mip) {
    return colorMap.SampleLevel(float3(mul(map,q) + offset, 4.), mip);
}

// Altura acima do rodapé de cada faixa de tábua pintada (3 m).
float heightAbove(float y) {
    return y - 3. * floor(y / 3. + .02);
}

// Gradiente de um campo no plano da face, em metros do mundo.
float3 fieldGradient(float3 n, float3 worldDx, float3 worldDy, float field) {
    float3 r1 = cross(worldDy,n), r2 = cross(n,worldDx);
    float det = dot(worldDx,r1);
    return (r1 * ddx(field) + r2 * ddy(field)) * (det < 0. ? -1. : 1.);
}

// Assoalho de tábuas: uma mancha de ~4 m troca a tábua por outra do mesmo atlas,
// quebrando a repetição do ladrilho. Chamar só para a família 8 no piso.
void boards(inout float4 albedo, inout float4 detail, float3 world, float3 address, float2 dx, float2 dy, bool thumbnail) {
    const float2x2 mask = float2x2(.20, -.12, .12, .20);
    float m = normalMap.SampleLevel(float3(mul(mask,world.xz) + .11, 3.), 2.).a;
    float k = smoothstep(.46, .54, m);
    if (k <= 0.)
        return;
    float3 other = address + float3(.37, 0., 0.);
    float4 otherColor = thumbnail ? smallColor.SampleGrad(other,dx,dy) : colorMap.SampleGrad(other,dx,dy);
    float4 otherNormal = thumbnail ? smallNormal.SampleGrad(other,dx,dy) : normalMap.SampleGrad(other,dx,dy);
    albedo = lerp(albedo, otherColor, k);
    detail = lerp(detail, otherNormal, k);
}

void refine(inout float4 albedo, inout float4 detail, Surface s, float distanceToEye, out float3 relief) {
    relief = float3(0.);
    float2 uv = s.tex.xy;
    float code = s.grainLayer;
    bool edge = code > 15.5;
    float family = code - (edge ? 16. : 0.);
    if (s.tex.z < .5 || family < 3. || family > 9. || family == 7.)
        return;
    bool painted = family == 9.;
    bool peeling = family == 6.;
    bool wooden = family == 3. || family == 8.;
    float layer = family == 5. ? 5. : (family == 4. || peeling) ? 4. : 3.;
    float3 world = s.world;
    float2 dx = ddx(uv), dy = ddy(uv);
    float3 worldDx = ddx(world), worldDy = ddy(world);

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

    // O micro mantém seu fade por distância e cobertura do pixel.
    // Trama: ladrilho menor, o relevo é subfio. Madeira pintada: metade da força.
    float force = painted ? .5 : 1.;
    float tiling = layer == 5. ? 6. : 8.;
    float weight = 0.;
    if (distanceToEye < 2.3) {
        dx *= tiling;
        dy *= tiling;
        float footprint = sqrt(max(dot(dx, dx), dot(dy, dy)));
        weight = force * dielectric * (1. - smoothstep(.55, 2.3, distanceToEye))
                                    * (1. - smoothstep(.003, .010, footprint));
    }

    float peeled = 0., rim = 0., contact = 0., stain = 0., crackVis = 0.;
    float chip = 0., primer = 0., dirt = 0., sheen = 0.;
    if (layer == 4. || painted) {
        // Plano da face em metros do mundo: não repete com o ladrilho do atlas
        // nem estica como as projeções oblíquas.
        float3 n = normalize(s.n), facing = abs(n);
        bool level = facing.y > .7;
        float side = facing.x > facing.z ? 1. : 0.;
        float2 q = level ? world.xz : float2(lerp(world.x,world.z,side) + 1.7 * side,world.y);
        float2 qx = level ? worldDx.xz : float2(lerp(worldDx.x,worldDx.z,side),worldDx.y);
        float2 qy = level ? worldDy.xz : float2(lerp(worldDy.x,worldDy.z,side),worldDy.y);
        float footprint = max(length(qx),length(qy));
        // Níveis de mip mínimos: poros e grãos não podem pontilhar a borda.
        float level0 = log2(max(footprint,1e-6) * 1024.);

        if (layer == 4.) {
            const float2x2 trowel = float2x2(.6884, -.5798, .5798, .6884);
            const float2x2 swell = float2x2(-.1666, -.2849, .2849, -.1666);
            // O vermelho do reboco é proporcional à altura (grain._plaster).
            // Deslocar no plano da parede mantém poros, tinta e trincas juntos.
            float grainFade = dielectric * (1. - smoothstep(.004,.016,footprint));
            float mip = max(0.,level0 - .15);
            float grain = 0.;
            if (!level && grainFade > 0.) {
                float3 view = normalize(frame.eyeExposure.xyz - world);
                float nv = dot(n,view);
                float3 along = view - n * nv;
                float2 ray = float2(lerp(along.x,along.z,side),along.y) / max(.3,nv);
                float height = plasterField(q,trowel,float2(.1),mip).r - .2158605;
                float fade = smoothstep(.06,.30,nv) * (1. - smoothstep(2.,6.,distanceToEye));
                q += ray * clamp(height * .14,-.0024,.0015) * fade * grainFade;
                grain = clamp((plasterField(q,trowel,float2(.1),mip).r - .2158605) * 6.,-.14,.09) * grainFade;
                albedo.rgb *= 1. + grain;
                albedo.a = saturate(albedo.a - .38 * grain);
            }
            float3 w = normalMap.SampleGrad(float3(mul(trowel,q) + .1, 4.), mul(trowel,qx), mul(trowel,qy)).xyz;
            float4 w2 = normalMap.SampleGrad(float3(mul(swell,q) + .6, 4.), mul(swell,qx), mul(swell,qy));
            // Calombos da desempenadeira: a inclinação volta ao plano da face e ao mundo.
            float2 slope = mul(2. * (w.xy - .502),trowel) * .6 + mul(2. * (w2.xy - .502),swell) / .33;
            slope *= (.65 + (level ? 0. : .42 * grainFade)) * dielectric * (1. - smoothstep(.01,.05,footprint));
            relief = level ? float3(slope.x,0.,slope.y) : side > 0. ? float3(0.,slope.y,slope.x) : float3(slope,0.);

            if (peeling) {
                // Falhas da tinta: campo G em duas escalas, agrupado pela pátina larga.
                // Trincas: campo B; a folga perto da linha escurece o reboco.
                const float2x2 chipFine = float2x2(.26, -.17, .17, .26);
                const float2x2 chipCoarse = float2x2(.40, .73, -.73, .40);
                const float2x2 crackMap = float2x2(.19, -.52, .52, .19);
                const float2x2 broadStain = float2x2(.0428, -.1542, .1542, .0428);
                float grouping = normalMap.SampleLevel(float3(mul(broadStain,q) + .05, 4.),max(2.,level0 - 2.6)).a;
                float fine = plasterField(q, chipFine, float2(.13), max(2.5, level0 - 1.7)).g;
                float coarse = plasterField(q, chipCoarse, float2(.57), max(3., level0 - .27)).g;
                float field = .55 * fine + .45 * coarse + .30 * grouping - (level ? CEIL_FAIL : WALL_FAIL);
                float exposure = code == facadeFamily ?
                    max(s.diffuse.z,.8 * (1. - smoothstep(.10,.85,world.y))) : 1.;
                field -= .30 * (1. - exposure);
                float edgeWidth = .02 + 1.4 * footprint;
                peeled = dielectric * smoothstep(-edgeWidth, edgeWidth, field);
                float3 gradient = fieldGradient(n, worldDx, worldDy, field);
                float steep = dot(gradient,gradient);
                float dist = steep > 1e-20 ? abs(field) * rsqrt(steep) : 1e3;
                rim = dielectric * (1. - peeled) * (1. - smoothstep(.002,.006,dist));
                contact = peeled * (1. - smoothstep(.003,.005,dist));
                stain = lerp(.25,1.,exposure) * dielectric * smoothstep(.50,.72,.5 * grouping + .5 * w2.a);
                // A tinta é mais alta que a massa: a borda inclina para a falha.
                if (steep > 1e-20)
                    relief += (2. * peeled * (1. - peeled) * (1. - smoothstep(.004,.02,footprint)) * rsqrt(steep)) * gradient;

                float crack = plasterField(q, crackMap, float2(.71), max(3., level0 - .85)).b;
                float near = 1. - smoothstep(.02,.08,abs(field));
                // Só uma parte da parede racha: a máscara larga soma a vizinhança da falha.
                float wide = smoothstep(.45,.65,.5 * grouping + .5 * w2.a);
                crackVis = lerp(.2,1.,exposure) * dielectric * crack * (.35 + .65 * near) * saturate(wide + near);
                float3 crackGradient = fieldGradient(n, worldDx, worldDy, crack);
                float crackSteep = dot(crackGradient,crackGradient);
                if (crackSteep > 1e-20)
                    relief += (1.2 * dielectric * crack * (1. - crack) * (1. - smoothstep(.004,.02,footprint)) * rsqrt(crackSteep)) * crackGradient;
            }
        } else {
            // Madeira pintada: a tinta sai em lascas irregulares; a quina solta antes.
            const float2x2 paintMap = float2x2(1.9, -1.33, 1.33, 1.9);
            float h = heightAbove(world.y);
            float cover = edge ? lerp(.22, .55, 1. - smoothstep(1.35, 1.45, h))
                               : lerp(.015, .10, 1. - smoothstep(.40, .50, h));
            float paintField = plasterField(q, paintMap, float2(2., 3.), max(2.5, level0 + 1.2)).g - (1. - cover);
            float edgeWidth = .02 + 1.4 * footprint;
            chip = dielectric * smoothstep(-edgeWidth, edgeWidth, paintField);
            float3 gradient = fieldGradient(n, worldDx, worldDy, paintField);
            float steep = dot(gradient,gradient);
            float dist = steep > 1e-20 ? abs(paintField) * rsqrt(steep) : 1e3;
            primer = dielectric * (1. - chip) * (1. - smoothstep(.0005,.001,dist));
            dirt = smoothstep(.72,.78,h) * (1. - smoothstep(1.12,1.18,h))
                 * smoothstep(.40,.70,patches) * (1. - chip) * wear;
        }
    }

    if (edge && wooden && !painted) {
        // Aresta gasta: o verniz sai na quina e clareia; o uso tira mais onde o fleck passa do limiar.
        sheen = dielectric;
        float worn = smoothstep(VARNISH - .02, VARNISH + .02, flecks);
        albedo.rgb *= 1. + sheen * lerp(.12, .45, worn);
        albedo.a += sheen * .06 * worn;
    }

    if (weight <= 0. && wear <= 0. && peeled <= 0. && rim <= 0. && stain <= 0. && crackVis <= 0.
        && chip <= 0. && primer <= 0. && dirt <= 0. && sheen <= 0.)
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
    // Demão antiga: parede mais clara e menos saturada, na faixa estreita da falha.
    float grey = dot(albedo.rgb,float3(.2126,.7152,.0722));
    albedo.rgb = lerp(albedo.rgb, lerp(float3(grey),albedo.rgb,.82) * 1.12, rim);
    // Sob a tinta fica a massa escura; a borda solta apanha pó e clareia.
    float3 muted = lerp(float3(grey),albedo.rgb,.55);
    albedo.rgb = lerp(albedo.rgb, muted * float3(.62,.58,.52) * (.86 + .28 * flecks) * (1. - .35 * contact), peeled);
    albedo.a += .05 * peeled;
    // A trinca escurece a linha e sua vizinhança.
    albedo.rgb *= 1. - .40 * crackVis;
    // Madeira nua sob a tinta solta; primeiro demão clara na borda da lasca.
        albedo.rgb = lerp(albedo.rgb, float3(.115,.085,.06) * (.75 + .5 * flecks), chip);
    albedo.a = lerp(albedo.a, .8, chip);
    albedo.rgb = lerp(albedo.rgb, albedo.rgb * 1.35 + .03, primer);
    // Sujeira de mão entre 0,75 e 1,15 m: escurece a cor e alisa menos.
    albedo.rgb *= 1. - .06 * dirt;
    albedo.a -= .08 * dirt;
    if (weight > 0.) {
        float3 coord = float3(uv * tiling, layer);
        // Sem fract: o sampler repete e os gradientes não saltam na borda.
        float4 grainBase = colorMap.SampleGrad(coord, dx, dy);
        float3 grainNormal = normalMap.SampleGrad(coord, dx, dy).rgb;
        const float neutralByte = 128. / 255.;
        const float neutralLinear = .2158605; // sRGB byte 128 convertido pelo sampler.
        albedo.rgb *= 1. + (.65 * weight) * (grainBase.r / neutralLinear - 1.);
        albedo.a += (.60 * weight) * (grainBase.a - neutralByte);
        // Soma de derivadas sem assumir que a normal do atlas seja plana.
        float2 slope = (2. * (grainNormal.xy - neutralByte)) / max(2. * grainNormal.z - 1., .1);
        atlas.xy += (weight * atlas.z) * slope;
    }
    albedo.a = clamp(albedo.a, 0., 1.);
    detail.rgb = .5 + .5 * normalize(atlas);
}
