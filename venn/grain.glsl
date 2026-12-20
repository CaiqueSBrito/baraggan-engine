// Chamar para todos os fragmentos antes de qualquer ramo/retorno por material.
// layer é a camada de microssuperfície (4/5/6), não a camada original do atlas.
void refine(inout vec4 albedo, inout vec4 detail, vec2 uv, float layer, float distanceToEye) {
    vec2 dx = dFdx(uv), dy = dFdy(uv);
    if ((layer != 4. && layer != 5. && layer != 6.) || distanceToEye >= 1.65)
        return;

    // Madeira/reboco em metros: ladrilho de 12,5 cm. No atlas têxtil o relevo
    // é subfio, mais fino que a trama já gravada no material.
    float tiling = layer == 6. ? 18. : 8.;
    dx *= tiling;
    dy *= tiling;

    float footprint = sqrt(max(dot(dx, dx), dot(dy, dy)));
    float weight = (1. - smoothstep(.55, 1.65, distanceToEye))
                 * (1. - smoothstep(.003, .010, footprint));
    if (weight <= 0.)
        return;
    vec3 coord = vec3(uv * tiling, layer);
    // Sem fract: o sampler repete e os gradientes não saltam na borda.
    vec4 grainBase = textureGrad(colorMap, coord, dx, dy);
    vec3 grainNormal = textureGrad(normalMap, coord, dx, dy).rgb;
    const float neutralByte = 128. / 255.;
    const float neutralLinear = .2158605; // sRGB byte 128 convertido pelo sampler.
    albedo.rgb *= 1. + (.65 * weight) * (grainBase.rgb / neutralLinear - 1.);
    albedo.a = clamp(albedo.a + (.60 * weight) * (grainBase.a - neutralByte), 0., 1.);

    // Soma de derivadas sem assumir que a normal do atlas seja plana.
    vec3 atlas = 2. * detail.rgb - 1.;
    vec2 slope = (2. * (grainNormal.xy - neutralByte)) / max(2. * grainNormal.z - 1., .1);
    atlas.xy += (weight * atlas.z) * slope;
    detail.rgb = .5 + .5 * normalize(atlas);
}
