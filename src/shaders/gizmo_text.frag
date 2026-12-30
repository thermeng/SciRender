#version 460 core
in vec2 vUV;
in vec3 vColor;
uniform sampler2D uTex;
out vec4 frag;
void main() {
    float a = texture(uTex, vUV).r;   // atlas is white-on-transparent; .r = coverage
    if (a < 0.02) discard;
    frag = vec4(vColor, a);
}
