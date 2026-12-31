// Panorama do vale, ao fundo de tudo.
[[vk::binding(18)]] Sampler2DArray<float4> panoramaMap;
[[vk::binding(41)]] Sampler2DArray<float4> climateSkyMap;
[[vk::binding(42)]] Sampler2DArray<float4> climateRadianceMap;

float climateCoverage(float4 slot, float altitude) {
    return smoothstep(slot.y,slot.y + radians(8.),altitude);
}

float3 climateSkySlot(float3 legacy, float2 uv, float2 dx, float2 dy, float altitude, int index) {
    float4 slot = frame.climateSlots[index];
    float coverage = climateCoverage(slot,altitude);
    if (coverage <= 0.) return legacy;
    float layer = index == 0 ? frame.climateState.x : frame.climateState.y;
    float3 sky = climateSkyMap.SampleGrad(float3(frac(uv.x + slot.x),uv.y,layer),dx,dy).rgb * slot.z;
    sky = scaleSky(sky) + scaleSky(frame.daylight.w * float3(2.15,3.25,5.1));
    return lerp(legacy,sky,coverage);
}

float3 climateSkySample(float3 legacy, float2 uv, float2 dx, float2 dy, out float coverage) {
    float altitude = (.5 - uv.y) * radians(105.);
    float vScale = altitude > radians(15.) ? 210. / 180. : 105. / 180.;
    altitude += max(0.,altitude - radians(15.));
    float2 e = float2(uv.x,.5 - altitude / 3.14159265);
    dx.y *= vScale;
    dy.y *= vScale;
    float weight = frame.climateState.z;
    if (weight <= 0.) {
        coverage = climateCoverage(frame.climateSlots[0],altitude);
        return climateSkySlot(legacy,e,dx,dy,altitude,0);
    }
    if (weight >= 1.) {
        coverage = climateCoverage(frame.climateSlots[1],altitude);
        return climateSkySlot(legacy,e,dx,dy,altitude,1);
    }
    float a = climateCoverage(frame.climateSlots[0],altitude);
    if (frame.climateState.x == frame.climateState.y &&
        all(frame.climateSlots[0] == frame.climateSlots[1])) {
        coverage = a;
        return climateSkySlot(legacy,e,dx,dy,altitude,0);
    }
    float b = climateCoverage(frame.climateSlots[1],altitude);
    coverage = lerp(a,b,weight);
    return lerp(climateSkySlot(legacy,e,dx,dy,altitude,0),
                climateSkySlot(legacy,e,dx,dy,altitude,1),weight);
}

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
    float elevation = atan2(point.y,length(point.xz));
    elevation -= .5 * max(0.,elevation - radians(15.));
    return float2(.5 + atan2(point.x,-point.z) / 6.2831853,
                clamp(.5 - elevation / radians(105.),.001,.999));
}

float3 valley(float2 uv, float2 dx, float2 dy, float film, bool useClimate = true, float3 tint = float3(1.)) {
    float2 skyUV = uv;
    // O alfa segue a mesma projeção, mas não recebe o desfoque da película.
    float mask = panoramaMap.SampleGrad(float3(uv,0.),dx,dy).a;
    float phase = 3.1 * frame.air.x + (13. * 6.2831853) * uv.x + 33. * uv.y;
    float sway = frame.air.w + (.05 + .22 * frame.weather.x) * sin(phase);
    uv += mask * float2(-.0011 * sway,.0008 * abs(sway));
    float blur = exp2(1.85 * film);
    float2 skyDx = dx, skyDy = dy;
    skyDx.x -= round(skyDx.x);
    skyDy.x -= round(skyDy.x);
    skyDx *= blur;
    skyDy *= blur;
    dx *= blur;
    dy *= blur;
    float3 day = float3(0.);
    if (frame.daylight.x > 0. || frame.daylight.w > 0.)
        day = panoramaMap.SampleGrad(float3(uv,0.),dx,dy).rgb;
    // Recupera radiância acima das serras sem aplicar a expansão ao casario.
    float altitude = (.5 - uv.y) * radians(105.);
    float skyWeight = smoothstep(radians(8.),radians(15.),altitude);
    float3 light = day * frame.daylight.x * lerp(float3(2.6),1.65 / max(.12,1. - day),skyWeight);
    if (frame.daylight.y > 0.)
        light += panoramaMap.SampleGrad(float3(uv,1.),dx,dy).rgb * (1.5 * frame.daylight.y);
    if (frame.daylight.z > 0.)
        light += panoramaMap.SampleGrad(float3(uv,2.),dx,dy).rgb * (.72 * frame.daylight.z);
    light *= lerp(float3(1.),float3(.32,.44,.57),frame.weather.x);
    light += day * float3(2.4,3.9,6.) * frame.daylight.w;
    float3 result = scaleSky(light) * tint;
    float coverage = 0.;
    if (useClimate && frame.climateState.w > 0.)
        result = climateSkySample(result,skyUV,skyDx,skyDy,coverage);
    if (altitude > 0. && frame.daylight.z < 1.) {
        altitude += max(0.,altitude - radians(15.));
        float azimuth = (uv.x - .5) * 6.2831853;
        float3 ray = float3(sin(azimuth)*cos(altitude),sin(altitude),-cos(azimuth)*cos(altitude));
        float chord = length(ray - frame.sun.xyz);
        float radius = max(length(dx),length(dy)) * 2.;
        float disk = 1. - smoothstep(.0035,.0058 + min(radius,.004),chord);
        result += directLight() * (disk * 7. + .34 * exp(-chord * 24.)) *
                  (1. - frame.daylight.z) * (1. - frame.weather.x) * (1. - saturate(radius * 12.)) *
                  lerp(tint,float3(1.),coverage);
    }
    return result;
}

