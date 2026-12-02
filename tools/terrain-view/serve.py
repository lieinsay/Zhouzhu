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
VERSION = 'hct-cover-profile-1'
STATIC = {'/': ('index.html','text/html; charset=utf-8'), '/terrain.html': ('index.html','text/html; charset=utf-8'),
          '/terrain.css': ('terrain.css','text/css; charset=utf-8'), '/terrain.js': ('terrain.js','text/javascript; charset=utf-8')}
LABELS = {DEFAULT:'构造岩面样板', 'terrain-sample':'第一版样板', 'seed42':'剧情行星'}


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
        survey=surveys.get(self.sha)
        if survey is not None:
            with np.load(survey,allow_pickle=False) as data:
                if str(data['base_sha'])!=self.sha: raise ValueError('复算观测与床面指纹不同')
                edges,heights,hold=data['edges'],data['heights'],data['reserved']
                if (edges.ndim!=2 or edges.shape[1]!=2 or heights.shape!=(len(edges),4)
                        or hold.dtype!=np.bool_ or hold.shape!=(len(edges),) or not (hold.any() and (~hold).any())):
                    raise ValueError('复算观测格式或留出段无效')
                self.model=core.TerrainStudy(self.bed,edges[~hold].tolist(),heights[~hold].tolist())
                self.observations=self.check_independent(edges[hold],heights[hold],str(data['fine_sha']),survey.stat().st_size)
            comparison=survey.with_suffix('.sections.json')
            if comparison.is_file():
                extra=json.loads(comparison.read_bytes())
                if extra['base_sha256']==self.sha and extra['fine_sha256']==self.observations['fine_sha256']:
                    self.extra_stations=extra['stations']
        if self.observations is None:
            self.model=core.TerrainStudy(self.bed)
        self.cache=OrderedDict()
        self.map_lock=threading.Lock()
        self.scene=self.describe()

    def describe(self):
        e=self.entry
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
            if self.sha==evidence['source']['files']['bed-1.bin']['sha256']:
                corner=evidence['view']['full_spill_edge_shape']['nearest_right_angle']
                x,z=corner['xz_m'][1]
                level=corner['surface_m'][1]
                stations.insert(1,dict(id='corner',name='反馈直角',x=x,z=z,span=115,line=corner['xz_m']))
                evidence_file=HERE/'spill-contacts.json'
                if evidence_file.is_file():
                    controls=json.loads(evidence_file.read_bytes())
                    if controls['bed_sha256']==self.sha:
                        benchmark=self.check_contacts(controls,level)
        index=2 if len(stations)>1 and stations[1]['id']=='corner' else 1
        stations[index:index]=self.extra_stations
        return dict(source=e['source'],label=e['label'],seed=e['seed'],node=e['node'],island=e['island'],
                    sha256=self.sha,bytes=e['path'].stat().st_size,format=e['format'],algorithm=VERSION,
                    origin=[cx,cy,cz],bounds=[xmin,ymin,zmin,xmax,ymax,zmax],counts=self.model.counts,
                    stations=stations,level=level,benchmark=benchmark,observations=self.observations)

    def check_independent(self,edges,heights,fine_sha,size):
        coords=self.bed.view_mesh()['xyz'][:,[0,2]]
        samples=self.model.points(coords[edges].mean(axis=1).tolist())
        if np.any(samples[:,0]<0):
            raise ValueError('留出点不在登记床面内')
        # Remove each resolution's endpoint chord: this compares sub-edge
        # shape, not the change in the entire island's elevation datum.
        measured=(heights[:,1]-heights[:,0])*.5+(heights[:,1]-heights[:,2])*.5
        before=np.abs(measured);after=np.abs(measured-samples[:,8])
        used,admissible,applied=self.model.observation_counts
        return dict(fine_sha256=fine_sha,bytes=size,registered=used,admissible=admissible,applied=applied,
                    held_out=len(edges),reference_mae_m=float(before.mean()),trial_mae_m=float(after.mean()),
                    reference_p90_m=float(np.percentile(before,90)),trial_p90_m=float(np.percentile(after,90)))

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
        for mid,other in neighbors.items():
            if len(other)!=2: continue
            (u,i),(v,j)=other
            a,b=u-mid,v-mid
            if abs(a@b)>1e-9*np.linalg.norm(a)*np.linalg.norm(b): continue
            corners+=1
            retained+=int(departure[i]<=tolerance and departure[j]<=tolerance)
        return dict(edges=len(edges),tolerance=tolerance,still_level=int((departure<=tolerance).sum()),
                    moved=int((departure>tolerance).sum()),max_departure=float(departure.max()),
                    anchors_error=float(np.max(np.abs(rows[:,[0,-1],8]))),right_angles=corners,still_right=retained,
                    traces=[dict(moved=bool(d>tolerance),points=np.column_stack((xy,row[:,1:3])).tolist())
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
        self.active=None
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
                    islands.append(dict(id=island,ready=tag in (b'ZWB1',b'ZWB2')))
                if islands:
                    groups.append(dict(node=node,islands=sorted(islands,key=lambda v:v['id'])))
            if groups:
                self.datasets.append(dict(id=name,name=LABELS.get(name,name),groups=groups))
        if not self.entries:
            raise ValueError('所选目录中没有登记的床面包')

    def get(self,q):
        key=(q['source'],int(q['node']),int(q['island']))
        if key not in self.entries:
            raise KeyError('找不到此岛的精细床面')
        with self.lock:
            if self.active is None or self.active[0]!=key:
                e=self.entries[key]
                if e['format'] not in ('ZWB1','ZWB2'):
                    raise ValueError('缺少床面实体，请核对 Git LFS')
                self.active=(key,Terrain(e,self.modules,self.surveys))
            return self.active[1]


def handler(catalog):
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
                if parsed.path=='/api/catalog':
                    data=dict(service='zhouzhu-terrain',datasets=catalog.datasets,default=DEFAULT)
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
    parser.add_argument('--groups',action='append',default=[],metavar='ID=目录',help='追加本地生成的 groups 目录')
    parser.add_argument('--survey',action='append',type=Path,default=[],help='追加已绑定源床面指纹的独立复算观测')
    args=parser.parse_args()
    roots={key:ROOT/'game/planet'/key/'groups' for key in LABELS}
    for source in args.groups:
        key,sep,folder=source.partition('=')
        if not sep or not re.fullmatch(r'[A-Za-z0-9_-]+',key) or not Path(folder).is_dir():
            parser.error('--groups 需要 ID=已有目录')
        roots[key]=Path(folder).resolve()
    catalog=Catalog(roots,native(args.native_dir.resolve()),args.survey)
    with TerrainHTTPServer(('127.0.0.1',args.port),handler(catalog)) as server:
        print(f'岛屿地形调查台 http://127.0.0.1:{args.port}/',flush=True)
        server.serve_forever()

if __name__=='__main__':
    main()
