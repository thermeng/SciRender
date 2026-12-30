import os, sys

# name -> (file path relative to repo root)
SHADERS = {
    "gizmoAaLineVS": "src/shaders/gizmo_aa_line.vert",
    "gizmoAaLineFS": "src/shaders/gizmo_aa_line.frag",
    "gizmoCapVS": "src/shaders/gizmo_cap.vert",
    "gizmoCapFS": "src/shaders/gizmo_cap.frag",
    "gizmoSphereVS": "src/shaders/gizmo_sphere.vert",
    "gizmoSphereFS": "src/shaders/gizmo_sphere.frag",
    "gizmoTextVS": "src/shaders/gizmo_text.vert",
    "gizmoTextFS": "src/shaders/gizmo_text.frag",
    "lightMarkersVS": "src/shaders/light_markers.vert",
    "lightMarkersFS": "src/shaders/light_markers.frag",
    "colorbarOverlayVS": "src/shaders/colorbar_overlay.vert",
    "colorbarOverlayFS": "src/shaders/colorbar_overlay.frag",
}

def main():
    if len(sys.argv) != 3:
        print("usage: gen_embedded_shaders.py <repo_root> <out_header>", file=sys.stderr)
        sys.exit(2)
    root, out = sys.argv[1], sys.argv[2]
    os.makedirs(os.path.dirname(out), exist_ok=True)
    lines = ["#pragma once", "", "#include <cstddef>", ""]
    for name, rel in SHADERS.items():
        path = os.path.join(root, rel)
        with open(path, "r", encoding="utf-8") as f:
            src = f.read()
        lines.append(f"static const char* {name} = R\"SCIRENDER_SHADER(")
        lines.append(src)
        lines.append(")SCIRENDER_SHADER\";")
        lines.append("")
    with open(out, "w", encoding="utf-8") as f:
        f.write("\n".join(lines))

if __name__ == "__main__":
    main()