#include "light.slang"
#include "fog.slang"
[[vk::binding(5)]] Sampler2D<float4> radiance;
[[vk::binding(6)]] Sampler2D<float4> surfaces;
[[vk::binding(7)]] Sampler2D<float4> pigments;
[[vk::binding(8)]] Sampler2D<float4> depthMap;
[[vk::binding(11)]] SamplerCube<float4> roomProbe;
#include "valley.slang"
#ifdef RAYS
[[vk::binding(3,1)]] Sampler2D<float4> rayMap; // De rays.comp.slang: radiância e quanto ela vale sobre a sonda.
#endif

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

#ifndef RAYS
// Travessia em espaço de tela; interromper no primeiro cruzamento para não
// refletir através do primeiro plano. O peso cai nas bordas e em superfícies ásperas.
float4 trace(float3 origin, float3 ray, float noise) {
    float4 a = projectWorld(origin);
    float4 b = mul(frame.localVP, float4(ray,0.));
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
            float3 light = radiance.SampleLevel(uv,0.).rgb;
            if (frame.debug.x == 0) light = weatherFogAlong(light,origin,origin + dist * ray);
            return float4(light,fade * smoothstep(0.,.32,-dot(ray,hitN)));
        }
        last = dist;
    }
    return float4(0.);
}
#endif

#ifdef RAYS
#define RAY_HIT ,rayMap.SampleLevel(uv,0.)
#else
#define RAY_HIT
#endif

float3 reflection(float3 p, float3 n, float3 V, float3 f0, float rough, float metal, float2 noise
#ifdef RAYS
                  , float4 hit
#endif
                  ) {
    float3 r = reflect(-V,n);
    float3 reflected = roomReflection(p,r,rough);
    if (frame.probeExtent.x == 0.) reflected = climateReflection(reflected,r,rough);
    reflected *= skyReflectionScale(n,rough,metal);
#ifdef RAYS
    reflected = lerp(reflected,hit.rgb,hit.a);
#else
    if (rough < .57) {
        float3 u = normalize(cross(abs(r.y) > .95 ? float3(1,0,0) : float3(0,1,0),r));
        float3 ray = normalize(r + .52 * rough * rough * (u*noise.x + cross(r,u)*noise.y));
        float4 hit = trace(p + n*.018,ray,noise.x*.5);
        reflected = lerp(reflected,hit.rgb,hit.a * (1. - smoothstep(.25,.57,rough)));
    }
#endif
    float grazing = pow(1. - clamp(dot(n,V),0.,1.),5.);
    return reflected * lerp(f0,max(f0,float3(1.-rough)),grazing) * (1. - .94*rough*rough);
}

float3 weatherBeyond(float3 light, float2 uv, float z) {
    if (frame.debug.x != 0 || weatherFogRate() <= 0.) return light;
    if (z > 0. && linearDepth(z) <= fogFar) return light;
    if (z <= 0. && frame.exterior.x <= 0.) return light;
    float3 start = positionAt(uv,frame.projection.x + frame.projection.y / fogFar);
    if (z > 0.) return weatherFogAlong(light,start,positionAt(uv,z));
    float3 offset = start - frame.eyeExposure.xyz;
    float depth = length(offset);
    float3 dir = offset / depth;
    float tail = min(300.,max(0.,frame.exterior.x - depth)) * (1. - smoothstep(.05,.35,dir.y));
    return weatherFogAlong(light,start,start + tail * dir);
}

float3 glassAir(float3 light, float2 uv, float back, float4 front) {
    if (frame.effects.w <= 0.) return light;
    light = weatherBeyond(light,uv,back);
    float4 behind = airAt(uv,back <= 0. ? fogFar : linearDepth(back));
    return (light * min(behind.a,front.a) + max(behind.rgb - front.rgb,0.)) / max(front.a,1e-5);
}

float3 glassSky(float2 uv, float film) {
    float3 eye = frame.eyeExposure.xyz;
    float2 projected = valleyUV(normalize(positionAt(uv,0.) - eye),eye);
    float2 dx = valleyUV(normalize(positionAt(uv + float2(1. / frame.screen.x,0.),0.) - eye),eye) - projected;
    float2 dy = valleyUV(normalize(positionAt(uv + float2(0.,1. / frame.screen.y),0.) - eye),eye) - projected;
    dx.x -= round(dx.x);
    dy.x -= round(dy.x);
    return landscape(projected,dx,dy,film);
}

// Para onde o vidro aponta sem as gotas: a inclinação da própria profundidade, já que a porta do veículo e o para-brisa
// não seguem os eixos do mundo. De cada lado vale o vizinho mais próximo, que ainda é vidro junto da moldura.
float3 paneNormal(int2 pixel, float z, float3 p, float3 n) {
    int2 limit = int2(frame.screen.xy) - 1;
    float3 along[2];
    for (int i = 0; i < 2; ++i) {
        int2 side = i == 0 ? int2(1,0) : int2(0,1);
        float before = depthMap.Load(int3(max(pixel - side,int2(0)),0)).r;
        float after = depthMap.Load(int3(min(pixel + side,limit),0)).r;
        bool back = pixel[i] == limit[i] || (pixel[i] > 0 && abs(before - z) < abs(after - z));
        float2 uv = (float2(back ? pixel - side : pixel + side) + .5) / frame.screen.xy;
        along[i] = back ? p - positionAt(uv,before) : positionAt(uv,after) - p;
    }
    float3 pane = normalize(cross(along[0],along[1]));
    return dot(pane,n) < 0. ? -pane : pane;
}

