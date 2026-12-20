// Chamar para todos os fragmentos antes de qualquer ramo/retorno por material.
// layer é a camada de microssuperfície (4/5/6), não a camada original do atlas.
void refine(inout vec4 albedo, inout vec4 detail, vec2 uv, float layer, float distanceToEye) {
    vec2 dx = dFdx(uv), dy = dFdy(uv);
    vec3 worldDx = dFdx(world), worldDy = dFdy(world);
    if (tex.z < .5 || (layer != 4. && layer != 5. && layer != 6.))
        return;

    // Alguns atlas misturam madeira e ferragens; o A original continua intacto.
    float dielectric = 1. - smoothstep(.02, .15, detail.a);
    if (dielectric <= 0.)
        return;

    // Projeções oblíquas com orientações e escalas distintas: sem costuras do
    // atlas nem repetição em fase nas paredes e nas superfícies horizontais.
    const mat2x3 broad = mat2x3(vec3(.27, .05, .20), vec3(-.13, .29, .10));
    const mat2x3 breakup = mat2x3(vec3(.30, -.16, .62), vec3(.46, .52, -.09));
    float patchScale = layer == 4. ? 1.85 : layer == 6. ? 1.22 : 1.;
    vec3 p = world * patchScale, px = worldDx * patchScale, py = worldDy * patchScale;
    float patches = textureGrad(normalMap, vec3(p * broad, layer), px * broad, py * broad).a;
    float flecks = textureGrad(normalMap, vec3(p * breakup, layer), px * breakup, py * breakup).a;
    float wear = dielectric * smoothstep(.34, .68, mix(patches, flecks, .30));

    // O micro mantém seu fade original por distância e cobertura do pixel.
    // Madeira/reboco: ladrilho de 12,5 cm; no atlas têxtil o relevo é subfio.
    float tiling = layer == 6. ? 18. : 8.;
    float weight = 0.;
    if (distanceToEye < 1.65) {
        dx *= tiling;
        dy *= tiling;
        float footprint = sqrt(max(dot(dx, dx), dot(dy, dy)));
        weight = dielectric * (1. - smoothstep(.55, 1.65, distanceToEye))
                            * (1. - smoothstep(.003, .010, footprint));
    }
    if (weight <= 0. && wear <= 0.)
        return;

    vec3 atlas = 2. * detail.rgb - 1.;
    if (wear > 0.) {
        vec3 tint;
        float roughness, relief;
        float up = normalize(n).y;
        if (layer == 5.) {
            // A parte baixa do reboco recebe mais marcas; o teto fica mais íntegro.
            float low = 1. - smoothstep(1.10, 2.55, world.y);
            wear *= (.38 + .62 * low) * (1. - .70 * abs(up));
            tint = vec3(-.047, -.052, -.058);
            roughness = .024;
            relief = .10;
        } else {
            // A altura e a orientação só pesam manchas existentes: não pintam
            // uma faixa de contato nem dependem da posição de um móvel.
            float reach = smoothstep(.08, .42, world.y) * (1. - smoothstep(.90, 1.55, world.y));
            float top = smoothstep(-.35, .85, up);
            if (layer == 4.) {
                wear *= (.38 + .62 * top) * (.65 + .35 * reach);
                tint = vec3(.039, .031, .023);
                roughness = .042;
                relief = -.12;
            } else {
                wear *= (.35 + .65 * top) * (.18 + .82 * reach);
                tint = vec3(.041, .044, .046);
                roughness = -.031;
                relief = -.16;
            }
        }
        albedo.rgb *= 1. + wear * tint;
        albedo.a += wear * roughness;
        atlas.xy *= 1. + wear * relief;
    }
    if (weight > 0.) {
        vec3 coord = vec3(uv * tiling, layer);
        // Sem fract: o sampler repete e os gradientes não saltam na borda.
        vec4 grainBase = textureGrad(colorMap, coord, dx, dy);
        vec3 grainNormal = textureGrad(normalMap, coord, dx, dy).rgb;
        const float neutralByte = 128. / 255.;
        const float neutralLinear = .2158605; // sRGB byte 128 convertido pelo sampler.
        albedo.rgb *= 1. + (.65 * weight) * (grainBase.rgb / neutralLinear - 1.);
        albedo.a += (.60 * weight) * (grainBase.a - neutralByte);
        // Soma de derivadas sem assumir que a normal do atlas seja plana.
        vec2 slope = (2. * (grainNormal.xy - neutralByte)) / max(2. * grainNormal.z - 1., .1);
        atlas.xy += (weight * atlas.z) * slope;
    }
    albedo.a = clamp(albedo.a, 0., 1.);
    detail.rgb = .5 + .5 * normalize(atlas);
}
