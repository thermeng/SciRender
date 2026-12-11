#version 460 core
uniform sampler2D uTex;
uniform float uHalfWidth; // stroke half-width in atlas texels
in vec2 vUV;
in vec3 vColor;
out vec4 FragColor;
void main() {
    // Atlas stores signed distance to the stroke centreline, remapped
    // from [-uHalfWidth, uHalfWidth] to [0, 1]; positive means inside.
    float field = texture(uTex, vUV, -0.75).r * (2.0 * uHalfWidth) - uHalfWidth;
    float aa = fwidth(field) * 0.8 + 1e-5;
    float alpha = smoothstep(-aa, aa, field);
    if (alpha <= 0.0) discard;
    FragColor = vec4(vColor, alpha);
}
