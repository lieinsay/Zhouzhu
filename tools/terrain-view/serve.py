"""本机岛屿地形调查台。岩土、曲面求值与面积积分均来自同一份 C++ 床面。"""
import argparse
from collections import OrderedDict
from concurrent.futures import ThreadPoolExecutor
import gzip
import hashlib
from http.server import BaseHTTPRequestHandler, HTTPServer
import json
import math
import os
from pathlib import Path
import re
import struct
import sys
import threading
import zlib
from urllib.parse import parse_qs, urlsplit

if __name__=='__main__':
    # The study kernel performs its own small stencils. Keep array-library
    # worker stacks out of the viewer process unless explicitly configured.
    os.environ.setdefault('OPENBLAS_NUM_THREADS','1')
import numpy as np

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
GEN = ROOT/'extern/skyisle-gen'
DEFAULT = 'terrain-sample-v3'
REFORMED = 'terrain-sample-v4'
SHORES = 'terrain-sample-v5'
CHANNEL = 'terrain-sample-v6'
HISTORY = 'terrain-sample-v6-history'
SHORE_EVIDENCE = HERE/'evidence/shore'
CHANNEL_EVIDENCE = HERE/'evidence/channel'
LOWFLOW_EVIDENCE = HERE/'evidence/lowflow'
VERSION = 'hct-cover-profile-2'
STATIC = {'/': ('index.html','text/html; charset=utf-8'), '/terrain.html': ('index.html','text/html; charset=utf-8'),
          '/terrain.css': ('terrain.css','text/css; charset=utf-8'), '/terrain.js': ('terrain.js','text/javascript; charset=utf-8')}
STATIC.update({'/reach.html':('reach.html','text/html; charset=utf-8'),'/reach.js':('reach.js','application/javascript; charset=utf-8'),
               '/reach-geometry.js':('reach-geometry.js','application/javascript; charset=utf-8')})
STATIC.update({'/shore.html':('shore.html','text/html; charset=utf-8'), '/shore.js':('shore.js','text/javascript; charset=utf-8'),
               '/shore.css':('shore.css','text/css; charset=utf-8')})
STATIC.update({'/channel.html':('channel.html','text/html; charset=utf-8'),'/channel.js':('channel.js','text/javascript; charset=utf-8'),
               '/channel.css':('channel.css','text/css; charset=utf-8')})
STATIC.update({'/lowflow.html':('lowflow.html','text/html; charset=utf-8'),'/lowflow.js':('lowflow.js','text/javascript; charset=utf-8')})
LABELS = {SHORES:'河湖岸冲淤 · 新床面', REFORMED:'坡面输土后 · 重算床面', DEFAULT:'坡面输土前 · 构造岩面样板', 'terrain-sample':'第一版样板', 'seed42':'剧情行星',
          'shore-weather':'对照 · 只修风化','shore-river':'对照 · 风化与河岸','shore-lake':'对照 · 风化与湖岸',
          CHANNEL:'河槽复核 · v6 候选', HISTORY:'同床面 · 前期雨雪'}


def native(directory):
    sys.path.insert(0,str(GEN))
    import skyisle_gen
    skyisle_gen.__path__.insert(0,str(directory))
    from skyisle_gen import _core
    if getattr(_core,'TERRAIN_STUDY_VERSION',None)!=VERSION:
        raise RuntimeError('当前扩展缺少 TerrainStudy，请运行 Start-Web.ps1 构建调查台原生核')
    from skyisle_gen.web.water_source import Archive,published_bed
    return _core,Archive,published_bed


def number(values,key,default=None):
    value=float(values.get(key,default))
    if not math.isfinite(value):
        raise ValueError(f'{key} 必须为有限数')
    return value


def encode(data):
    return json.dumps(data,ensure_ascii=False,allow_nan=False,separators=(',',':')).encode()


def profile_points(path,count):
    if not 2<=len(path)<=3 or not 3<=count<=601 or not np.isfinite(path).all():
        raise ValueError('剖面需要 2～3 个有效位置')
    coords=np.asarray(path,dtype=float)
    length=np.linalg.norm(np.diff(coords,axis=0),axis=1)
    if min(length)<=1e-6:
        raise ValueError('请选两个不同的剖面位置')
    stations=np.r_[0.,np.cumsum(length)]
    distances=np.unique(np.r_[np.linspace(0.,stations[-1],count),stations])
    xy=np.column_stack([np.interp(distances,stations,coords[:,axis]) for axis in (0,1)])
    return distances,xy


