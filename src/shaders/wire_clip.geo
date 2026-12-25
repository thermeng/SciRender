#version 460 core
// Crinkle wireframe geometry stage: cull whole cell edges using the same
// owner-cell/AABB test as mesh_clip.geo, then expand each surviving line into
// a screen-space camera-facing quad.
//
// Each emission carries its emitting face's owner cells (edges are emitted
// once per incident face by the CPU builder), so an edge is kept exactly
// when at least one bordering face is kept by the whole-cell clip. A face
// emission is culled when both of its owner cells are entirely behind an
// enabled clip plane; a boundary face has one owner (the other is kNoCell).

layout(lines) in;
layout(triangle_strip, max_vertices = 4) out;

layout(std430, binding = 0) readonly buffer CellBounds {
    float cellBounds[];
};

uniform vec2  uViewport;
uniform float uHalfWidth;
uniform vec4  uClipY;
uniform vec4  uClipEn;
uniform vec4  uInvert;
uniform float uClipEnabled;

flat in uint vCellA[];
flat in uint vCellB[];

noperspective out float vDist;
noperspective out float vHalfW;

bool cellBehind(uint id, int axis, float clip, bool invert) {
    if (id == 0xffffffffu) return true;
    uint base = 6u * id + uint(axis);
    float lo = cellBounds[base];
    float hi = cellBounds[base + 3u];
    return invert ? (hi < clip) : (lo > clip);
}

void emitCorner(vec2 screenPx, float w, float zNdc, float dist, float hw) {
    vec4 c;
    c.x = (screenPx.x / uViewport.x * 2.0 - 1.0) * w;
    c.y = (screenPx.y / uViewport.y * 2.0 - 1.0) * w;
    c.z = zNdc * w;
    c.w = w;
    gl_Position = c;
    vDist = dist;
    vHalfW = hw;
    EmitVertex();
}

void main() {
    const uint ca = vCellA[0];
    const uint cb = vCellB[0];
    bool cull = false;
    for (int a = 0; a < 3 && !cull; ++a) {
        if ((a == 0 ? uClipEn.x : a == 1 ? uClipEn.y : uClipEn.z) < 0.5) continue;
        const float clip = a == 0 ? uClipY.x : a == 1 ? uClipY.y : uClipY.z;
        const bool inv = (a == 0 ? uInvert.x : a == 1 ? uInvert.y : uInvert.z) > 0.5;
        if (cellBehind(ca, a, clip, inv) && cellBehind(cb, a, clip, inv)) {
            cull = true;
            break;
        }
    }
    if (cull) return;

    vec4 pa = gl_in[0].gl_Position;
    vec4 pb = gl_in[1].gl_Position;

    if (pa.w <= 0.0 && pb.w <= 0.0) return;
    if (pa.w <= 0.0 || pb.w <= 0.0) {
        float t = (1e-3 - pa.w) / (pb.w - pa.w);
        vec4 c = mix(pa, pb, clamp(t, 0.0, 1.0));
        if (pa.w <= 0.0) pa = c; else pb = c;
    }

    vec3 na = pa.xyz / pa.w;
    vec3 nb = pb.xyz / pb.w;
    vec2 sa = (na.xy * 0.5 + 0.5) * uViewport;
    vec2 sb = (nb.xy * 0.5 + 0.5) * uViewport;

    vec2 d = sb - sa;
    float len = length(d);
    if (len < 1e-4) return;
    vec2 nrm = vec2(-d.y, d.x) / len * uHalfWidth;

    float hw = uHalfWidth;
    emitCorner(sa - nrm, pa.w, na.z, -hw, hw);
    emitCorner(sb - nrm, pb.w, nb.z, -hw, hw);
    emitCorner(sa + nrm, pa.w, na.z,  hw, hw);
    emitCorner(sb + nrm, pb.w, nb.z,  hw, hw);
    EndPrimitive();
}