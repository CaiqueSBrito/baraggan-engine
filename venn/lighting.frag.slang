#include "light.slang"
[[vk::binding(2)]] Sampler2DShadow sunMap;
[[vk::binding(4)]] Sampler2DShadow beamMap;
[[vk::binding(5)]] Sampler2D<float4> radiance;
[[vk::binding(6)]] Sampler2D<float4> surfaces;
[[vk::binding(7)]] Sampler2D<float4> pigments;
[[vk::binding(8)]] Sampler2D<float4> depthMap;
[[vk::binding(11)]] SamplerCube<float4> roomProbe;
[[vk::binding(18)]] Sampler2DArray<float4> panoramaMap;

float2 valleyUV(float3 ray, float3 eye) {
    // O raio sai do olho; o azimute zero do bake olha para -Z.
    float horizontal = length(ray.xz);
    float slope = ray.y / max(horizontal,1e-4);
    // Uma casca contínua aproxima o casario e o chão sem mover o céu.
    // O vale não tem mapa de profundidade: entre copas e serras a distância é estimada.
    float nearWeight = 1. - smoothstep(-.025,.065,slope);
    float inverseRadius = lerp(1./72.,1./23.,smoothstep(.002,.10,-slope)) * nearWeight;
    float3 origin = float3(2.5,1.54,6.5);
    float3 point = ray + (horizontal * inverseRadius) * (eye - origin);
    return float2(.5 + atan2(point.x,-point.z) / 6.2831853,
                clamp(.5 - atan2(point.y,length(point.xz)) / radians(105.),.001,.999));
}

float3 outside(float2 uv, float film) {
    // Derivadas de U na menor distância circular, inclusive na emenda do atan.
    float2 dx = ddx(uv), dy = ddy(uv);
    dx.x -= round(dx.x);
    dy.x -= round(dy.x);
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
    float3 valley = day * (2.6 * frame.daylight.x);
    if (frame.daylight.y > 0.)
        valley += panoramaMap.SampleGrad(float3(uv,1.),dx,dy).rgb * (1.5 * frame.daylight.y);
    if (frame.daylight.z > 0.)
        valley += panoramaMap.SampleGrad(float3(uv,2.),dx,dy).rgb * (.72 * frame.daylight.z);
    valley *= lerp(float3(1.),float3(.32,.44,.57),frame.weather.x);
    valley += day * float3(2.4,3.9,6.) * frame.daylight.w;
    return scaleSky(valley);
}

// Só a lanterna precisa de transporte difuso em tela; as fontes fixas já
// chegam com três rebatidas e não devem contribuir uma segunda vez.
// A orientação muda com a fase do TAA; sem histórico a distribuição é fixa.
float4 gatherLight(float2 uv, float3 p, float3 n, float depth, float noise) {
    float angle = noise * 6.2831853;
    float2 dir = float2(cos(angle), sin(angle));
    float2 radius = min(.46, .72 / depth) * float2(frame.screen.y / frame.screen.x, 1.);
    float3 bounce = float3(0.);
    float blocked = 0.;
    int count = frame.meter.w > 0. ? 8 : 16;
    bool dynamicBounce = frame.beam.w > 0. && frame.effects.x > 0.;
    for (int i=0; i<count; ++i) {
        float t = (float(i) + .5) / float(count);
        float2 sampleUV = uv + dir * radius * (.016 + t*t);
        dir = rotateDisk(dir);
        if (any(clamp(sampleUV,0.,1.) != sampleUV)) continue;
        float z = depthMap.SampleLevel(sampleUV,0.).r;
        float3 delta = positionAt(sampleUV,z) - p;
        float d2 = max(1e-6,dot(delta,delta));
        float3 ray = delta * rsqrt(d2);
        float cosine = max(dot(n,ray) - .095,0.);
        blocked += cosine * max(0.,1. - d2 * 6.25);
        if (dynamicBounce && cosine > 0. && d2 < .81) {
            float3 other = surfaces.SampleLevel(sampleUV,0.).rgb;
            float transfer = cosine * max(0.,dot(-ray,decodeNormal(other.xy))) * (1. - d2 / .81);
            if (other.z != 0. && transfer != 0.) {
                float3 albedo = pigments.SampleLevel(sampleUV,0.).rgb;
                bounce += albedo * albedo * (4. * other.z * other.z * transfer);
            }
        }
    }
    return float4(bounce,blocked) / float(count);
}

// Projetar no volume do ambiente atual; a céu aberto usar a direção.
float3 roomReflection(float3 p, float3 ray, float rough) {
    float3 halfSize = frame.probeExtent.xyz;
    if (halfSize.x == 0.) return roomProbe.SampleLevel(ray,rough * 7.).rgb;
    float3 local = clamp(p - frame.probeCenter.xyz,-halfSize,halfSize);
    float3 side = select(ray >= 0.,halfSize,-halfSize);
    float3 distances = abs(side - local) / max(abs(ray),float3(1e-6));
    float d = min(distances.x,min(distances.y,distances.z));
    return roomProbe.SampleLevel(local + d * ray,rough * 7.).rgb;
}

