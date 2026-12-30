#version 460 core
layout(location = 0) in vec4 aPos;   // xy = local px, zw = uv
layout(location = 1) in vec3 aColor;
uniform mat4 uMVP;
out vec2 vUV;
out vec3 vColor;
void main() {
    vUV = aPos.zw;
    vColor = aColor;
    gl_Position = uMVP * vec4(aPos.xy, 0.0, 1.0);
}
