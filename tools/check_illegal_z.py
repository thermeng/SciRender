import sys, math
sys.path.insert(0, 'tools')
from mesh_quality import read_stl, sub, dot, cross, norm, unit

path = sys.argv[1]
raw = read_stl(path)
vmap = {}; verts = []
def vid(p):
    k = (round(p[0],6), round(p[1],6), round(p[2],6))
    if k not in vmap: vmap[k] = len(verts); verts.append(p)
    return vmap[k]
tris = [(vid(t[0]), vid(t[1]), vid(t[2])) for t in raw]
edges = {}
for ti,(i,j,k) in enumerate(tris):
    for e in ((i,j),(j,k),(k,i)):
        key = (e[0],e[1]) if e[0]<e[1] else (e[1],e[0])
        edges.setdefault(key,[]).append(ti)
def angle_at_tri(t,o):
    others=[v for v in t if v!=o]; pO=verts[o]; pa=verts[others[0]]; pb=verts[others[1]]
    ua=unit(sub(pa,pO)); wb=unit(sub(pb,pO))
    return math.degrees(math.acos(max(-1,min(1,dot(ua,wb)))))
ileg = []
for key,tls in edges.items():
    if len(tls)==2:
        t1,t2 = tris[tls[0]], tris[tls[1]]
        e=set(key)
        o1=[v for v in t1 if v not in e][0]; o2=[v for v in t2 if v not in e][0]
        s = angle_at_tri(t1,o1)+angle_at_tri(t2,o2)
        if s > 180+1e-6:
            # z of edge endpoints (axis Z)
            zs = [verts[v][2] for v in key]
            ileg.append((key, min(zs), max(zs)))
zs_sorted = sorted(z for _,a,b in ileg for z in (a,b))
print(f"{path}: {len(ileg)} illegal edges")
print(f"  endpoint z: min={zs_sorted[0]:.3f} max={zs_sorted[-1]:.3f}")
# histogram of edge midpoint z
import collections
h = collections.Counter()
for _,a,b in ileg:
    zm = (a+b)/2
    if zm < 0.5: h['z~0 (bottom rim)'] += 1
    elif zm > 4.5: h['z~5 (top rim)'] += 1
    else: h['lateral body (0.5-4.5)'] += 1
for k,v in h.items(): print(f"  {k}: {v}")
# also: are ALL illegal at the rims, or body?
body = [x for x in ileg if 0.5 <= (x[1]+x[2])/2 <= 4.5]
print(f"  illegal edges on lateral BODY (z 0.5-4.5): {len(body)} / {len(ileg)}")
for key,a,b in body[:10]:
    print(f"    edge {key} z=[{a:.3f},{b:.3f}]")