// Travessia em espaço de tela; interromper no primeiro cruzamento para não
// refletir através do primeiro plano. O peso cai nas bordas e em superfícies ásperas.
float4 trace(float3 origin, float3 ray, float noise) {
    float4 a = mul(frame.viewProjection, float4(origin,1.));
    float4 b = mul(frame.viewProjection, float4(ray,0.));
    float last = 0.;
    for (int i=1; i<=13; ++i) {
        float t = float(i) + noise;
        float dist = .022 + .025*t*t;
        float4 clip = a + b*dist;
        float2 uv = .5 + .5 * clip.xy / clip.w;
        if (clip.w <= 0. || any(clamp(uv,0.,1.) != uv)) break;
        float gap = clip.w - linearDepth(depthMap.SampleLevel(uv,0.).r);
        if (gap >= 0.) {
            if (gap > .055 + (dist - last) * abs(b.w)) break;
            for (int j=0; j<4; ++j) {
                float mid = .5 * (last + dist);
                float4 c = a + b*mid;
                float2 q = .5 + .5*c.xy/c.w;
                if (c.w < linearDepth(depthMap.SampleLevel(q,0.).r)) last = mid;
                else { dist = mid; uv = q; }
            }
            float2 edge = min(uv,1.-uv);
            float fade = smoothstep(0.,.09,min(edge.x,edge.y)) * smoothstep(.03,.13,dist);
            float3 hitN = decodeNormal(surfaces.SampleLevel(uv,0.).xy);
            return float4(radiance.SampleLevel(uv,0.).rgb,fade * smoothstep(0.,.32,-dot(ray,hitN)));
        }
        last = dist;
    }
    return float4(0.);
}

float3 reflection(float3 p, float3 n, float3 V, float3 f0, float rough, float2 noise) {
    float3 r = reflect(-V,n);
    float3 reflected = roomReflection(p,r,rough);
    if (rough < .57) {
        float3 u = normalize(cross(abs(r.y) > .95 ? float3(1,0,0) : float3(0,1,0),r));
        float3 ray = normalize(r + .52 * rough * rough * (u*noise.x + cross(r,u)*noise.y));
        float4 hit = trace(p + n*.018,ray,noise.x*.5);
        reflected = lerp(reflected,hit.rgb,hit.a * (1. - smoothstep(.25,.57,rough)));
    }
    float grazing = pow(1. - clamp(dot(n,V),0.,1.),5.);
    return reflected * lerp(f0,max(f0,float3(1.-rough)),grazing) * (1. - .94*rough*rough);
}

float3 atmosphere(float3 p, float3 V, float noise, float3 light) {
    float3 eye = frame.eyeExposure.xyz;
    float distanceToEye = length(p-eye);
    float fog = 1. - exp(-.0075 * distanceToEye);
    float3 mist = lerp(light,skyLight()*float3(.013,.018,.020),fog);
    // O mapa ortográfico inclui caixilhos, cortinas e móveis. Interpolar em
    // espaço de sombra evita reprojetar cada amostra ao longo do raio.
    if (frame.sun.w > 0.) {
        float3 origin = sunCoord(eye);
        int count = frame.meter.w > 0. ? 8 : 16;
        float3 stepUV = (sunCoord(p) - origin) / float(count);
        float clear = 0.;
        for (int i=0; i<count; ++i) {
            float3 coord = origin + (float(i)+noise)*stepUV;
            clear += sunMap.SampleCmpLevelZero(coord.xy,coord.z);
        }
        // A luz rasante percorre mais ar na sala. Manter o contraluz sem
        // transformar a sombra do caixilho em uma faixa opaca no entardecer.
        float phase = .0045 + .020*pow(max(0.,dot(-V,frame.sun.xyz)),4.);
        mist += directLight() * (phase * clear * distanceToEye / float(count));
    }
    // Integral analítica da dispersão ao longo do raio, limitada pela primeira superfície.
    float4 lamp = effectiveLamp();
    float3 d = lamp.xyz - eye;
    float along = dot(d,-V);
    float h = sqrt(max(.09,.09 + dot(d,d) - along*along));
    float haze = (atan((distanceToEye-along)/h) + atan(along/h)) / h;
    mist += tungsten * (.0018 * lamp.w * haze);
    if (frame.beam.w > 0.) {
        float scattering = 0.;
        int count = frame.meter.w > 0. ? 6 : 10;
        float stepLength = min(9.,distanceToEye) / float(count);
        float4 start = mul(frame.flashVP, float4(eye,1.));
        float4 stepClip = mul(frame.flashVP, float4(-V*stepLength,0.));
        for (int i=0; i<count; ++i) {
            float4 c = start + (float(i)+noise)*stepClip;
            if (c.z <= 0.) continue;
            float3 q = c.xyz / c.w;
            float cone = 1. - smoothstep(.12,1.,dot(q.xy,q.xy));
            if (cone == 0.) continue;
            float visibility = frame.sun.w == 0. ? 1. : beamMap.SampleCmpLevelZero(q.xy*.5+.5,q.z);
            scattering += visibility * cone / (1. + c.w*c.w);
        }
        mist += float3(.011,.016,.021) * scattering * stepLength;
    }
    return mist;
}

