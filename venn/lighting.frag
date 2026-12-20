#version 450
#extension GL_GOOGLE_include_directive : require
#include "light.glsl"
layout(binding = 2) uniform sampler2DShadow sunMap;
layout(binding = 4) uniform sampler2DShadow beamMap;
layout(binding = 5) uniform sampler2D radiance;
layout(binding = 6) uniform sampler2D surfaces;
layout(binding = 7) uniform sampler2D pigments;
layout(binding = 8) uniform sampler2D depthMap;
layout(location = 0) out vec4 lit;

// Compartilha a vizinhança em espiral entre contato e uma rebatida difusa.
// A orientação muda com a fase do TAA; sem histórico a distribuição é fixa.
vec4 gatherLight(vec2 uv, vec3 p, vec3 n, float depth, float noise) {
    float angle = noise * 6.2831853;
    vec2 dir = vec2(cos(angle), sin(angle));
    const mat2 turn = mat2(-.737369, .67549, -.67549, -.737369);
    vec2 radius = min(.46, .72 / depth) * vec2(frame.screen.y / frame.screen.x, 1.);
    vec3 bounce = vec3(0.);
    float blocked = 0.;
    const int count = 16;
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
        if (frame.effects.x > 0. && cosine > 0. && d2 < .81) {
            vec3 other = textureLod(surfaces,sampleUV,0.).xyz * 2. - 1.;
            float transfer = cosine * max(0.,dot(-ray,other)) * (1. - d2 / .81);
            bounce += min(textureLod(radiance,sampleUV,0.).rgb,vec3(2.)) * transfer;
        }
    }
    return vec4(bounce,blocked) / float(count);
}

// Rebote amplo das superfícies fora da tela. Fontes virtuais atrás do reboco
// e do assoalho, atenuadas pela refletância e pela orientação do receptor.
vec3 diffuseRoom(vec3 p, vec3 n) {
    vec3 back = vec3(frame.lamp.x,frame.lamp.y,-1.36 - frame.lamp.z) - p;
    vec3 side = vec3(-4.88 - frame.lamp.x,frame.lamp.yz) - p;
    float warm = (.35 + .65*max(0.,dot(normalize(back),n))) / (1. + dot(back,back));
    warm += (.35 + .65*max(0.,dot(normalize(side),n))) / (1. + dot(side,side));
    vec3 floorLight = vec3(.023,.017,.012) * (1. - n.y) / (1. + p.y*p.y);
    return floorLight + vec3(.013,.022,.030) + tungsten * (.34 * frame.lamp.w * warm);
}

// Travessia em espaço de tela; interromper no primeiro cruzamento para não
// refletir através do primeiro plano. O peso cai nas bordas e em superfícies ásperas.
vec4 trace(vec3 origin, vec3 ray, float noise) {
    vec4 a = frame.viewProjection * vec4(origin,1.);
    vec4 b = frame.viewProjection * vec4(ray,0.);
    float last = 0.;
    for (int i=1; i<=18; ++i) {
        float t = float(i) + noise;
        float dist = .022 + .013*t*t;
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
            vec3 hitN = textureLod(surfaces,uv,0.).xyz * 2. - 1.;
            return vec4(textureLod(radiance,uv,0.).rgb,fade * smoothstep(0.,.32,-dot(ray,hitN)));
        }
        last = dist;
    }
    return vec4(0.);
}