float3 glassBackground(float2 q, float z, float film) {
    float4 depths = opaqueMap.GatherRed(q);
    float4 front = frame.effects.w > 0. ? airAt(q,linearDepth(z)) : float4(0.,0.,0.,1.);
    if (all(depths > 0.))
        return glassAir(radiance.SampleLevel(q,0.).rgb,q,opaqueMap.SampleLevel(q,0.).r,front);
    float3 sky = glassAir(glassSky(q,film),q,0.,front);
    if (all(depths <= 0.)) return sky;

    float2 pixel = q * frame.screen.xy - .5;
    float2 f = frac(pixel);
    float4 weights = float4((1. - f.x) * f.y,f.x * f.y,f.x * (1. - f.y),(1. - f.x) * (1. - f.y));
    int2 offsets[4] = {int2(0,1),int2(1,1),int2(1,0),int2(0,0)};
    int2 base = int2(floor(pixel));
    int2 limit = int2(frame.screen.xy) - 1;
    float3 result = float3(0.);
    for (int i = 0; i < 4; ++i) {
        if (weights[i] <= 0.) continue;
        float3 sample = sky;
        if (depths[i] > 0.) {
            int2 texel = clamp(base + offsets[i],int2(0),limit);
            float2 center = (float2(texel) + .5) / frame.screen.xy;
            sample = glassAir(radiance.Load(int3(texel,0)).rgb,center,depths[i],front);
        }
        result += weights[i] * sample;
    }
    return result;
}

[shader("fragment")]
float4 main(float4 position : SV_Position) : SV_Target0 {
    float2 uv = position.xy / frame.screen.xy;
    float z = depthMap.Sample(uv).r;
    int mode = frame.debug.x;
    if (z <= 0.) {
        if (mode != 0) {
            return float4(0.,0.,0.,1.);
        }
        float3 eye = frame.eyeExposure.xyz;
        float3 sky = outside(valleyUV(normalize(positionAt(uv,z)-eye),eye),0.);
        sky = weatherBeyond(sky,uv,0.);
        // O halo das luzes da rua também aparece contra o céu.
        if (frame.effects.w > 0.) {
            float4 air = airAt(uv,fogFar);
            sky = sky * air.a + air.rgb;
        }
        return float4(sky,1.);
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
            float3 reflected = frame.effects.z > 0. ? reflection(p,n,V,float3(.04),surface.a,0.,float2(0.) RAY_HIT) : float3(0.);
            return float4(reflected,1.);
        }
        // A radiância opaca permanece atrás do vidro. Distorcer a vista
        // renderizada do terreno; o panorama só preenche o fundo sem geometria.
        float film = clamp((surface.a - .055) / .46,0.,1.);
        float4 clip = projectWorld(p + .06 * (n - paneNormal(int2(position.xy),z,p,n)));
        // Junto da borda, a gota espelha a imagem em vez de repetir a última linha.
        float2 q = saturate(1. - abs(1. - abs(.5 + .5 * clip.xy / clip.w)));
        if (depthMap.SampleLevel(q,0.).r > z + min(.0002,.02*z)) q = uv;
        light = glassBackground(q,z,film);
        float3 sky = skyLight();
        light = lerp(light,sky*.35,.33*film) + pigment.a * (.38 * sky + float3(.045,.066,.095));
        float fresnel = .04 + .96 * pow(1. - clamp(dot(n,V),0.,1.),5.);
        light *= (1. - fresnel) * float3(.95,1.,.98);
        if (frame.effects.z > 0.) light += reflection(p,n,V,float3(.04),surface.a,0.,float2(0.) RAY_HIT);
        if (frame.effects.w > 0.) {
            float4 air = airAt(uv,linearDepth(z));
            light = light * air.a + air.rgb;
        }
        return float4(light,1.);
    }
    float4 gather = float4(0.);
    if (frame.effects.y > 0. || (mode != 7 && frame.effects.x * frame.beam.w > 0.))
        gather = gatherLight(uv,p,n,linearDepth(z),seed);
    light += base * (1. - pigment.a) * torch * (1.7 * gather.rgb);
    float3 reflected = float3(0.);
    if (frame.effects.z > 0. && mode != 6) {
        float2 jitter = float2(seed,frac(seed*19.33)) * 2. - 1.;
        float2 far = horizonWeight(distance(p,frame.eyeExposure.xyz));
        reflected = reflection(p,n,V,lerp(float3(.04),base,pigment.a),surface.a,pigment.a,jitter RAY_HIT) * ((1. - far.x) * (1. - far.y));
#ifdef RAYS
        // Num espelho, o brilho direto é a imagem da lâmpada, que o raio já traz.
        light *= 1. - smoothstep(.4,.8,pigment.a) * rayMap.SampleLevel(uv,0.).a * (1. - smoothstep(.06,.16,surface.a));
#endif
        light += reflected;
    }
    if (mode == 7) light = reflected;
    if (frame.effects.y > 0.) light *= max(.46,1. - 1.42 * gather.a);
    if (mode == 0 && frame.effects.w > 0.) {
        light = weatherBeyond(light,uv,z);
        float4 air = airAt(uv,linearDepth(z));
        light = light * air.a + air.rgb;
    }
    return float4(light,1.);
}