class Terrain:
    def __init__(self,entry,modules,surveys):
        core,archive,read=modules
        self.entry=entry
        path=entry['path']
        with path.open('rb') as stream:
            self.sha=hashlib.file_digest(stream,'sha256').hexdigest()
        source=archive(path,b'ZWB1',entry['node'],entry['signature'])
        self.bed=read(source,entry['island'],{'num':{},'vec':{}})
        del source
        self.observations=None
        self.extra_stations=[]
        self.contact_profiles={}
        survey=surveys.get(self.sha)
        if survey is not None:
            with np.load(survey,allow_pickle=False) as data:
                if str(data['base_sha'])!=self.sha: raise ValueError('复算观测与床面指纹不同')
                edges,heights,hold=data['edges'],data['heights'],data['reserved']
                if (edges.ndim!=2 or edges.shape[1]!=2 or heights.shape!=(len(edges),4)
                        or hold.dtype!=np.bool_ or hold.shape!=(len(edges),) or not (hold.any() and (~hold).any())):
                    raise ValueError('复算观测格式或留出段无效')
                self.model=core.TerrainStudy(self.bed,edges[~hold].tolist(),heights[~hold].tolist())
                fine_sha=str(data['fine_sha'])
                comparison=survey.with_suffix('.sections.json')
                if comparison.is_file():
                    extra=json.loads(comparison.read_bytes())
                    if extra['base_sha256']==self.sha and extra['fine_sha256']==fine_sha:
                        self.extra_stations=extra['stations']
                coords=self.bed.view_mesh()['xyz'][:,[0,2]]
                self.observations=self.check_independent(coords,edges[hold],heights[hold],fine_sha,survey.stat().st_size)
                self.contact_profiles=self.register_contacts(coords,edges,heights,hold)
                for station in self.extra_stations:
                    if station['id'] in ('mantle','steep-cover'):
                        # Keep the original line and independent witness. Read the
                        # current candidate at the same three sites as registration.
                        a,b=np.asarray(station['line'])
                        mid=(a+b)*.5
                        normal=np.array([a[1]-b[1],b[0]-a[0]])*.15
                        sample=self.model.points(np.stack((mid-normal,mid,mid+normal)).tolist())
                        station.update(trial_departure_m=sample[1,8],largest_trial_slope_deg=sample[:,5].max())
        if self.observations is None:
            self.model=core.TerrainStudy(self.bed)
        self.cache=OrderedDict()
        self.map_lock=threading.Lock()
        self.scene=self.describe()

    def describe(self):
        e=self.entry
        extra_stations=list(self.extra_stations)
        cx,cy,cz=self.model.center
        xmin,ymin,zmin,xmax,ymax,zmax=self.model.bounds
        span=max(xmax-xmin,zmax-zmin)
        stations=[dict(id='island',name='全岛',x=cx,z=cz,span=span,
                       line=[[cx-span*.26,cz],[cx+span*.26,cz]])]
        level=None
        benchmark=None
        if (e['seed'],e['node'],e['island'])==(42,6068,1):
            points=json.loads((ROOT/'game/terrain_review/terrain_sample_points.json').read_bytes())['points']
            ids=['slope','channel','outlet','shore','streak','confluence']
            for ident,p in zip(ids,points):
                x,z,s=p['x'],p['z'],p['span_m']
                line=[[x-s*.32,z],[x+s*.32,z]]
                if ident=='shore':
                    line=[[23750.,-32605.],[23970.,-32262.]]
                stations.append(dict(id=ident,name=p['name'],x=x,z=z,span=s,line=line))
            evidence=json.loads((ROOT/'docs/water-evidence/20261202-terrain-shapes/measurements.json').read_bytes())['revised']
            is_reference=self.sha==evidence['source']['files']['bed-1.bin']['sha256']
            if is_reference or e.get('formation'):
                corner=evidence['view']['full_spill_edge_shape']['nearest_right_angle']
                x,z=corner['xz_m'][1]
                level=corner['surface_m'][1]
                corner_station=dict(id='corner',name='反馈直角',x=x,z=z,span=115,line=corner['xz_m'])
                stations.insert(1,corner_station)
                evidence_file=HERE/'spill-contacts.json'
                if is_reference and evidence_file.is_file():
                    controls=json.loads(evidence_file.read_bytes())
                    if controls['bed_sha256']==self.sha:
                        benchmark=self.check_contacts(controls,level)
                        profile=self.fine_corner_section(corner['xz_m'],controls['edges_xz_m'])
                        if profile:
                            corner_station['fine_section_m']=profile
            if e.get('formation') and e['source']==REFORMED:
                fixed=HERE/'registered-6068.sections.json'
                if fixed.is_file():
                    witness=json.loads(fixed.read_bytes())
                    if witness['base_sha256']==evidence['source']['files']['bed-1.bin']['sha256']:
                        for s in witness['stations']:
                            if s['id'] in ('mantle','rock','depression'):
                                spot={k:s[k] for k in ('id','name','x','z','span','line')}
                                if spot['id']=='rock':spot['name']='原露岩测点'
                                extra_stations.append(spot)
            if e.get('formation',{}).get('shore'):
                stations.append(e['formation']['shore'])
            if e.get('shore_review') or e.get('channel_review'):
                stations.append(dict(id='upper-bank',name='上方锯齿原位',x=23950.,z=-32350.,span=120,
                                     line=[[23891.,-32337.],[23949.,-32367.]]))
        index=2 if len(stations)>1 and stations[1]['id']=='corner' else 1
        stations[index:index]=extra_stations
        return dict(source=e['source'],label=e['label'],seed=e['seed'],node=e['node'],island=e['island'],
                    sha256=self.sha,bytes=e['path'].stat().st_size,format=e['format'],algorithm=VERSION,
                    origin=[cx,cy,cz],bounds=[xmin,ymin,zmin,xmax,ymax,zmax],counts=self.model.counts,
                    stations=stations,level=level,benchmark=benchmark,observations=self.observations,formation=e.get('formation'))

    def check_independent(self,coords,edges,heights,fine_sha,size):
        mid=coords[edges].mean(axis=1)
        samples=self.model.points(mid.tolist())
        if np.any(samples[:,0]<0):
            raise ValueError('留出点不在登记床面内')
        # Remove each resolution's endpoint chord: this compares sub-edge
        # shape, not the change in the entire island's elevation datum.
        measured=(heights[:,1]-heights[:,0])*.5+(heights[:,1]-heights[:,2])*.5
        before=np.abs(measured);after=np.abs(measured-samples[:,8])
        # Pick a repeatable unsurveyed site by location and coarse cover alone.
        # Its fine height and model error play no part in ranking the candidates.
        anchor=next((s for s in self.extra_stations if s['id']=='mantle'),None)
        if anchor:
            covered=np.flatnonzero(samples[:,1]>samples[:,3]+1e-8)
            if len(covered):
                dist=np.linalg.norm(mid[covered]-[anchor['x'],anchor['z']],axis=1)
                i=covered[np.argmin(dist)]
                self.extra_stations.append(dict(id='blind-cover',name='邻近土坡盲测',x=mid[i,0],z=mid[i,1],span=100,
                    line=coords[edges[i]].tolist(),measured_departure_m=measured[i],trial_departure_m=samples[i,8]))
        used,admissible,applied=self.model.observation_counts
        return dict(fine_sha256=fine_sha,bytes=size,registered=used,admissible=admissible,applied=applied,
                    held_out=len(edges),reference_mae_m=float(before.mean()),trial_mae_m=float(after.mean()),
                    improved=int(np.count_nonzero(before-after>.001)),worsened=int(np.count_nonzero(after-before>.001)),
                    reference_p90_m=float(np.percentile(before,90)),trial_p90_m=float(np.percentile(after,90)))

    def register_contacts(self,coords,edges,heights,hold):
        path=HERE/'spill-contacts.json'
        if not path.is_file(): return {}
        controls=json.loads(path.read_bytes())
        if controls['bed_sha256']!=self.sha: return {}
        pairs=coords[edges]
        centers=pairs.mean(axis=1)
        profiles={}
        for index,line in enumerate(np.asarray(controls['edges_xz_m'])):
            matches=np.flatnonzero(np.max(np.abs(centers-line.mean(axis=0)),axis=1)<1e-7)
            for i in matches:
                for order in ((0,1),(1,0)):
                    if np.max(np.abs(pairs[i,list(order)]-line))<1e-7:
                        h=heights[i,:3] if order==(0,1) else heights[i,2::-1]
                        profiles[index]=dict(fine_heights_m=h.tolist(),held_out=bool(hold[i]))
        return profiles

    def fine_corner_section(self,line,controls):
        # Retain the absolute fine elevations in A–B–C order. The chart
        # can then align the shared B solely for comparing section shapes.
        section=[]
        for start,end in zip(line,line[1:]):
            for i,profile in self.contact_profiles.items():
                pair=np.asarray(controls[i])
                h=profile['fine_heights_m']
                if np.max(np.abs(pair-[start,end]))<1e-7:
                    break
                if np.max(np.abs(pair-[end,start]))<1e-7:
                    h=h[::-1]
                    break
            else:
                return None
            section.extend(h if not section else h[1:])
        return section

    def check_contacts(self,controls,level):
        # Every original edge is a line of the canonical subdivision. These
        # seven nodes determine its entire piecewise-linear elevation trace.
        edges=np.asarray(controls['edges_xz_m'],dtype=float)
        coords=edges[:,0,None,:]+np.linspace(0,1,7)[None,:,None]*(edges[:,1,None,:]-edges[:,0,None,:])
        rows=self.model.points(coords.reshape(-1,2).tolist()).reshape(len(edges),7,-1)
        if np.any(rows[:,:,0]<0) or np.max(np.abs(rows[:,:,1]-level))>1e-7:
            raise ValueError('反馈共边和登记源床面不匹配')
        departure=np.max(np.abs(rows[:,:,2]-level),axis=1)
        tolerance=controls['relief_resolution_m']
        neighbors={}
        for i,(u,v) in enumerate(edges):
            neighbors.setdefault(tuple(u),[]).append((v,i))
            neighbors.setdefault(tuple(v),[]).append((u,i))
        corners=retained=0
        finer=[]
        for mid,other in neighbors.items():
            if len(other)!=2: continue
            (u,i),(v,j)=other
            a,b=u-mid,v-mid
            if abs(a@b)>1e-9*np.linalg.norm(a)*np.linalg.norm(b): continue
            corners+=1
            kept=bool(departure[i]<=tolerance and departure[j]<=tolerance)
            retained+=int(kept)
            if i in self.contact_profiles and j in self.contact_profiles:
                pair=[self.contact_profiles[i],self.contact_profiles[j]]
                relief=float(np.ptp([p['fine_heights_m'] for p in pair]))
                finer.append(dict(xz_m=list(mid),edge_ids=[i,j],candidate_still_level=kept,
                                  fine_relief_m=relief,profiles=pair))
        return dict(edges=len(edges),tolerance=tolerance,still_level=int((departure<=tolerance).sum()),
                    moved=int((departure>tolerance).sum()),max_departure=float(departure.max()),
                    anchors_error=float(np.max(np.abs(rows[:,[0,-1],8]))),right_angles=corners,still_right=retained,
                    fine_corners=finer,traces=[dict(moved=bool(d>tolerance),points=np.column_stack((xy,row[:,1:3])).tolist())
                            for d,xy,row in zip(departure,coords,rows)])

    def map(self,q):
        overview=q.get('mode','detail')=='overview'
        level=number(q,'level') if 'level' in q else None
        if overview:
            box=(0.,0.,1.,1.)
            level=None
        else:
            x,z,span=number(q,'x'),number(q,'z'),number(q,'span')
            if span<=0:
                raise ValueError('窗口宽度必须大于零')
            box=(x-span/2,z-span/2,x+span/2,z+span/2)
        key=(overview,box,level)
        with self.map_lock:
            if key in self.cache:
                self.cache.move_to_end(key)
                return self.cache[key]
            while True:
                try:
                    surface=self.model.map(box,overview,level if level is not None else math.nan)
                    break
                except (ValueError,RuntimeError) as error:
                    if overview or '调查范围过大' not in str(error) or span<=20:
                        raise
                    span*=.72
                    box=(x-span/2,z-span/2,x+span/2,z+span/2)
            vertices=surface.pop('vertices').astype('<f4',copy=False)
            faces=surface.pop('triangles').astype('<u4',copy=False)
            meta=dict(surface,version=1,stride=vertices.shape[1],source=self.sha,overview=overview,box=box,level=level,
                      vertices=len(vertices),triangles=len(faces),origin=self.model.center)
            info=encode(meta)
            payload=b''.join((struct.pack('<4sI',b'ZTV1',len(info)),info,b' '*(-len(info)%4),
                              memoryview(vertices).cast('B') if vertices.size else b'',
                              memoryview(faces).cast('B') if faces.size else b''))
            packed=gzip.compress(payload,compresslevel=1,mtime=0)
            self.cache[key]=packed
            if len(self.cache)>3:
                self.cache.popitem(last=False)
            return packed

    def profile(self,q):
        path=[list(map(float,v.split(','))) for v in q['line'].split(';')]
        if any(len(v)!=2 for v in path):
            raise ValueError('剖面端点需要 X 和 Z')
        dist,pts=profile_points(path,int(q.get('count',241)))
        data=self.model.points(pts.tolist())
        samples=[None if row[0]<0 else [float(row[1]),float(row[2]),float(row[3]),float(row[8])] for row in data]
        return dict(source=self.sha,line=path,distance=dist.tolist(),samples=samples)

    def probe(self,q):
        x,z=number(q,'x'),number(q,'z')
        row=self.model.points([[x,z]])[0]
        if row[0]<0:
            return dict(x=x,z=z,inside=False)
        return dict(x=x,z=z,inside=True,face=int(row[0]),reference=row[1],trial=row[2],rock=row[3],
                    reference_slope=row[4],trial_slope=row[5],strength=row[6],anchors=int(row[7]),delta=row[8],
                    lithology=['未登记','石灰岩','泥灰岩','辉长岩','蛇纹岩','浮石'][int(row[9])])

    def outlet(self,q):
        x,z,span=number(q,'x'),number(q,'z'),number(q,'span',200)
        base,trial,depth,trial_depth=self.model.outlet(x,z,span)
        return dict(source=self.sha,x=x,z=z,span=span,reference=base,trial=trial,
                    reference_depth=depth,trial_depth=trial_depth)


