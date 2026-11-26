"""将同一座岛两个独立分辨率的早期岩层登记到原网格。地形修正由原生内核执行。"""
import hashlib
import json
from pathlib import Path
import tempfile

import numpy as np


def file_hash(path):
    with path.open('rb') as file:
        return hashlib.file_digest(file, 'sha256').hexdigest()


def publish_json(path,value):
    with tempfile.NamedTemporaryFile(dir=path.parent,suffix='.tmp',mode='w',encoding='utf8',delete=False) as f:
        temporary=Path(f.name)
        json.dump(value,f,ensure_ascii=False,indent=2,allow_nan=False)
    try:
        temporary.replace(path)
    finally:
        temporary.unlink(missing_ok=True)


def condition_surveyed_rock(core, mesh, source_directory, surveys, pilot):
    source_directory=Path(source_directory)
    source=json.loads((source_directory/'source.json').read_text('utf8'))
    fingerprint=file_hash(source_directory/'initial.npz')
    raster=source['island_metadata']['raster']
    origin=np.asarray(raster['origin_km'])*[1000.,-1000.]+raster['res_m']*.5
    initial=mesh.state()
    heights=[]
    observations=[]
    for folder in map(Path,surveys):
        data=folder/'rock.npz'
        spec=json.loads((folder/'result.json').read_text('utf8'))
        spacing=float(spec['res_m'])
        if spec['source_initial_sha256']!=fingerprint or spec['node']!=source['island_metadata']['meta']['node'] or spec['island']!=source['island']:
            raise ValueError('早期岩层与要演化的岛屿初态不对应')
        if not 0.<spacing<raster['res_m'] or any(row['res_m']==spacing for row in observations):
            raise ValueError('两份早期岩层需要不同且更细的原生格距')
        if spec['source_model']!='early terrain minus initial loose thickness' or file_hash(data)!=spec['rock_sha256']:
            raise ValueError('早期岩面厚度来源或文件指纹不符')
        if not np.allclose(spec['org_center'],source['island_metadata']['islands'][source['island']]['center_km'],rtol=0,atol=1e-7):
            raise ValueError('早期岩层登记到了不同的岛屿中心')
        shift=(np.asarray(spec['new_center'])-spec['org_center'])*[1000.,-1000.]
        candidate=core.local_mesh_restore(initial)
        with np.load(data) as fields:
            if float(fields['res_m'])!=spacing:
                raise ValueError('岩层栅格与登记的格距不一致')
            x,z=fields['origin_xz']-shift
            ledger=candidate.condition_early_rock(fields['height'],fields['strat_top'],np.ascontiguousarray(fields['mask'],dtype=np.int16),
                                                    x,z,spacing,*origin,True,True)
        heights.append(candidate.state()['nodes'][:,2].copy())
        observations.append(dict(res_m=spacing,rock_sha256=spec['rock_sha256'],shift_xz_m=shift.tolist(),ledger=ledger))
    if len(heights)!=2:
        raise ValueError('需要同一座岛的两份独立岩层资料')
    receipt=dict(source_sha256=fingerprint,surveys=observations)
    if isinstance(pilot,(str,Path)):
        folder=Path(pilot)
        parent=folder/'parent-vertices.npz'
        state=mesh.state()
        if parent.is_file():
            with np.load(parent) as data:state['nodes']=data['nodes']
            receipt['pilot_sha256']=file_hash(parent)
        else:
            with np.load(folder/'mesh.npz') as data: state=dict(data)
            state.update(json.loads((folder/'mesh.json').read_text('utf8')))
            receipt['pilot_sha256']=file_hash(folder/'mesh.npz')
        pilot=core.local_mesh_restore(state)
    scale=float(source['config']['surface']['h_star_m'])
    receipt['method']='exposed-basin-rock-with-native-column-balance'
    receipt['ledger']=mesh.condition_exposed_basin_rock(*heights,pilot,scale)
    return receipt


def prepare_surveys(context, source_directory, spacings):
    from local_watershed_kernel import core
    from skyisle_gen.island import generate
    source_directory=Path(source_directory)
    source=json.loads((source_directory/'source.json').read_text('utf8'))
    fingerprint=file_hash(source_directory/'initial.npz')
    producer=file_hash(Path(core.__file__))
    cache_key=hashlib.sha256((fingerprint+file_hash(source_directory/'source.json')+producer).encode('ascii')).hexdigest()
    meta=source['island_metadata'];node=meta['meta']['node'];island=source['island']
    scale=float(meta['raster']['res_m'])
    if len(set(spacings))!=2 or any(not 0<s<scale for s in spacings):
        raise ValueError('两次岩层调查都需要比原地形更细，且格距不同')
    directories=[]
    for s in spacings:
        dest=source_directory/'rock-surveys'/(cache_key[:16]+f'-{s:g}m')
        dest.mkdir(exist_ok=True,parents=True)
        receipt=dest/'result.json';data=dest/'rock.npz'
        old=json.loads(receipt.read_text('utf8')) if receipt.is_file() else {}
        if old.get('source_initial_sha256')!=fingerprint or not data.is_file() or file_hash(data)!=old.get('rock_sha256'):
            native_limit=max(meta['raster']['rows'],meta['raster']['cols'],source['config'].get('grid_max',0))
            limit=int(np.ceil(native_limit*scale/s))
            settings=[*source['sets'],f'island.grid_max={limit}',f'island.terrain.erosion_max_cells={limit}']
            group=generate(context,node,res_m=float(s),steps=1,sets=settings,write=False,log=lambda *_:None)
            raster=group['json']['raster']
            if raster['res_m']!=s:raise ValueError('本次生成未达到登记的原生格距')
            land=group['island_id']==island
            iy,ix=np.nonzero(land)
            if not len(iy):raise ValueError('细格重建中缺少原岛')
            row=max(0,int(iy.min())-2);col=max(0,int(ix.min())-2)
            roi=np.s_[row:iy.max()+3,col:ix.max()+3]
            origin=np.array(raster['origin_km'])*[1000.,-1000.]+np.array([col+.5,row+.5])*s
            with tempfile.NamedTemporaryFile(dir=dest,suffix='.npz',delete=False) as file:
                tmp=Path(file.name)
            try:
                np.savez_compressed(tmp,height=group['height'][roi]-group['loose0_m'][roi],strat_top=group['strat_top'][roi],
                                    mask=land[roi],origin_xz=origin,res_m=float(s))
                tmp.replace(data)
            finally:
                tmp.unlink(missing_ok=True)
            record=dict(node=node,island=island,source_initial_sha256=fingerprint,rock_sha256=file_hash(data),res_m=s,
                        org_center=meta['islands'][island]['center_km'],new_center=group['json']['islands'][island]['center_km'],
                        source_model='early terrain minus initial loose thickness',producer_sha256=producer,settings=settings)
            publish_json(receipt,record)
        directories.append(str(dest.relative_to(source_directory)))
    publish_json(source_directory/'rock-surveys.json',dict(source_initial_sha256=fingerprint,directories=directories))
