"""Derive custom sandbox pads from each cooked map's real collision surfaces.

Original scenario records are never changed. Derived records are explicitly
custom-only, use positive floor hits and source vehicle collision-sphere wall
clearance, and are separated by their source mesh footprints. All coordinates
are cooked Q8, so the generated placements need no additional runtime RAM.
"""
import json,math
from functools import lru_cache
from pathlib import Path
from pack_maps import read_cook,numbers

CUSTOM_ONLY=0x8000
ORDER=(2,7,3,0,4,1,5)  # fit the largest hulls before the smaller ones
TYPES=('warthog','ghost','scorpion','banshee','rwarthog','turret','warthog_mp','wraith')
ENABLED={'bloodgulch','sidewinder','dangercanyon','icefields','timberland','gephyrophobia','deathisland','infinity'}

def tdiv(a,b):return (abs(a)//b)*(1 if a>=0 else -1)

class Collision:
    def __init__(self,name):
        self.c=read_cook(name);self.d=self.c['defs']
        self.v=numbers(self.c,'col_verts');self.t=numbers(self.c,'col_tris')
        self.start=numbers(self.c,'col_cell_start');self.cells=numbers(self.c,'col_cell_list')
        self.nav=numbers(self.c,'nav_nodes');self.spawns=numbers(self.c,'world_spawns')

    def ids(self,x,z):
        cx=(x-self.d['COL_GRID_X0'])>>8;cz=(z-self.d['COL_GRID_Z0'])>>8
        if not 0<=cx<self.d['COL_GRID_W'] or not 0<=cz<self.d['COL_GRID_H']:return ()
        cell=cz*self.d['COL_GRID_W']+cx
        return self.cells[self.start[cell]:self.start[cell+1]]

    def triangle(self,i):
        w=self.t[i*10:i*10+10]
        return w,[self.v[k*3:k*3+3] for k in w[:3]]

    @lru_cache(maxsize=None)
    def floor(self,x,y,z):
        best=None
        for i in self.ids(x,z):
            w,v=self.triangle(i)
            if w[4]<2867:continue
            edges=[(v[(k+1)%3][0]-v[k][0])*(z-v[k][2])-(v[(k+1)%3][2]-v[k][2])*(x-v[k][0]) for k in range(3)]
            if not (min(edges)>=0 or max(edges)<=0):continue
            d=(w[6]&65535)|((w[7]&65535)<<16)
            if d>=1<<31:d-=1<<32
            height=tdiv((d<<12)-w[3]*x-w[5]*z,w[4])
            if height<=y and (best is None or height>best):best=height
        return best

    def sphere_clear(self,x,y,z,r):
        ids=set()
        for cz in range((z-r-self.d['COL_GRID_Z0'])>>8,((z+r-self.d['COL_GRID_Z0'])>>8)+1):
            for cx in range((x-r-self.d['COL_GRID_X0'])>>8,((x+r-self.d['COL_GRID_X0'])>>8)+1):
                if 0<=cx<self.d['COL_GRID_W'] and 0<=cz<self.d['COL_GRID_H']:
                    cell=cz*self.d['COL_GRID_W']+cx;ids.update(self.cells[self.start[cell]:self.start[cell+1]])
        for i in ids:
            w,v=self.triangle(i);normal=w[3:6]
            # Touching a supporting floor is expected. Wall/ceiling penetration
            # is not. Use closest triangle distance, including edges and vertices.
            if normal[1]>=2867:continue
            a,b,c=v
            ab=[b[k]-a[k] for k in range(3)];ac=[c[k]-a[k] for k in range(3)];ap=[(x,y,z)[k]-a[k] for k in range(3)]
            dot=lambda u,v:sum(p*q for p,q in zip(u,v))
            nn=dot(normal,normal)
            if not nn:continue
            d=dot(ap,normal);projection=[ap[k]-normal[k]*d/nn for k in range(3)]
            aa=dot(ab,ab);bb=dot(ab,ac);cc=dot(ac,ac);dd=dot(projection,ab);ee=dot(projection,ac);den=aa*cc-bb*bb
            if den:
                u=(cc*dd-bb*ee)/den;vv=(aa*ee-bb*dd)/den
                if u>=0 and vv>=0 and u+vv<=1 and d*d<r*r*nn:return False
            for p,q in ((a,b),(b,c),(c,a)):
                edge=[q[k]-p[k] for k in range(3)];delta=[(x,y,z)[k]-p[k] for k in range(3)];length=dot(edge,edge)
                f=max(0,min(1,dot(delta,edge)/length)) if length else 0
                if sum((delta[k]-f*edge[k])**2 for k in range(3))<r*r:return False
        return True

def source_spheres(folder):
    data=json.loads((folder/'vehicles.json').read_text())['vehicles'];out={}
    for kind,key in enumerate(TYPES):
        if key not in data:
            spheres=json.loads((folder/(key+'_spheres.json')).read_text())['spheres']
            out[kind]=[tuple(round(p*256) for p in (*s['pos'],s['r'])) for s in spheres];continue
        v=data[key];nodes=v['model_nodes'];rows=[]
        for sphere in v['collision']['pathfinding_spheres']:
            p=list(sphere['center']);node=sphere['node']
            while 0<=node<len(nodes):
                p=[p[k]+nodes[node]['translation'][k] for k in range(3)];node=nodes[node]['parent']
            rows.append(tuple(round(n*256) for n in (-p[1],p[2],p[0],sphere['radius'])))
        out[kind]=rows
    return out

def basis(yaw):
    angle=(yaw>>6)*2*math.pi/1024
    return round(math.sin(angle)*16384)/16384,round(math.cos(angle)*16384)/16384

def footprint(x,z,yaw,mesh):
    sn,cs=basis(yaw);low,high=mesh['bounds'];lo=[math.floor(v*256)-16 for v in low];hi=[math.ceil(v*256)+16 for v in high]
    return [(x+lx*cs+lz*sn,z+lz*cs-lx*sn) for lx,lz in ((lo[0],lo[2]),(hi[0],lo[2]),(hi[0],hi[2]),(lo[0],hi[2]))]

def overlap(a,b):
    for shape in (a,b):
        for k in (0,1):
            u=shape[k];v=shape[(k+1)%4];axis=(u[1]-v[1],v[0]-u[0])
            pa=[p[0]*axis[0]+p[1]*axis[1] for p in a];pb=[p[0]*axis[0]+p[1]*axis[1] for p in b]
            if max(pa)<=min(pb) or max(pb)<=min(pa):return False
    return True

def derive(name,original,folder,meshes):
    if name not in ENABLED:
        return [],dict(rule='Indoor/small maps do not spawn sandbox vehicles',placements=[],unavailable=[],roots=[])
    col=Collision(name);off=col.c['stats'].get('map_offset',[0,0,0]);package=Path(__file__).resolve().parents[1]/'assets-local/maps'/name
    roots=[];flags=json.loads((package/'netgame.json').read_text()).get('flags',[])
    for side in range(2):
        placed=[p for p in original if p[5]==side]
        flag=next((f for f in flags if f['type']==0 and f['usage_id']==side),None)
        if placed:
            p=next((p for p in placed if p[4]==2),placed[0]);root=p[:3]
        elif flag:
            p=flag['position'];root=tuple(round(v*256) for v in (p[0]-off[0],p[2]-off[2],p[1]-off[1]))
        else:
            starts=list(zip(*[iter(col.spawns)]*4));root=starts[0 if not side else len(starts)//2][:3]
        roots.append(root)
    candidates=set()
    for vals,stride in ((col.nav,3),(col.spawns,4)):
        for k in range(0,len(vals),stride):candidates.add(tuple(vals[k:k+3]))
    for index in range(len(col.t)//10):
        w,vertices=col.triangle(index)
        if w[4]<2867:continue
        candidates.add(tuple(round(sum(v[k] for v in vertices)/3) for k in range(3)))
        # Cover source floors omitted from the player nav graph (large pads or
        # rooftops). Every candidate still needs a positive exact triangle hit.
        lo=[min(v[k] for v in vertices) for k in range(3)];hi=[max(v[k] for v in vertices) for k in range(3)]
        for z in range((lo[2]//256)*256,hi[2]+1,256):
            for x in range((lo[0]//256)*256,hi[0]+1,256):
                fy=col.floor(x,hi[1]+32,z)
                if fy is not None and fy>=lo[1]-32:candidates.add((x,fy,z))
    # The nav graph is deliberately sparse. Sample around real scenario anchors,
    # never an invented floor, to give large hulls a chance to fit nearby.
    for root in roots:
        for dz in range(-3072,3073,256):
            for dx in range(-3072,3073,256):candidates.add((root[0]+dx,root[1]+256,root[2]+dz))
    spheres=source_spheres(folder);accepted=[];rejected=[];details=[];polygons=[]
    radii={i:round(max(abs(meshes[i]['bounds'][0][k]) for k in (0,2))*256) for i in ORDER}
    for i in ORDER:radii[i]=max(radii[i],round(max(abs(meshes[i]['bounds'][1][k]) for k in (0,2))*256))
    for copy in range(4):
        for kind in ORDER:
            for side in range(2):
                root=roots[side];other=roots[1-side]
                ranked=sorted(candidates,key=lambda p:((p[0]-root[0])**2+(p[2]-root[2])**2+4*(p[1]-root[1])**2,p))
                found=None
                for x,y,z in ranked:
                    fy=col.floor(x,y+128,z)
                    if fy is None:continue
                    # Require every source tyre/track footprint to have a nearby
                    # supporting floor; a centre hit over a ledge is insufficient.
                    r=min(radii[kind],384)
                    floors=[col.floor(x+dx,fy+96,z+dz) for dx,dz in ((0,0),(-r,0),(r,0),(0,-r),(0,r))]
                    if any(v is None or abs(v-fy)>96 for v in floors):continue
                    aim=round(math.atan2(other[0]-x,other[2]-z)*65536/(2*math.pi))&65535
                    for yaw in dict.fromkeys((aim,0,16384,32768,49152)):
                        poly=footprint(x,z,yaw,meshes[kind])
                        if any(abs(fy-p[1])<512 and overlap(poly,polygons[k]) for k,p in enumerate(accepted)):continue
                        sn,cs=basis(yaw);sn=round(sn*16384);cs=round(cs*16384)
                        # Match the runtime's source tyre/tread contact offsets,
                        # including diagonal contacts that a centre-only pad misses.
                        probes=[]
                        if kind in (0,4):probes=[(sx*97,front) for sx in (-1,1) for front in (172,-161)]
                        elif kind==2:probes=[(sx*211,front) for sx in (-1,1) for front in (307,-297)]
                        if any((h:=col.floor(x+((lx*cs+lz*sn)>>14),fy+96,z+((lz*cs-lx*sn)>>14))) is None or abs(h-fy)>96 for lx,lz in probes):continue
                        good=True
                        for lx,ly,lz,radius in spheres[kind]:
                            if not col.sphere_clear(x+((lx*cs+lz*sn)>>14),fy+16+ly,z+((lz*cs-lx*sn)>>14),max(1,radius-4)):
                                good=False;break
                        if good:
                            actual=6 if kind==0 and any(p[4]==6 for p in original) else kind
                            found=(x,fy,z,yaw,actual,side,CUSTOM_ONLY);break
                    if found:break
                if found:accepted.append(found);polygons.append(footprint(found[0],found[2],found[3],meshes[kind]));details.append(dict(team=side,type=TYPES[found[4]],copy=copy,x=found[0],y=found[1],z=found[2]))
                else:rejected.append(dict(team=side,type=TYPES[kind],copy=copy,reason='No nonoverlapping supported hull pad in source collision'))
    # Round-robin allocation gives both teams every requested type before extras.
    col.floor.cache_clear()  # release source geometry/query keys before the next map
    return accepted,dict(rule='source collision-supported custom-only pads; original default placements preserved',placements=details,unavailable=rejected,roots=roots)
