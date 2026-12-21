// Os mesmos mapas são consultados sem comparação na busca do bloqueador
// e com PCF de hardware ao integrar a área aparente da fonte.
layout(binding = 12) uniform sampler2D sunDepth;
layout(binding = 13) uniform samplerCube lampDepth;
layout(binding = 14) uniform sampler2D beamDepth;
const mat2 turn = mat2(-.737369, .67549, -.67549, -.737369);

vec2 diskAxis() {
    float phase = fract(dot(gl_FragCoord.xy,vec2(.75488,.56984)) + frame.screen.z*.618034);
    return vec2(cos(6.2831853*phase),sin(6.2831853*phase));
}

float filterDisk(sampler2DShadow map, vec3 coord, vec2 radius, vec2 axis) {
    int count = frame.meter.w > 0. ? 6 : 12;
    float sum = 0.;
    for (int i=0; i<count; ++i) {
        vec2 offset = radius * axis * sqrt((float(i)+.5)/float(count));
        sum += textureLod(map,coord + vec3(offset,0.),0.);
        axis = turn * axis;
    }
    return sum / float(count);
}

float visibility() {
    if (frame.sun.w == 0.) return 1.;
    vec3 coord = shadow - vec3(0,0,.0004);
#ifdef PROBE
    return textureLod(depthMap,coord,0.);
#else
    vec2 scale = frame.sunScale.xy;
    vec2 axis = diskAxis();
    vec2 blockers = vec2(0.);
    for (int i=0; i<5; ++i) {
        vec2 q = coord.xy + scale * axis * (.008 * float(i));
        float gap = frame.sunScale.z * (coord.z - textureLod(sunDepth,q,0.).r);
        if (gap > 0.) blockers += vec2(gap,1.);
        axis = turn * axis;
    }
    float radius = min(.038,.009 * blockers.x / max(1.,blockers.y));
    if (radius < .002) return textureLod(depthMap,coord,0.);
    return filterDisk(depthMap,coord,scale*radius,axis);
#endif
}

float lampVisibility(vec3 d) {
    float major = max(max(abs(d.x),abs(d.y)),abs(d.z));
    float z = frame.projection.z + frame.projection.w / max(major - .004,.001);
    if (frame.sun.w == 0. || z <= 0.) return 1.;
#ifdef PROBE
    return texture(lampMap,vec4(d,z));
#else
    // É a componente dominante, não a distância euclidiana, que o cubo armazena.
    vec3 u = normalize(cross(abs(d.y) < .95 * length(d) ? vec3(0,1,0) : vec3(1,0,0),d));
    vec3 v = cross(normalize(d),u);
    vec2 axis = diskAxis();
    vec2 blockers = vec2(0.);
    for (int i=0; i<4; ++i) {
        vec3 q = d + (u*axis.x + v*axis.y) * (float(i) * .012);
        float depth = textureLod(lampDepth,q,0.).r;
        if (depth < z) blockers += vec2(frame.projection.w / (depth - frame.projection.z),1.);
        axis = turn * axis;
    }
    if (blockers.y == 0.) return texture(lampMap,vec4(d,z));
    float radius = min(.045 * major,.038 * (major * blockers.y / blockers.x - 1.));
    if (radius < .0015 * major) return texture(lampMap,vec4(d,z));
    float sum = 0.;
    int count = frame.meter.w > 0. ? 6 : 12;
    for (int i=0; i<count; ++i) {
        vec3 offset = (u*axis.x + v*axis.y) * (radius * sqrt((float(i)+.5)/float(count)));
        sum += texture(lampMap,vec4(d + offset,z));
        axis = turn * axis;
    }
    return sum / float(count);
#endif
}

float flashlight(vec3 p, out float clear) {
    clear = 0.;
    vec4 clip = frame.flashVP * vec4(p,1.);
    if (clip.z <= 0.) return 0.;
    vec3 c = clip.xyz / clip.w;
    float r = dot(c.xy,c.xy);
    if (r >= 1.) return 0.;
    float cone = (1. - smoothstep(.19,1.,r)) * (.56 + .44 * exp(-7. * r));
    if (frame.sun.w == 0.) {
        clear = 1.;
        return cone;
    }
    vec3 coord = vec3(c.xy * .5 + .5,c.z - .000025);
    vec2 axis = diskAxis();
    vec2 blockers = vec2(0.);
    for (int i=0; i<4; ++i) {
        float z = textureLod(beamDepth,coord.xy + axis * (.0015*float(i)),0.).r;
        if (z < coord.z) blockers += vec2(z,1.);
        axis = turn * axis;
    }
    // Em perspectiva, Δz é proporcional à diferença dos inversos das
    // distâncias (lente de 1 cm e plano próximo de 4 cm).
    float radius = min(.009,.21 * (coord.z - blockers.x / max(1.,blockers.y)));
    clear = blockers.y == 0. || radius < .0004 ? textureLod(beamMap,coord,0.) :
            filterDisk(beamMap,coord,vec2(radius),axis);
    return cone * clear;
}
