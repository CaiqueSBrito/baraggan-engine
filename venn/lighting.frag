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
layout(location = 0) out vec4 lit;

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

// Projeta o raio nas paredes da sala, em vez de assumir um ambiente infinito.
vec3 roomReflection(vec3 p, vec3 ray, float rough) {
    const vec3 halfSize = vec3(2.44,1.42,3.34);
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
    int period = int(frame.air.w);
    vec3 mist = mix(light,skyColor(period)*vec3(.013,.018,.020),fog);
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
        mist += sunColor(period) * (phase * clear * distanceToEye / float(count));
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
    if (z >= 1.) { lit = vec4(.006,.011,.016,1.); return; }
    vec3 p = positionAt(uv,z);
    vec4 surface = texture(surfaces,uv);
    vec3 n = decodeNormal(surface.xy);
    vec4 pigment = texture(pigments,uv);
    vec3 base = pigment.rgb * pigment.rgb;
    vec3 V = normalize(frame.eyeExposure.xyz - p);
    vec3 light = texture(radiance,uv).rgb;
    float seed = fract(52.982 * fract(dot(gl_FragCoord.xy,vec2(.06711056,.00583715))) + frame.screen.z*.618034);
    vec4 gather = vec4(0.);
    if (frame.effects.y > 0. || frame.effects.x * frame.beam.w > 0.)
        gather = gatherLight(uv,p,n,linearDepth(z),seed);
    light += base * (1. - pigment.a) * vec3(.87,.935,1.) * (1.7 * gather.rgb);
    if (frame.effects.z > 0.) {
        vec2 jitter = vec2(seed,fract(seed*19.33)) * 2. - 1.;
        light += reflection(p,n,V,mix(vec3(.04),base,pigment.a),surface.a,jitter);
    }
    if (frame.effects.y > 0.) light *= max(.46,1. - 1.42 * gather.a);
    if (frame.effects.w > 0.) light = atmosphere(p,V,seed,light);
    lit = vec4(light,1.);
}
