#version 460 core
layout(location = 0) in vec2 aPos;    // clip-space xy
layout(location = 1) in vec3 aColor;
layout(location = 2) in float aDist;  // signed distance from centerline (pixels)
uniform mat4 uMVP;
out vec3 vColor;
out float vDist;
void main() {
    vColor = aColor;
    vDist = aDist;
    gl_Position = uMVP * vec4(aPos, 0.0, 1.0);
}
