#version 450
#extension GL_GOOGLE_include_directive : require
#include "light.glsl"
layout(binding = 2) uniform sampler2DShadow sunMap;
layout(binding = 4) uniform sampler2DShadow beamMap;
layout(binding = 5) uniform sampler2D radiance;
layout(binding = 6) uniform sampler2D surfaces;
layout(binding = 7) uniform sampler2D pigments;
layout(binding = 8) uniform sampler2D depthMap;
layout(binding = 11) uniform samplerCube roomProbe;
layout(binding = 18) uniform sampler2DArray panoramaMap;
layout(location = 0) out vec4 lit;

vec2 valleyUV(vec3 ray, vec3 eye) {
    // O raio sai do olho; o azimute zero do bake olha para -Z.
    float horizontal = length(ray.xz);
    float slope = ray.y / max(horizontal,1e-4);
    // Uma casca contínua aproxima o casario e o chão sem mover o céu.
    // O vale não tem mapa de profundidade: entre copas e serras a distância é estimada.
    float nearWeight = 1. - smoothstep(-.025,.065,slope);
    float inverseRadius = mix(1./72.,1./23.,smoothstep(.002,.10,-slope)) * nearWeight;
    vec3 origin = vec3(2.5,1.54,6.5);
    vec3 point = ray + (horizontal * inverseRadius) * (eye - origin);
    return vec2(.5 + atan(point.x,-point.z) / 6.2831853,
                clamp(.5 - atan(point.y,length(point.xz)) / radians(105.),.001,.999));
}

vec3 outside(vec2 uv, float film) {
    // Derivadas de U na menor distância circular, inclusive na emenda do atan.
    vec2 dx = dFdx(uv), dy = dFdy(uv);
    dx.x -= round(dx.x);
    dy.x -= round(dy.x);
    // O alfa segue a mesma projeção, mas não recebe o desfoque da película.
    float mask = textureGrad(panoramaMap,vec3(uv,0.),dx,dy).a;
    float phase = 3.1 * frame.air.x + (13. * 6.2831853) * uv.x + 33. * uv.y;
    float sway = frame.air.w + (.05 + .22 * frame.weather.x) * sin(phase);
    uv += mask * vec2(-.0011 * sway,.0008 * abs(sway));
    float blur = exp2(1.85 * film);
    dx *= blur;
    dy *= blur;
    vec3 day = vec3(0.);
    if (frame.daylight.x > 0. || frame.daylight.w > 0.)
        day = textureGrad(panoramaMap,vec3(uv,0.),dx,dy).rgb;
    vec3 valley = day * (2.6 * frame.daylight.x);
    if (frame.daylight.y > 0.)
        valley += textureGrad(panoramaMap,vec3(uv,1.),dx,dy).rgb * (1.5 * frame.daylight.y);
    if (frame.daylight.z > 0.)
        valley += textureGrad(panoramaMap,vec3(uv,2.),dx,dy).rgb * (.72 * frame.daylight.z);
    valley *= mix(vec3(1.),vec3(.32,.44,.57),frame.weather.x);
    valley += day * vec3(2.4,3.9,6.) * frame.daylight.w;
    return valley;
}