vec3 reflection(vec3 p, vec3 n, vec3 V, vec3 f0, float rough, vec2 noise) {
    vec3 r = reflect(-V,n);
    vec3 sky = mix(vec3(.055,.037,.023),vec3(.108,.168,.215),.5 + .5*r.y);
    vec3 toLamp = frame.lamp.xyz - p;
    float radius = .14 + rough*rough*1.3;
    vec3 miss = toLamp - r * max(0.,dot(toLamp,r));
    sky += tungsten * frame.lamp.w * .155 / (radius + dot(miss,miss));
    if (rough < .68) {
        vec3 u = normalize(cross(abs(r.y) > .95 ? vec3(1,0,0) : vec3(0,1,0),r));
        vec3 ray = normalize(r + .52 * rough * rough * (u*noise.x + cross(r,u)*noise.y));
        vec4 hit = trace(p + n*.018,ray,noise.x*.5);
        sky = mix(sky,hit.rgb,hit.a * (1. - smoothstep(.32,.68,rough)));
    }
    float grazing = pow(1. - clamp(dot(n,V),0.,1.),5.);
    return sky * mix(f0,max(f0,vec3(1.-rough)),grazing) * (1. - .94*rough*rough);
}

vec3 atmosphere(vec3 p, vec3 V, float noise, vec3 light) {
    vec3 eye = frame.eyeExposure.xyz;
    float distanceToEye = length(p-eye);
    float fog = 1. - exp(-.0075 * distanceToEye);
    vec3 mist = mix(light,vec3(.029,.054,.071),fog);
    // O mapa ortográfico inclui caixilhos, cortinas e móveis. Interpolar em
    // espaço de sombra evita reprojetar cada amostra ao longo do raio.
    if (frame.sun.w > 0.) {
        vec3 origin = sunCoord(eye);
        vec3 stepUV = (sunCoord(p) - origin) / 16.;
        float clear = 0.;
        for (int i=0; i<16; ++i)
            clear += texture(sunMap,origin + (float(i)+noise)*stepUV);
        float phase = .014 + .038*pow(max(0.,dot(-V,frame.sun.xyz)),4.);
        mist += sunlight * (phase * clear * distanceToEye / 16.);
    }
    // Integral analítica da dispersão ao longo do raio, limitada pela primeira superfície.
    vec3 d = frame.lamp.xyz - eye;
    float along = dot(d,-V);
    float h = sqrt(max(.09,.09 + dot(d,d) - along*along));
    float haze = (atan((distanceToEye-along)/h) + atan(along/h)) / h;
    mist += tungsten * (.0018 * frame.lamp.w * haze);
    if (frame.beam.w > 0.) {
        float scattering = 0.;
        float stepLength = min(9.,distanceToEye) / 10.;
        for (int i=0; i<10; ++i) {
            vec3 samplePos = eye - V * ((float(i)+noise)*stepLength);
            vec4 c = frame.flashVP * vec4(samplePos,1.);
            if (c.z <= 0.) continue;
            vec3 q = c.xyz / c.w;
            float cone = 1. - smoothstep(.12,1.,dot(q.xy,q.xy));
            float visibility = frame.sun.w == 0. ? 1. : texture(beamMap,vec3(q.xy*.5+.5,q.z));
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
    vec3 n = normalize(surface.xyz * 2. - 1.);
    vec4 pigment = texture(pigments,uv);
    vec3 base = pigment.rgb * pigment.rgb;
    vec3 V = normalize(frame.eyeExposure.xyz - p);
    vec3 light = texture(radiance,uv).rgb;
    float seed = fract(52.982 * fract(dot(gl_FragCoord.xy,vec2(.06711056,.00583715))) + frame.screen.z*.618034);
    vec4 gather = vec4(0.);
    if (frame.effects.x + frame.effects.y > 0.) gather = gatherLight(uv,p,n,linearDepth(z),seed);
    if (frame.effects.x > 0.) light += base * (1. - pigment.a) * (diffuseRoom(p,n) + 1.7*gather.rgb);
    if (frame.effects.z > 0.) {
        vec2 jitter = vec2(seed,fract(seed*19.33)) * 2. - 1.;
        light += reflection(p,n,V,mix(vec3(.04),base,pigment.a),surface.a,jitter);
    }
    if (frame.effects.y > 0.) light *= max(.46,1. - 1.42 * gather.a);
    if (frame.effects.w > 0.) light = atmosphere(p,V,seed,light);
    lit = vec4(light,1.);
}
