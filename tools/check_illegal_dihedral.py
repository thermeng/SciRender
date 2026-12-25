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
def tri_normal(t):
    p0,p1,p2 = verts[t[0]],verts[t[1]],verts[t[2]]
    cr = cross(sub(p1,p0),sub(p2,p0)); l=norm(cr)
    return tuple(cr[d]/l for d in range(3)) if l>0 else (0,0,1)
def dihedral(t1,t2,key):
    n1=tri_normal(t1); n2=tri_normal(t2)
    c = dot(n1,n2)
    return math.degrees(math.acos(max(-1,min(1,c))))
ileg = []
for key,tls in edges.items():
    if len(tls)==2:
        t1,t2 = tris[tls[0]], tris[tls[1]]
        e=set(key)
        o1=[v for v in t1 if v not in e][0]; o2=[v for v in t2 if v not in e][0]
        s = angle_at_tri(t1,o1)+angle_at_tri(t2,o2)
        if s > 180+1e-6:
            ileg.append((key, dihedral(t1,t2,key), s-180))
print(f"{path}: {len(ileg)} illegal edges")
feat = [x for x in ileg if x[1] > 45.0]
print(f"  of which dihedral>45 (feature-like): {len(feat)}")
for key,d,v in sorted(ileg, key=lambda x:-x[2])[:15]:
    print(f"  edge {key} dihedral={d:.1f} viol={v:.2f}")