// Só a lanterna precisa de transporte difuso em tela; as fontes fixas já
// chegam com três rebatidas e não devem contribuir uma segunda vez.
// A orientação muda com a fase do TAA; sem histórico a distribuição é fixa.
vec4 gatherLight(vec2 uv, vec3 p, vec3 n, float depth, float noise) {
    float angle = noise * 6.2831853;
    vec2 dir = vec2(cos(angle), sin(angle));
    const mat2 turn = mat2(-.737369, .67549, -.67549, -.737369);
    vec2 radius = min(.46, .72 / depth) * vec2(frame.screen.y / frame.screen.x, 1.);
    vec3 bounce = vec3(0.);
    float blocked = 0.;
    int count = frame.meter.w > 0. ? 8 : 16;
    bool dynamicBounce = frame.beam.w > 0. && frame.effects.x > 0.;
    for (int i=0; i<count; ++i) {
        float t = (float(i) + .5) / float(count);
        vec2 sampleUV = uv + dir * radius * (.016 + t*t);
        dir = turn * dir;
        if (any(notEqual(clamp(sampleUV,0.,1.),sampleUV))) continue;
        float z = textureLod(depthMap,sampleUV,0.).r;
        vec3 delta = positionAt(sampleUV,z) - p;
        float d2 = max(1e-6,dot(delta,delta));
        vec3 ray = delta * inversesqrt(d2);
        float cosine = max(dot(n,ray) - .095,0.);
        blocked += cosine * max(0.,1. - d2 * 6.25);
        if (dynamicBounce && cosine > 0. && d2 < .81) {
            vec3 other = textureLod(surfaces,sampleUV,0.).rgb;
            float transfer = cosine * max(0.,dot(-ray,decodeNormal(other.xy))) * (1. - d2 / .81);
            vec3 albedo = textureLod(pigments,sampleUV,0.).rgb;
            bounce += albedo * albedo * (4. * other.z * other.z * transfer);
        }
    }
    return vec4(bounce,blocked) / float(count);
}

// Projetar no volume do ambiente atual; a céu aberto usar a direção.
vec3 roomReflection(vec3 p, vec3 ray, float rough) {
    vec3 halfSize = frame.probeExtent.xyz;
    if (halfSize.x == 0.) return textureLod(roomProbe,ray,rough * 7.).rgb;
    vec3 local = clamp(p - frame.probeCenter.xyz,-halfSize,halfSize);
    vec3 side = mix(-halfSize,halfSize,greaterThanEqual(ray,vec3(0.)));
    vec3 distances = abs(side - local) / max(abs(ray),vec3(1e-6));
    float d = min(distances.x,min(distances.y,distances.z));
    return textureLod(roomProbe,local + d * ray,rough * 7.).rgb;
}

// Travessia em espaço de tela; interromper no primeiro cruzamento para não
// refletir através do primeiro plano. O peso cai nas bordas e em superfícies ásperas.
vec4 trace(vec3 origin, vec3 ray, float noise) {
    vec4 a = frame.viewProjection * vec4(origin,1.);
    vec4 b = frame.viewProjection * vec4(ray,0.);
    float last = 0.;
    for (int i=1; i<=13; ++i) {
        float t = float(i) + noise;
        float dist = .022 + .025*t*t;
        vec4 clip = a + b*dist;
        vec2 uv = .5 + .5 * clip.xy / clip.w;
        if (clip.w <= 0. || any(notEqual(clamp(uv,0.,1.),uv))) break;
        float gap = clip.w - linearDepth(textureLod(depthMap,uv,0.).r);
        if (gap >= 0.) {
            if (gap > .055 + (dist - last) * abs(b.w)) break;
            for (int j=0; j<4; ++j) {
                float mid = .5 * (last + dist);
                vec4 c = a + b*mid;
                vec2 q = .5 + .5*c.xy/c.w;
                if (c.w < linearDepth(textureLod(depthMap,q,0.).r)) last = mid;
                else { dist = mid; uv = q; }
            }
            vec2 edge = min(uv,1.-uv);
            float fade = smoothstep(0.,.09,min(edge.x,edge.y)) * smoothstep(.03,.13,dist);
            vec3 hitN = decodeNormal(textureLod(surfaces,uv,0.).xy);
            return vec4(textureLod(radiance,uv,0.).rgb,fade * smoothstep(0.,.32,-dot(ray,hitN)));
        }
        last = dist;
    }
    return vec4(0.);
}

