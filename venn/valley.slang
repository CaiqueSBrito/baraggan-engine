// Panorama do vale, ao fundo de tudo.
[[vk::binding(18)]] Sampler2DArray<float4> panoramaMap;

float2 valleyUV(float3 ray, float3 eye) {
    // O raio sai do olho; o azimute zero do bake olha para -Z.
    float horizontal = length(ray.xz);
    float slope = ray.y / max(horizontal,1e-4);
    // Uma casca contínua aproxima o casario e o chão sem mover o céu.
    // O vale não tem mapa de profundidade: entre copas e serras a distância é estimada.
    float nearWeight = 1. - smoothstep(-.025,.065,slope);
    float inverseRadius = lerp(1./72.,1./23.,smoothstep(.002,.10,-slope)) * nearWeight;
    // Com o bairro inteiro em volta, o vale começa depois dele: longe demais para ter paralaxe.
    if (frame.exterior.x > 0.) inverseRadius = 0.;
    float3 origin = float3(2.5,1.54,6.5);
    float3 point = ray + (horizontal * inverseRadius) * (eye - origin);
    return float2(.5 + atan2(point.x,-point.z) / 6.2831853,
                clamp(.5 - atan2(point.y,length(point.xz)) / radians(105.),.001,.999));
}

float3 valley(float2 uv, float2 dx, float2 dy, float film) {
    // O alfa segue a mesma projeção, mas não recebe o desfoque da película.
    float mask = panoramaMap.SampleGrad(float3(uv,0.),dx,dy).a;
    float phase = 3.1 * frame.air.x + (13. * 6.2831853) * uv.x + 33. * uv.y;
    float sway = frame.air.w + (.05 + .22 * frame.weather.x) * sin(phase);
    uv += mask * float2(-.0011 * sway,.0008 * abs(sway));
    float blur = exp2(1.85 * film);
    dx *= blur;
    dy *= blur;
    float3 day = float3(0.);
    if (frame.daylight.x > 0. || frame.daylight.w > 0.)
        day = panoramaMap.SampleGrad(float3(uv,0.),dx,dy).rgb;
    float3 light = day * (2.6 * frame.daylight.x);
    if (frame.daylight.y > 0.)
        light += panoramaMap.SampleGrad(float3(uv,1.),dx,dy).rgb * (1.5 * frame.daylight.y);
    if (frame.daylight.z > 0.)
        light += panoramaMap.SampleGrad(float3(uv,2.),dx,dy).rgb * (.72 * frame.daylight.z);
    light *= lerp(float3(1.),float3(.32,.44,.57),frame.weather.x);
    light += day * float3(2.4,3.9,6.) * frame.daylight.w;
    return scaleSky(light);
}

float3 outside(float2 uv, float film) {
    // Derivadas de U na menor distância circular, inclusive na emenda do atan.
    float2 dx = ddx(uv), dy = ddy(uv);
    dx.x -= round(dx.x);
    dy.x -= round(dy.x);
    return valley(uv,dx,dy,film);
}

// A distância dissolve o bairro na paisagem: um véu do ar e, no fim do alcance, a própria vista do vale.
// X: quanto do véu; Y: quanto do vale.
float2 horizonWeight(float away) {
    float reach = frame.exterior.x;
    if (reach == 0. || away < 12.) return float2(0.);
    return float2(1. - exp(-frame.exterior.y * (1. + frame.weather.x) * (away - 12.)),smoothstep(.62*reach,.97*reach,away));
}
float3 horizon(float3 light, float3 world, float3 eye) {
    float2 weight = horizonWeight(distance(world,eye));
    if (weight.x <= 0.) return light;
    float2 uv = valleyUV(normalize(world - eye),eye);
    // O véu tem a cor do céu rente ao horizonte, sem o desenho das serras.
    light = lerp(light,valley(float2(uv.x,min(uv.y,.47)),float2(.25,0.),float2(0.,.03),0.),weight.x);
    return weight.y > 0. ? lerp(light,valley(uv,float2(0.),float2(0.),0.),weight.y) : light;
}