class Catalog:
    def __init__(self,roots,modules,extra_surveys=()):
        self.modules=modules
        self.entries={}
        self.datasets=[]
        self.active={}
        self.lock=threading.Lock()
        self.surveys={}
        default=HERE/'registered-6068.npz'
        for path in ([default] if default.is_file() else [])+list(extra_surveys):
            with np.load(path,allow_pickle=False) as data:
                self.surveys[str(data['base_sha'])]=path
        for name,root in roots.items():
            groups=[]
            for folder in sorted(root.glob('[0-9]*'),key=lambda p:(not p.name.isdecimal(),int(p.name) if p.name.isdecimal() else 0)):
                if not folder.name.isdecimal() or not (folder/'stamp.json').is_file():
                    continue
                stamp=json.loads((folder/'stamp.json').read_bytes())
                node=int(folder.name)
                if stamp['node']!=node:
                    raise ValueError(f'{folder} 的岛群号与登记戳不符')
                islands=[]
                for path in (folder/'watershed').glob('bed-*.bin'):
                    match=re.fullmatch(r'bed-(\d+)\.bin',path.name)
                    if not match:
                        continue
                    island=int(match.group(1))
                    with path.open('rb') as stream:
                        tag=stream.read(4)
                    entry=dict(source=name,label=LABELS.get(name,name),seed=stamp['run']['seed'],node=node,island=island,
                               path=path,signature=stamp['run']['island_sha1'],format=tag.decode('ascii',errors='replace'))
                    self.entries[name,node,island]=entry
                    islands.append(dict(id=island,ready=tag in (b'ZWB1',b'ZWB2',b'ZWB3')))
                if islands:
                    groups.append(dict(node=node,islands=sorted(islands,key=lambda v:v['id'])))
            if groups:
                self.datasets.append(dict(id=name,name=LABELS.get(name,name),groups=groups))
        if not self.entries:
            raise ValueError('所选目录中没有登记的床面包')
        self.shore_review=False
        self.shore_controls=[]
        self.channel_review=False
        self.lowflow_review=False
        self.lowflow_shared_images={}
        pair=(self.entries.get((REFORMED,6068,1)),self.entries.get((SHORES,6068,1)))
        receipt=SHORE_EVIDENCE/'report.json'
        if all(pair) and receipt.is_file():
            record=json.loads(receipt.read_bytes())
            def matches(entry,key):
                with entry['path'].open('rb') as stream:
                    return hashlib.file_digest(stream,'sha256').hexdigest()==record['beds'][key]['bed_sha256']
            self.shore_review=all(matches(e,k) for e,k in zip(pair,('before','after'),strict=True))
            for entry in pair:
                entry['shore_review']=self.shore_review
            for kind in ('weather','river','lake'):
                entry=self.entries.get(('shore-'+kind,6068,1))
                if entry and matches(entry,kind):
                    self.shore_controls.append(entry['source'])
        channel_pair=(self.entries.get((SHORES,6068,1)),self.entries.get((CHANNEL,6068,1)))
        receipt=CHANNEL_EVIDENCE/'report.json'
        if all(channel_pair) and receipt.is_file():
            record=json.loads(receipt.read_bytes())
            def channel_matches(entry,key):
                with entry['path'].open('rb') as stream:
                    return hashlib.file_digest(stream,'sha256').hexdigest()==record[key]['bed_sha256']
            self.channel_review=all(channel_matches(e,k) for e,k in zip(channel_pair,('before','after'),strict=True))
            for entry in channel_pair:entry['channel_review']=self.channel_review
        receipt=LOWFLOW_EVIDENCE/'report.json'
        pair=[self.entries.get((key,6068,1)) for key in (CHANNEL,HISTORY)]
        if all(pair) and receipt.is_file():
            evidence=json.loads(receipt.read_bytes())
            def matches_water(entry,row):
                folder=entry['path'].parent
                for filename,key in [('bed-1.bin','bed_sha256'),('weather.bin','weather_sha256'),('state-1.bin','checkpoint_sha256')]:
                    if not (folder/filename).is_file():return False
                    with (folder/filename).open('rb') as stream:
                        if hashlib.file_digest(stream,'sha256').hexdigest()!=row[key]:return False
                return True
            self.lowflow_review=all(matches_water(e,evidence[k]) for e,k in zip(pair,('empty','land'),strict=True))
            if self.lowflow_review:
                for day in evidence["map_days"]:
                    original=CHANNEL_EVIDENCE/f"after-{day}-frame-water.png"
                    if original.is_file():
                        with original.open("rb") as stream:checksum=hashlib.file_digest(stream,"sha256").hexdigest()
                        if checksum==evidence["empty"]["days"][str(day)]["map_sha256"]:
                            self.lowflow_shared_images[f"empty-{day}-frame-water.png"]=original
        # A change in any other formation setting would confound this comparison.
        before=self.entries.get((DEFAULT,6068,1));after=self.entries.get((REFORMED,6068,1))
        if before and after and before['seed']==after['seed']==42:
            option='island\tnum\twatershed.direct_creep\t'
            old=(before['path'].parent/'config.tsv').read_text('utf8').splitlines()
            new=(after['path'].parent/'config.tsv').read_text('utf8').splitlines()
            if old==[s for s in new if not s.startswith(option)] and [s for s in new if s.startswith(option)]==[option+'1.0']:
                before['formation']=dict(peer=REFORMED,after=False)
                after['formation']=dict(peer=DEFAULT,after=True)
                receipt=HERE/'evidence/formation-6068.json'
                if receipt.is_file():
                    audit=json.loads(receipt.read_bytes())
                    for entry,name in ((before,'before'),(after,'after')):
                        with entry['path'].open('rb') as f: sha=hashlib.file_digest(f,'sha256').hexdigest()
                        row=audit[name]
                        if sha==row['bed_sha256']:
                            entry['formation'].update(row['view'],rock_cover_m=row['ledge_cover_m'][1],
                                rock_turn_deg=row['ledge_bedrock_turn_deg'],
                                pools_25m2=row['opening']['frame']['retained']['small_basins_at_least_25m2'])

    def get(self,q):
        key=(q['source'],int(q['node']),int(q['island']))
        if key not in self.entries:
            raise KeyError('找不到此岛的精细床面')
        with self.lock:
            if key not in self.active:
                e=self.entries[key]
                if e['format'] not in ('ZWB1','ZWB2','ZWB3'):
                    raise ValueError('缺少床面实体，请核对 Git LFS')
                peer=(e.get('formation',{}).get('peer'),key[1],key[2])
                self.active={k:v for k,v in self.active.items() if k==peer}
                self.active[key]=Terrain(e,self.modules,self.surveys)
            return self.active[key]


