#version 460 core
layout(triangles) in;
layout(triangle_strip, max_vertices = 3) out;

layout(std140) uniform MeshUBO {
    mat4  uMVP;
    mat4  uModel;
    vec4  uViewPos_PS;
    vec4  uMeshColor_Wire;
    vec4  uSurfaceColor_Op;
    vec4  uPointClip;
    vec4  uLightDir;
    vec4  uLightFill;
    vec4  uLightBack1;
    vec4  uLightBack2;
    vec4  uLightHead;
    vec4  uKeyColor;
    vec4  uFillColor;
    vec4  uBackColor;
    vec4  uHeadColor;
    vec4  uScalars;
    vec4  uClipY;
    vec4  uClipEn;
    vec4  uInvert;
    vec4  uFilter;
    vec4  uMaterial;
    vec4  uIntensities;
    vec4  uPBR;
    vec4  uShadingMode;     // z = 1.0 when drawing the volume face set
};

// Cell bounds of the volume face set: 6 floats per cell (min xyz, max xyz).
layout(std430, binding = 0) readonly buffer CellBounds {
    float cellBounds[];
};

in MeshVarying {
    vec3 vWorldPos;
    vec3 vNormal;
    float vScalar;
} gs_in[];

flat in uint vCellA[];
flat in uint vCellB[];

out MeshVarying {
    vec3 vWorldPos;
    vec3 vNormal;
    float vScalar;
} gs_out;

// True when cell `id` lies entirely behind the plane at `clip` on `axis`.
bool cellBehind(uint id, int axis, float clip, bool invert) {
    if (id == 0xffffffffu) return true; // no owner on that side
    uint base = 6u * id + uint(axis);
    float lo = cellBounds[base];
    float hi = cellBounds[base + 3u];
    return invert ? (hi < clip) : (lo > clip);
}

bool vertBehind(int i, int axis, float clip, bool invert) {
    float x = axis == 0 ? gs_in[i].vWorldPos.x
                       : (axis == 1 ? gs_in[i].vWorldPos.y : gs_in[i].vWorldPos.z);
    return invert ? (x < clip) : (x > clip);
}

void main() {
    if (uPointClip.w > 0.5) {
        bool cull = false;
        if (uShadingMode.z > 0.5) {
            // Whole-cell crinkle: keep the face while one of its cells is not
            // entirely behind every enabled plane.
            for (int a = 0; a < 3; ++a) {
                if ((a == 0 ? uClipEn.x : a == 1 ? uClipEn.y : uClipEn.z) < 0.5) continue;
                const float clip = a == 0 ? uClipY.x : a == 1 ? uClipY.y : uClipY.z;
                const bool inv = (a == 0 ? uInvert.x : a == 1 ? uInvert.y : uInvert.z) > 0.5;
                if (cellBehind(vCellA[0], a, clip, inv) && cellBehind(vCellB[0], a, clip, inv)) {
                    cull = true;
                    break;
                }
            }
        } else {
            for (int a = 0; a < 3 && !cull; ++a) {
                if ((a == 0 ? uClipEn.x : a == 1 ? uClipEn.y : uClipEn.z) < 0.5) continue;
                const float clip = a == 0 ? uClipY.x : a == 1 ? uClipY.y : uClipY.z;
                const bool inv = (a == 0 ? uInvert.x : a == 1 ? uInvert.y : uInvert.z) > 0.5;
                bool allBehind = true;
                for (int i = 0; i < 3; ++i)
                    if (!vertBehind(i, a, clip, inv)) {
                        allBehind = false;
                        break;
                    }
                if (allBehind) cull = true;
            }
        }
        if (cull) return;
    }

    for (int i = 0; i < 3; ++i) {
        gl_Position = gl_in[i].gl_Position;
        gs_out.vWorldPos = gs_in[i].vWorldPos;
        gs_out.vNormal = gs_in[i].vNormal;
        gs_out.vScalar = gs_in[i].vScalar;
        EmitVertex();
    }
    EndPrimitive();
}
