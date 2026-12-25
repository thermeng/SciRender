import sys, math
sys.path.insert(0, 'tools')
from mesh_quality import read_stl, sub, dot, cross, norm, unit

def analyze(path):
    raw = read_stl(path)
    vmap = {}; verts = []
    def vid(p):
        k = (round(p[0],6), round(p[1],6), round(p[2],6))
        if k not in vmap: vmap[k] = len(verts); verts.append(p)
        return vmap[k]
    tris = [(vid(t[0]), vid(t[1]), vid(t[2])) for t in raw]
    # bounds
    mn = [min(verts[i][d] for i in range(len(verts))) for d in range(3)]
    mx = [max(verts[i][d] for i in range(len(verts))) for d in range(3)]
    print(f"=== {path} ===  tris={len(tris)} bounds min={['%.3f'%x for x in mn]} max={['%.3f'%x for x in mx]}")
    # assume axis = Z (report extents). classify base vs lateral by normal dot Z and centroid z near cap plane
    # cap plane = z near min or max (within 5% of extent)
    ze = mx[2]-mn[2]
    capz = 0.05*ze
    def region(c, n):
        # base if centroid z near a cap plane OR normal near axis
        if abs(c[2]-mn[2]) < capz or abs(c[2]-mx[2]) < capz:
            return 'base'
        if abs(n[2]) > 0.7:  # normal near axis -> flat cap
            return 'base'
        return 'lateral'
    per = {'base': [], 'lateral': []}
    illegal_by_region = {'base':0, 'lateral':0}
    # edge -> tris for illegal
    edges = {}
    for ti,(i,j,k) in enumerate(tris):
        for e in ((i,j),(j,k),(k,i)):
            key = (e[0],e[1]) if e[0]<e[1] else (e[1],e[0])
            edges.setdefault(key,[]).append(ti)
    for ti,(i,j,k) in enumerate(tris):
        p0,p1,p2 = verts[i],verts[j],verts[k]
        a = math.dist(p1,p2); b=math.dist(p0,p2); c=math.dist(p0,p1)
        cr = cross(sub(p1,p0),sub(p2,p0)); area=0.5*norm(cr)
        def ang_at(v,u,w):
            ua=unit(sub(u,v)); wb=unit(sub(w,v))
            return math.degrees(math.acos(max(-1,min(1,dot(ua,wb)))))
        mina = min(ang_at(p0,p1,p2), ang_at(p1,p0,p2), ang_at(p2,p0,p1))
        qq = 4*math.sqrt(3)*area/(a*a+b*b+c*c) if (a*a+b*b+c*c)>0 else 0
        cen = tuple((p0[d]+p1[d]+p2[d])/3 for d in range(3))
        n = tuple(cr[d]/norm(cr) if norm(cr)>0 else 0 for d in range(3))
        r = region(cen,n)
        per[r].append((mina,qq,ti))
    # illegal edges per region (use the tri regions)
    tri_reg = {}
    for ti,(i,j,k) in enumerate(tris):
        p0,p1,p2 = verts[i],verts[j],verts[k]
        cen = tuple((p0[d]+p1[d]+p2[d])/3 for d in range(3))
        cr = cross(sub(p1,p0),sub(p2,p0)); n = tuple(cr[d]/norm(cr) if norm(cr)>0 else 0 for d in range(3))
        tri_reg[ti] = region(cen,n)
    for key,tls in edges.items():
        if len(tls)==2:
            t1,t2 = tris[tls[0]], tris[tls[1]]
            e=set(key)
            o1=[v for v in t1 if v not in e][0]; o2=[v for v in t2 if v not in e][0]
            def angle_at_tri(t,o):
                others=[v for v in t if v!=o]; pO=verts[o]; pa=verts[others[0]]; pb=verts[others[1]]
                ua=unit(sub(pa,pO)); wb=unit(sub(pb,pO))
                return math.degrees(math.acos(max(-1,min(1,dot(ua,wb)))))
            s = angle_at_tri(t1,o1)+angle_at_tri(t2,o2)
            if s > 180+1e-6:
                # attribute to the region of the edge's adjacent tris (use t1)
                illegal_by_region[tri_reg[tls[0]]] += 1
    for r in ('base','lateral'):
        if not per[r]: continue
        mins = sorted(x[0] for x in per[r]); quals = sorted(x[1] for x in per[r])
        p1 = mins[max(0,len(mins)//100)]; p5 = mins[max(0,len(mins)//20)]
        print(f"  {r:8s}: n={len(per[r])} min={mins[0]:.3f} p1={p1:.3f} p5={p5:.3f} mean={sum(mins)/len(mins):.2f} | qual_mean={sum(quals)/len(quals):.3f} | illegal_edges={illegal_by_region[r]}")

for p in sys.argv[1:]:
    analyze(p)