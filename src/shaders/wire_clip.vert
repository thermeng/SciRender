#version 460 core
// Crinkle wireframe vertex stage: the volume cell-edge VAO carries owner cell
// ids in attributes 3/4. The GS uses them for whole-cell clipping.
layout(location = 0) in vec3 aPos;
layout(location = 3) in uint aCellA;
layout(location = 4) in uint aCellB;

uniform mat4 uMVP;
uniform mat4 uModel;

flat out uint vCellA;
flat out uint vCellB;

void main() {
    vCellA = aCellA;
    vCellB = aCellB;
    gl_Position = uMVP * vec4(aPos, 1.0);
}