vec3 reflection(vec3 p, vec3 n, vec3 V, vec3 f0, float rough, vec2 noise) {
    vec3 r = reflect(-V,n);
    vec3 reflected = roomReflection(p,r,rough);
    if (rough < .57) {
        vec3 u = normalize(cross(abs(r.y) > .95 ? vec3(1,0,0) : vec3(0,1,0),r));
        vec3 ray = normalize(r + .52 * rough * rough * (u*noise.x + cross(r,u)*noise.y));
        vec4 hit = trace(p + n*.018,ray,noise.x*.5);
        reflected = mix(reflected,hit.rgb,hit.a * (1. - smoothstep(.25,.57,rough)));
    }
    float grazing = pow(1. - clamp(dot(n,V),0.,1.),5.);
    return reflected * mix(f0,max(f0,vec3(1.-rough)),grazing) * (1. - .94*rough*rough);
}

vec3 atmosphere(vec3 p, vec3 V, float noise, vec3 light) {
    vec3 eye = frame.eyeExposure.xyz;
    float distanceToEye = length(p-eye);
    float fog = 1. - exp(-.0075 * distanceToEye);
    vec3 mist = mix(light,skyLight()*vec3(.013,.018,.020),fog);
    // O mapa ortográfico inclui caixilhos, cortinas e móveis. Interpolar em
    // espaço de sombra evita reprojetar cada amostra ao longo do raio.
    if (frame.sun.w > 0.) {
        vec3 origin = sunCoord(eye);
        int count = frame.meter.w > 0. ? 8 : 16;
        vec3 stepUV = (sunCoord(p) - origin) / float(count);
        float clear = 0.;
        for (int i=0; i<count; ++i)
            clear += textureLod(sunMap,origin + (float(i)+noise)*stepUV,0.);
        // A luz rasante percorre mais ar na sala. Manter o contraluz sem
        // transformar a sombra do caixilho em uma faixa opaca no entardecer.
        float phase = .0045 + .020*pow(max(0.,dot(-V,frame.sun.xyz)),4.);
        mist += directLight() * (phase * clear * distanceToEye / float(count));
    }
    // Integral analítica da dispersão ao longo do raio, limitada pela primeira superfície.
    vec3 d = frame.lamp.xyz - eye;
    float along = dot(d,-V);
    float h = sqrt(max(.09,.09 + dot(d,d) - along*along));
    float haze = (atan((distanceToEye-along)/h) + atan(along/h)) / h;
    mist += tungsten * (.0018 * frame.lamp.w * haze);
    if (frame.beam.w > 0.) {
        float scattering = 0.;
        int count = frame.meter.w > 0. ? 6 : 10;
        float stepLength = min(9.,distanceToEye) / float(count);
        vec4 start = frame.flashVP * vec4(eye,1.);
        vec4 stepClip = frame.flashVP * vec4(-V*stepLength,0.);
        for (int i=0; i<count; ++i) {
            vec4 c = start + (float(i)+noise)*stepClip;
            if (c.z <= 0.) continue;
            vec3 q = c.xyz / c.w;
            float cone = 1. - smoothstep(.12,1.,dot(q.xy,q.xy));
            float visibility = frame.sun.w == 0. ? 1. : textureLod(beamMap,vec3(q.xy*.5+.5,q.z),0.);
            scattering += visibility * cone / (1. + c.w*c.w);
        }
        mist += vec3(.011,.016,.021) * scattering * stepLength;
    }
    return mist;
}