def handler(catalog,reach_report=None):
    def load_reach():
        with reach_report.open("rb") as stream:
            data=stream.read()
            stat=os.fstat(stream.fileno())
        record=json.loads(data)
        assets={}
        for case in record["cases"]:
            entry=catalog.entries.get((case["source"],6068,1))
            if entry is None:raise ValueError("主槽对照缺少相应的登记床面")
            for name,sha in ((entry["path"],case["bed_sha256"]),(entry["path"].parent/"weather.bin",case["weather_sha256"])):
                with name.open("rb") as stream:
                    if hashlib.file_digest(stream,"sha256").hexdigest()!=sha:raise ValueError("主槽对照与床面或天气不符")
            for name,sha in case["assets"].items():
                if not re.fullmatch(r"[a-z0-9-]+\.png",name) or name in assets:
                    raise ValueError("主槽对照图片名称重复或无效")
                assets[name]=sha
        return (stat.st_mtime_ns,stat.st_size),data,assets
    reach=load_reach() if reach_report else None
    reach_lock=threading.Lock()
    def current_reach():
        nonlocal reach
        with reach_lock:
            stat=reach_report.stat()
            if (stat.st_mtime_ns,stat.st_size)!=reach[0]:reach=load_reach()
            return reach
    class Handler(BaseHTTPRequestHandler):
        def send(self,code,kind,data,compressed=False):
            self.send_response(code)
            self.send_header('Content-Type',kind)
            self.send_header('Content-Length',str(len(data)))
            self.send_header('Cache-Control','no-cache')
            if compressed:
                self.send_header('Content-Encoding','gzip')
            self.end_headers()
            self.wfile.write(data)

        def do_GET(self):
            parsed=urlsplit(self.path)
            try:
                if parsed.path in STATIC:
                    name,kind=STATIC[parsed.path]
                    return self.send(200,kind,(HERE/'static'/name).read_bytes())
                if parsed.path.startswith('/reach-data/') and reach_report is not None:
                    name=parsed.path.removeprefix('/reach-data/')
                    if name=='report.json':
                        return self.send(200,'application/json; charset=utf-8',current_reach()[1])
                    assets=reach[2]
                    if name in assets:
                        data=(reach_report.parent/name).read_bytes()
                        if hashlib.sha256(data).hexdigest()!=assets[name]:
                            return self.send(409,'text/plain; charset=utf-8','对照图与原始记录不符'.encode())
                        return self.send(200,'image/png',data)
                if parsed.path.startswith('/lowflow-data/') and catalog.lowflow_review:
                    name=parsed.path.removeprefix('/lowflow-data/')
                    if name=='report.json':
                        return self.send(200,'application/json; charset=utf-8',(LOWFLOW_EVIDENCE/name).read_bytes())
                    if name in ('fine-72-frame-water.png','year-72-frame-water.png') or re.fullmatch(r'(empty|land)-(72|79|85)-frame-water\.png',name):
                        asset=LOWFLOW_EVIDENCE/name
                        if not asset.is_file() and name in catalog.lowflow_shared_images:
                            asset=catalog.lowflow_shared_images[name]
                        payload=asset.read_bytes()
                        requested=parse_qs(parsed.query).get("sha",[])
                        if requested and requested!=[hashlib.sha256(payload).hexdigest()]:
                            return self.send(409,'text/plain; charset=utf-8','原位图已更新，请重新载入实测记录'.encode())
                        return self.send(200,'image/png',payload)
                if parsed.path.startswith('/shore-data/') and catalog.shore_review:
                    name=parsed.path.removeprefix('/shore-data/')
                    if name=='report.json':
                        return self.send(200,'application/json; charset=utf-8',(SHORE_EVIDENCE/name).read_bytes())
                    if re.fullmatch(r'(?:section|(?:before|after)-(?:frame|bank)-(?:water|classes|ground)|(?:river|lake)-(?:frame|bank))\.png',name):
                        return self.send(200,'image/png',(SHORE_EVIDENCE/name).read_bytes())
                if parsed.path.startswith('/channel-data/') and catalog.channel_review:
                    name=parsed.path.removeprefix('/channel-data/')
                    if name=='report.json':
                        return self.send(200,'application/json; charset=utf-8',(CHANNEL_EVIDENCE/name).read_bytes())
                    if name in ('v4-85-frame-ground.png','v4-85-frame-water.png'):
                        return self.send(200,'image/png',(SHORE_EVIDENCE/name.replace('v4-85-','before-')).read_bytes())
                    if re.fullmatch(r'(?:before|after)-(?:(?:72|74|79|85|94)-frame-water|85-frame-ground)\.png',name):
                        return self.send(200,'image/png',(CHANNEL_EVIDENCE/name).read_bytes())
                if parsed.path=='/api/catalog':
                    data=dict(service='zhouzhu-terrain',datasets=catalog.datasets,shore_review=catalog.shore_review,shore_controls=catalog.shore_controls,channel_review=catalog.channel_review,lowflow_review=catalog.lowflow_review,
                              default=CHANNEL if catalog.channel_review else REFORMED if (REFORMED,6068,1) in catalog.entries else DEFAULT)
                elif parsed.path in ('/api/scene','/api/mesh','/api/section','/api/probe','/api/outlet'):
                    q={k:v[-1] for k,v in parse_qs(parsed.query).items()}
                    terrain=catalog.get(q)
                    if parsed.path=='/api/mesh':
                        packet=terrain.map(q)
                        if 'gzip' in self.headers.get('Accept-Encoding',''):
                            return self.send(200,'application/octet-stream',packet,True)
                        return self.send(200,'application/octet-stream',gzip.decompress(packet))
                    if parsed.path=='/api/scene': data=terrain.scene
                    elif parsed.path=='/api/section': data=terrain.profile(q)
                    elif parsed.path=='/api/outlet': data=terrain.outlet(q)
                    else: data=terrain.probe(q)
                else:
                    return self.send(404,'application/json',encode(dict(error='未登记的页面或接口')))
                self.send(200,'application/json; charset=utf-8',encode(data))
            except (BrokenPipeError,ConnectionResetError,ConnectionAbortedError):
                pass
            except (ValueError,KeyError,OSError,IndexError,TypeError,zlib.error,struct.error) as error:
                self.send(400,'application/json; charset=utf-8',encode(dict(error=str(error))))
            except RuntimeError as error:
                self.send(422,'application/json; charset=utf-8',encode(dict(error=str(error))))
    return Handler


