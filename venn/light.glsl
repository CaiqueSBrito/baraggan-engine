layout(push_constant) uniform Frame {
    mat4 viewProjection;
    vec4 eyeExposure;
    vec4 lamp;
    vec4 sun;
    vec4 beam;
} frame;

// Ortográfica estável para o recorte de 10 metros, profundidade Vulkan em [0,1].
vec3 sunClip(vec3 position) {
    vec3 z = frame.sun.xyz;
    vec3 x = normalize(cross(vec3(0,1,0), z));
    vec3 y = cross(z, x);
    return vec3(dot(position,x) / 5., dot(position,y) / 5., .5 - dot(position,z) / 16.);
}