void main() {
    vec2 uv = gl_FragCoord.xy / frame.screen.xy;
    float z = texture(depthMap,uv).r;
    int mode = frame.debug.x;
    if (z >= 1.) {
        if (mode != 0) {
            lit = vec4(0.,0.,0.,1.);
            return;
        }
        vec3 eye = frame.eyeExposure.xyz;
        lit = vec4(outside(valleyUV(normalize(positionAt(uv,z)-eye),eye),0.),1.);
        return;
    }
    if (mode == 4) { lit = vec4(vec3(1. / (1. + .30 * linearDepth(z))),1.); return; }
    vec4 surface = texture(surfaces,uv);
    if (mode == 3) { lit = vec4(vec3(surface.a),1.); return; }
    if (mode == 1) { lit = vec4(.5 + .5*decodeNormal(surface.xy),1.); return; }
    vec4 pigment = texture(pigments,uv);
    bool glass = pigment.rgb == vec3(0.);
    if (mode == 5 || mode == 10 || (mode == 6 && glass)) {
        vec3 value = glass ? (mode == 10 ? surface.rgb : vec3(0.)) : texture(radiance,uv).rgb;
        lit = vec4(value,1.);
        return;
    }
    if (mode == 11 || mode == 12) {
        lit = vec4(vec3(.10 + .21 * luminance(pigment.rgb)),1.);
        return;
    }
    vec3 base = pigment.rgb * pigment.rgb;
    if (mode == 2) {
        vec3 srgb = mix(12.92 * base,1.055 * pow(base,vec3(1./2.4)) - .055,
                        greaterThan(base,vec3(.0031308)));
        lit = vec4(srgb,1.);
        return;
    }
    vec3 p = positionAt(uv,z);
    vec3 n = decodeNormal(surface.xy);
    vec3 V = normalize(frame.eyeExposure.xyz - p);
    if (mode == 9) {
        vec3 tint = glass ? vec3(.13,.57,.95) : vec3(.10,.82,.29);
        lit = vec4(tint * (.28 + .72 * abs(dot(n,V))),1.);
        return;
    }
    vec3 light = mode == 7 ? vec3(0.) : texture(radiance,uv).rgb;
    float seed = fract(52.982 * fract(dot(gl_FragCoord.xy,vec2(.06711056,.00583715))) + frame.screen.z*.618034);
    if (glass) {
        if (mode == 7) {
            vec3 reflected = frame.effects.z > 0. ? reflection(p,n,V,vec3(.04),surface.a,vec2(0.)) : vec3(0.);
            lit = vec4(reflected,1.);
            return;
        }
        // A radiância opaca permanece atrás do vidro. Distorcer a vista
        // renderizada do terreno; o panorama só preenche o fundo sem geometria.
        float film = clamp((surface.a - .055) / .46,0.,1.);
        vec3 axis = abs(n.x) > abs(n.z) ? vec3(sign(n.x),0,0) : vec3(0,0,sign(n.z));
        vec4 clip = frame.viewProjection * vec4(p + .06 * (n-axis),1.);
        vec2 q = clamp(.5 + .5 * clip.xy / clip.w,vec2(0.),vec2(1.));
        if (textureLod(depthMap,q,0.).r < z - .0002) q = uv;
        light = textureLod(radiance,q,0.).rgb;
        if (light == vec3(0.)) {
            vec3 eye = frame.eyeExposure.xyz;
            light = outside(valleyUV(normalize(positionAt(q,1.)-eye),eye),film);
        }
        vec3 sky = skyLight();
        light = mix(light,sky*.35,.33*film) + pigment.a * (.38 * sky + vec3(.045,.066,.095));
        float fresnel = .04 + .96 * pow(1. - clamp(dot(n,V),0.,1.),5.);
        light *= (1. - fresnel) * vec3(.95,1.,.98);
        if (frame.effects.z > 0.) light += reflection(p,n,V,vec3(.04),surface.a,vec2(0.));
        if (frame.effects.w > 0.) light = atmosphere(p,V,seed,light);
        lit = vec4(light,1.);
        return;
    }
    vec4 gather = vec4(0.);
    if (frame.effects.y > 0. || (mode != 7 && frame.effects.x * frame.beam.w > 0.))
        gather = gatherLight(uv,p,n,linearDepth(z),seed);
    light += base * (1. - pigment.a) * vec3(.87,.935,1.) * (1.7 * gather.rgb);
    vec3 reflected = vec3(0.);
    if (frame.effects.z > 0. && mode != 6) {
        vec2 jitter = vec2(seed,fract(seed*19.33)) * 2. - 1.;
        reflected = reflection(p,n,V,mix(vec3(.04),base,pigment.a),surface.a,jitter);
        light += reflected;
    }
    if (mode == 7) light = reflected;
    if (frame.effects.y > 0.) light *= max(.46,1. - 1.42 * gather.a);
    if (mode == 0 && frame.effects.w > 0.) light = atmosphere(p,V,seed,light);
    lit = vec4(light,1.);
}