float hazeRate() {
    return frame.exterior.y * (1. + frame.weather.x) * frame.finish.haze.w;
}
// O véu tem a cor do céu rente ao horizonte, sem o desenho das serras.
float3 veil(float2 uv, bool useClimate = true) {
    float3 tint = frame.finish.haze.rgb * lerp(float3(1.),sqrt(frame.finish.dusk.rgb),frame.daylight.y);
    return valley(float2(uv.x,min(uv.y,.47)),float2(.25,0.),float2(0.,.03),0.,useClimate,tint);
}
// O vale como se vê: com o tom do entardecer e, no bairro com neblina, encoberto por ela.
float3 landscape(float2 uv, float2 dx, float2 dy, float film, bool useClimate = true) {
    float3 light = valley(uv,dx,dy,film,useClimate,lerp(float3(1.),frame.finish.dusk.rgb,frame.daylight.y));
    if (frame.exterior.x == 0. || frame.finish.haze.w <= 1.) return light;
    // A camada acompanha a altura dos telhados: fecha o horizonte sem cobrir a cor do céu.
    float slope = tan(max(.5 - uv.y,0.) * radians(105.));
    float path = min(frame.exterior.x,8. / max(slope,.001));
    return lerp(light,veil(uv,useClimate),1. - exp(-hazeRate() * max(path - frame.finish.air.x,0.)));
}

float3 outside(float2 uv, float film) {
    // Derivadas de U na menor distância circular, inclusive na emenda do atan.
    float2 dx = ddx(uv), dy = ddy(uv);
    dx.x -= round(dx.x);
    dy.x -= round(dy.x);
    return landscape(uv,dx,dy,film);
}

float3 climateReflectionSlot(float3 legacy, float2 uv, float altitude, float lod, int index) {
    float4 slot = frame.climateSlots[index];
    float coverage = climateCoverage(slot,altitude);
    if (coverage <= 0.) return legacy;
    float layer = index == 0 ? frame.climateState.x : frame.climateState.y;
    float3 radiance = climateRadianceMap.SampleLevel(float3(frac(uv.x + slot.x),uv.y,layer),lod).rgb;
    return lerp(legacy,scaleSky(radiance * slot.w),coverage);
}

float3 climateReflection(float3 legacy, float3 ray, float rough) {
    if (frame.climateState.w == 0.) return legacy;
    float altitude = asin(clamp(ray.y,-1.,1.));
    float u = dot(ray.xz,ray.xz) < 1.e-8 ? .5 : .5 + atan2(ray.x,-ray.z) / 6.2831853;
    float2 uv = float2(u,.5 - altitude / 3.14159265);
    float lod = 11. * rough * rough;
    float weight = frame.climateState.z;
    if (weight <= 0.) return climateReflectionSlot(legacy,uv,altitude,lod,0);
    if (weight >= 1.) return climateReflectionSlot(legacy,uv,altitude,lod,1);
    if (frame.climateState.x == frame.climateState.y &&
        all(frame.climateSlots[0] == frame.climateSlots[1]))
        return climateReflectionSlot(legacy,uv,altitude,lod,0);
    return lerp(climateReflectionSlot(legacy,uv,altitude,lod,0),
                climateReflectionSlot(legacy,uv,altitude,lod,1),weight);
}

// Atenua só a sonda de céu sobre dielétricos horizontais lisos ao ar livre; não escurece reflexos de objetos.
float skyReflectionScale(float3 n, float rough, float metal) {
    float open = frame.exterior.x > 0. ? saturate(frame.exterior.w) : 0.;
    return 1. - .65 * open * smoothstep(.93,.995,n.y) * (1. - smoothstep(.16,.32,rough))
              * (1. - smoothstep(.04,.20,metal));
}

// A distância dissolve o bairro na paisagem: um véu do ar e, no fim do alcance, a própria vista do vale.
// X: quanto do véu; Y: quanto do vale.
float2 horizonWeight(float away) {
    float reach = frame.exterior.x;
    float start = frame.finish.air.x;
    if (reach == 0. || away < start) return float2(0.);
    return float2(1. - exp(-hazeRate() * (away - start)),smoothstep(.62*reach,.97*reach,away));
}
float3 horizon(float3 light, float3 world, float3 eye) {
    float2 weight = horizonWeight(distance(world,eye));
    if (weight.x <= 0.) return light;
    float2 uv = valleyUV(normalize(world - eye),eye);
    light = lerp(light,veil(uv),weight.x);
    // Com catálogo de clima, a superfície real se dissolve pelo ar; a pintura pertence ao fundo.
    if (frame.climateState.w > 0.) return light;
    return weight.y > 0. ? lerp(light,landscape(uv,float2(0.),float2(0.),0.),weight.y) : light;
}