[shader("fragment")]
float4 main(float4 position : SV_Position) : SV_Target0 {
    float2 uv = position.xy / frame.screen.xy;
    float z = depthMap.Sample(uv).r;
    int mode = frame.debug.x;
    if (z >= 1.) {
        if (mode != 0) {
            return float4(0.,0.,0.,1.);
        }
        float3 eye = frame.eyeExposure.xyz;
        return float4(outside(valleyUV(normalize(positionAt(uv,z)-eye),eye),0.),1.);
    }
    if (mode == 4) { return float4(float3(1. / (1. + .30 * linearDepth(z))),1.); }
    float4 surface = surfaces.Sample(uv);
    if (mode == 3) { return float4(float3(surface.a),1.); }
    if (mode == 1) { return float4(.5 + .5*decodeNormal(surface.xy),1.); }
    float4 pigment = pigments.Sample(uv);
    bool glass = all(pigment.rgb == 0.);
    if (mode == 5 || mode == 10 || (mode == 6 && glass)) {
        float3 value = glass ? (mode == 10 ? surface.rgb : float3(0.)) : radiance.Sample(uv).rgb;
        return float4(value,1.);
    }
    if (mode == 11 || mode == 12) {
        return float4(float3(.10 + .21 * luminance(pigment.rgb)),1.);
    }
    float3 base = pigment.rgb * pigment.rgb;
    if (mode == 2) {
        return float4(toSrgb(base),1.);
    }
    float3 p = positionAt(uv,z);
    float3 n = decodeNormal(surface.xy);
    float3 V = normalize(frame.eyeExposure.xyz - p);
    if (mode == 9) {
        float3 tint = glass ? float3(.13,.57,.95) : float3(.10,.82,.29);
        return float4(tint * (.28 + .72 * abs(dot(n,V))),1.);
    }
    float3 light = mode == 7 ? float3(0.) : radiance.Sample(uv).rgb;
    float seed = frac(52.982 * frac(dot(position.xy,float2(.06711056,.00583715))) + frame.screen.z*.618034);
    if (glass) {
        if (mode == 7) {
            float3 reflected = frame.effects.z > 0. ? reflection(p,n,V,float3(.04),surface.a,float2(0.)) : float3(0.);
            return float4(reflected,1.);
        }
        // A radiância opaca permanece atrás do vidro. Distorcer a vista
        // renderizada do terreno; o panorama só preenche o fundo sem geometria.
        float film = clamp((surface.a - .055) / .46,0.,1.);
        float3 axis = abs(n.x) > abs(n.z) ? float3(sign(n.x),0,0) : float3(0,0,sign(n.z));
        float4 clip = mul(frame.viewProjection, float4(p + .06 * (n-axis),1.));
        float2 q = clamp(.5 + .5 * clip.xy / clip.w,float2(0.),float2(1.));
        if (depthMap.SampleLevel(q,0.).r < z - .0002) q = uv;
        light = radiance.SampleLevel(q,0.).rgb;
        if (all(light == 0.)) {
            float3 eye = frame.eyeExposure.xyz;
            light = outside(valleyUV(normalize(positionAt(q,1.)-eye),eye),film);
        }
        float3 sky = skyLight();
        light = lerp(light,sky*.35,.33*film) + pigment.a * (.38 * sky + float3(.045,.066,.095));
        float fresnel = .04 + .96 * pow(1. - clamp(dot(n,V),0.,1.),5.);
        light *= (1. - fresnel) * float3(.95,1.,.98);
        if (frame.effects.z > 0.) light += reflection(p,n,V,float3(.04),surface.a,float2(0.));
        if (frame.effects.w > 0.) light = atmosphere(p,V,seed,light);
        return float4(light,1.);
    }
    float4 gather = float4(0.);
    if (frame.effects.y > 0. || (mode != 7 && frame.effects.x * frame.beam.w > 0.))
        gather = gatherLight(uv,p,n,linearDepth(z),seed);
    light += base * (1. - pigment.a) * float3(.87,.935,1.) * (1.7 * gather.rgb);
    float3 reflected = float3(0.);
    if (frame.effects.z > 0. && mode != 6) {
        float2 jitter = float2(seed,frac(seed*19.33)) * 2. - 1.;
        reflected = reflection(p,n,V,lerp(float3(.04),base,pigment.a),surface.a,jitter);
        light += reflected;
    }
    if (mode == 7) light = reflected;
    if (frame.effects.y > 0.) light *= max(.46,1. - 1.42 * gather.a);
    if (mode == 0 && frame.effects.w > 0.) light = atmosphere(p,V,seed,light);
    return float4(light,1.);
}
