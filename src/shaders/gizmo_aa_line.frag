#version 460 core
in vec3 vColor;
in float vDist;
uniform float uHalfWidth;
out vec4 frag;
void main() {
    float d = abs(vDist);
    float aa = fwidth(d);
    float alpha = 1.0 - smoothstep(uHalfWidth - aa, uHalfWidth + aa, d);
    if (alpha < 0.005) discard;
    frag = vec4(vColor, alpha);
}
