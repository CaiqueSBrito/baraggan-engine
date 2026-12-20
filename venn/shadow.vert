#version 450
layout(push_constant) uniform Shadow { mat4 vp; } light;
layout(location = 0) in vec3 position;
void main() {
    gl_Position = light.vp * vec4(position, 1);
}