class TerrainHTTPServer(HTTPServer):
    """Reuse a few workers across clicks and aborted viewport requests."""
    request_queue_size=24

    def __init__(self,address,controller):
        self.workers=ThreadPoolExecutor(max_workers=4,thread_name_prefix='terrain-http')
        self.pending=threading.BoundedSemaphore(12)
        super().__init__(address,controller)

    def process_request(self,request,address):
        request.settimeout(20)
        self.pending.acquire()
        try:
            self.workers.submit(self.handle_client,request,address)
        except RuntimeError:
            self.pending.release()
            raise

    def handle_client(self,request,address):
        try:
            self.finish_request(request,address)
        except (ConnectionResetError,ConnectionAbortedError,BrokenPipeError):
            pass
        except Exception:
            self.handle_error(request,address)
        finally:
            try:
                self.shutdown_request(request)
            finally:
                self.pending.release()

    def server_close(self):
        super().server_close()
        self.workers.shutdown(wait=True)


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--port',type=int,default=8648)
    parser.add_argument('--native-dir',type=Path,default=ROOT/'build/terrain-lab/native-final')
    parser.add_argument('--reach-report',type=Path,help='在 /reach.html 打开与登记床面绑定的原机位主槽对照')
    parser.add_argument('--groups',action='append',default=[],metavar='ID=目录',help='追加本地生成的 groups 目录')
    parser.add_argument('--survey',action='append',type=Path,default=[],help='追加已绑定源床面指纹的独立复算观测')
    args=parser.parse_args()
    roots={key:ROOT/'game/planet'/key/'groups' for key in LABELS}
    if not roots[REFORMED].is_dir():
        roots[REFORMED]=ROOT/'build/terrain-sample-v4/groups'
    if not roots[SHORES].is_dir():
        roots[SHORES]=ROOT/'build/terrain-sample-v5/groups'
    if not roots[CHANNEL].is_dir():
        roots[CHANNEL]=ROOT/'build/terrain-sample-v6/groups'
    if not roots[HISTORY].is_dir():
        roots[HISTORY]=ROOT/'build/dry-season-6068/groups'
    for control in ('weather','river','lake'):
        roots['shore-'+control]=ROOT/'build/terrain-sample-v5/controls'/control/'groups'
    for source in args.groups:
        key,sep,folder=source.partition('=')
        if not sep or not re.fullmatch(r'[A-Za-z0-9_-]+',key) or not Path(folder).is_dir():
            parser.error('--groups 需要 ID=已有目录')
        roots[key]=Path(folder).resolve()
    catalog=Catalog(roots,native(args.native_dir.resolve()),args.survey)
    with TerrainHTTPServer(('127.0.0.1',args.port),handler(catalog,args.reach_report)) as server:
        print(f'岛屿地形调查台 http://127.0.0.1:{args.port}/',flush=True)
        server.serve_forever()

if __name__=='__main__':
    main()
