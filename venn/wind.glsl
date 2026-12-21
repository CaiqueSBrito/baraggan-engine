layout(push_constant) uniform Placement {
    mat4 vp;
    vec4 positionScale;
    vec4 rotation;
} placement;

vec3 deform(vec3 p, float layer, float motion, inout vec3 normal) {
    if (gl_InstanceIndex == 2) {
        vec2 axis = placement.rotation.xy;
        mat2 rotation = mat2(axis, -axis.y, axis.x);
        normal.xz = rotation * normal.xz;
        p.xz = rotation * p.xz;
        return placement.positionScale.xyz + p * placement.positionScale.w;
    }
    if (motion > 0.) {
        vec4 pose = frame.motion[int(round(motion * 255.)) - 1];
        mat2 rotation = mat2(pose.xy, -pose.y, pose.x);
        normal.xz = rotation * normal.xz;
        p.xz = rotation * p.xz + pose.zw;
        return p;
    }
    // O painel, a bainha e o vivo têm UVs independentes. O deslocamento
    // em metros mantém as costuras unidas, inclusive nas projeções de sombra.
    if (layer != 1.) return p;
    bool side = p.x < -2.;
    vec3 inward = side ? vec3(1,0,0) : vec3(0,0,1);
    vec3 along = side ? vec3(0,0,-1) : vec3(1,0,0);
    float u = dot(p,along);
    // Faixa de amarração a 1,645 m e argolas no varão imóveis.
    float low = clamp((1.61 - p.y) / .4,0.,1.);
    float high = clamp((p.y - 1.68) / .91,0.,1.);
    float arch = high * (1. - high);
    float weight = .059 * low * low + .43 * arch * arch;
    float slope = -.295 * low + (.86 / .91) * arch * (1. - 2. * high);
    float phase = 3.7 * frame.air.x - 3.2 * p.y + 2.8 * u;
    float ripple = .23 * (.16 + .84 * frame.weather.x);
    float gust = frame.air.w + ripple * sin(phase);
    vec3 bend = inward * (.23 * abs(gust) + .77 * gust) + along * (.42 * gust);
    vec3 derivative = (inward * (.23 * sign(gust) + .77) + .42 * along) * (ripple * cos(phase));
    normal.y -= dot(normal,slope * bend - 3.2 * weight * derivative);
    normal -= along * (2.8 * weight * dot(normal,derivative));
    return p + weight * bend;
}
