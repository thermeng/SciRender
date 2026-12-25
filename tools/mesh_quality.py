#!/usr/bin/env python3
"""Mesh quality harness. Reads an STL (binary or ASCII) and reports:
  * geometric quality: per-triangle min angle, triangle quality
    (4*sqrt(3)*A / (a^2+b^2+c^2), 1=equilateral), and aspect (longest/min
    altitude);
  * Delaunay legality: interior edges whose opposite-angle sum exceeds 180 deg
    (i.e. the quad is non-Delaunay and would be flipped by a Lawson flip),
    plus the worst offenders.

Usage: python mesh_quality.py mesh.stl [mesh.stl ...]
Pure stdlib; fine for ~1e5 triangles.
"""
import sys, math, struct

def read_stl(path):
    with open(path, 'rb') as f:
        data = f.read()
    tris = []
    if len(data) >= 84:
        n = struct.unpack('<I', data[80:84])[0]
        if n > 0 and 84 + n * 50 == len(data):
            for i in range(n):
                v = struct.unpack('<12fH', data[84 + i * 50: 84 + (i + 1) * 50])
                tris.append([(v[3], v[4], v[5]), (v[6], v[7], v[8]), (v[9], v[10], v[11])])
            return tris
    cur = []
    for line in data.decode('latin1', 'ignore').splitlines():
        s = line.strip()
        if s.lower().startswith('vertex'):
            cur.append(tuple(float(x) for x in s.split()[1:4]))
            if len(cur) == 3:
                tris.append(tuple(cur)); cur = []
    return tris

def sub(a, b): return (a[0]-b[0], a[1]-b[1], a[2]-b[2])
def dot(a, b): return a[0]*b[0]+a[1]*b[1]+a[2]*b[2]
def cross(a, b): return (a[1]*b[2]-a[2]*b[1], a[2]*b[0]-a[0]*b[2], a[0]*b[1]-a[1]*b[0])
def norm(a): return math.sqrt(dot(a, a))
def unit(a):
    l = norm(a); return (a[0]/l, a[1]/l, a[2]/l) if l > 0 else a

def analyze(path):
    raw = read_stl(path)
    # weld vertices by rounded position
    vmap = {}
    verts = []
    def vid(p):
        k = (round(p[0], 6), round(p[1], 6), round(p[2], 6))
        if k not in vmap:
            vmap[k] = len(verts); verts.append(p)
        return vmap[k]
    tris = []
    for t in raw:
        tris.append((vid(t[0]), vid(t[1]), vid(t[2])))
    nt = len(tris)
    if nt == 0:
        print(f"{path}: EMPTY"); return
    # edge -> tri indices
    edges = {}
    for ti, (i, j, k) in enumerate(tris):
        for e in ((i, j), (j, k), (k, i)):
            key = (e[0], e[1]) if e[0] < e[1] else (e[1], e[0])
            edges.setdefault(key, []).append(ti)
    min_angles = []; qualities = []; aspects = []
    worst_tris = []  # (minangle, quality, aspect, tri)
    illegal = []     # (sum-180, edge, opp1, opp2)
    boundary = 0; nonmanifold = 0
    for ti, (i, j, k) in enumerate(tris):
        p0, p1, p2 = verts[i], verts[j], verts[k]
        a = math.dist(p1, p2); b = math.dist(p0, p2); c = math.dist(p0, p1)
        cr = cross(sub(p1, p0), sub(p2, p0))
        area = 0.5 * norm(cr)
        def ang_at(v, u, w):
            ua = unit(sub(u, v)); wb = unit(sub(w, v))
            return math.degrees(math.acos(max(-1.0, min(1.0, dot(ua, wb)))))
        angs = (ang_at(p0, p1, p2), ang_at(p1, p0, p2), ang_at(p2, p0, p1))
        mina = min(angs)
        qq = 4.0 * math.sqrt(3.0) * area / (a*a + b*b + c*c) if (a*a + b*b + c*c) > 0 else 0.0
        longest = max(a, b, c)
        aspect = (longest * longest) / (2.0 * area) if area > 0 else float('inf')
        min_angles.append(mina); qualities.append(qq); aspects.append(aspect)
        worst_tris.append((mina, qq, aspect, ti))
    # Delaunay legality via opposite-angle sum per interior edge
    for key, tls in edges.items():
        if len(tls) == 1:
            boundary += 1
        elif len(tls) > 2:
            nonmanifold += 1
        elif len(tls) == 2:
            t1 = tris[tls[0]]; t2 = tris[tls[1]]
            e = set(key)
            o1 = [v for v in t1 if v not in e][0]
            o2 = [v for v in t2 if v not in e][0]
            # angle at o1 in t1, at o2 in t2
            def angle_at_tri(t, o):
                others = [v for v in t if v != o]
                pO = verts[o]; pa = verts[others[0]]; pb = verts[others[1]]
                ua = unit(sub(pa, pO)); wb = unit(sub(pb, pO))
                return math.degrees(math.acos(max(-1.0, min(1.0, dot(ua, wb)))))
            s = angle_at_tri(t1, o1) + angle_at_tri(t2, o2)
            if s > 180.0 + 1e-6:
                illegal.append((s - 180.0, key, o1, o2))
    def pct(xs, p):
        if not xs: return 0.0
        xs = sorted(xs); k = (len(xs)-1) * p / 100.0
        f = math.floor(k); c = math.ceil(k)
        return xs[f] if f == c else xs[f]*(c-k) + xs[c]*(k-f)
    print(f"=== {path} ===")
    print(f"  tris={nt} verts={len(verts)} boundary_edges={boundary} nonmanifold_edges={nonmanifold}")
    print(f"  min angle: min={min(min_angles):.3f} p1={pct(min_angles,1):.3f} p5={pct(min_angles,5):.3f} mean={sum(min_angles)/len(min_angles):.3f} max={max(min_angles):.3f} (deg)")
    print(f"  quality  : min={min(qualities):.4f} p1={pct(qualities,1):.4f} mean={sum(qualities)/len(qualities):.4f} (1=equilateral)")
    print(f"  aspect   : p50={pct(aspects,50):.2f} p90={pct(aspects,90):.2f} p99={pct(aspects,99):.2f} max={max(aspects):.2f}")
    bad_angle = sum(1 for x in min_angles if x < 20.0)
    bad_qual = sum(1 for x in qualities if x < 0.3)
    print(f"  tris min_angle<20: {bad_angle}/{nt}   quality<0.3: {bad_qual}/{nt}")
    print(f"  Delaunay-illegal interior edges: {len(illegal)} / {sum(1 for v in edges.values() if len(v)==2)}")
    if illegal:
        illegal.sort(reverse=True)
        print(f"  worst illegal-edge violations (sum-180 deg):")
        for v, key, o1, o2 in illegal[:5]:
            print(f"    edge {key} opps ({o1},{o2}) violation={v:.3f} sum={180.0+v:.3f}")
    worst_tris.sort()
    print(f"  worst triangles (lowest min angle):")
    for mqa, qq, asp, ti in worst_tris[:5]:
        print(f"    tri {ti} minangle={mqa:.3f} quality={qq:.4f} aspect={asp:.2f}")

if __name__ == '__main__':
    for p in sys.argv[1:]:
        analyze(p)
        print()