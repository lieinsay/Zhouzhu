"""把 6068 三个已验收水情封装为独立的 Godot 漫游项目。"""
import argparse
import hashlib
import json
import os
import shutil
import struct
import sys
import tempfile
import zipfile
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parents[2]
HERE = Path(__file__).resolve().parent
TOOLS = ROOT / 'tools'
STUDY = ROOT / 'build/valley-network-20261124'
EVIDENCE = ROOT / 'docs/water-evidence/20261124-regional-valley/observations.json'
GROUP = 'planet/seed42/groups/6068/'
ISLAND = 1
RIDER = ROOT / '.run/zhouzhu.run.xml'
PLAYABLE = ROOT / 'build/river-roam-6068-lake-shores'
DEFAULT_WATER_SOURCES = ROOT / 'docs/water-evidence/20261126-world-shores/playable-sources.json'
sys.path.insert(0, str(TOOLS))
from local_watershed_kernel import core
from local_water_surface_check import check_surface
from export_planet import WEATHER_TYPES


def read(path):
    return json.loads(path.read_text(encoding='utf-8'))


def encode(value):
    return (json.dumps(value, ensure_ascii=False, indent=2, allow_nan=False) + '\n').encode('utf-8')


def digest(path):
    with path.open('rb') as source:
        return hashlib.file_digest(source, 'sha256').hexdigest()


def publish_bytes(path, content):
    temporary=None
    try:
        with tempfile.NamedTemporaryFile(dir=path.parent,delete=False) as writer:
            temporary=Path(writer.name)
            writer.write(content)
        os.replace(temporary,path)
    finally:
        if temporary is not None:temporary.unlink(missing_ok=True)


def publish_pack(folder, phase, terrain, payload, world, weather):
    # An already running game keeps its old moment table while a new release
    # is being prepared. Select immutable pack files from that table.
    identity=hashlib.sha256()
    for entry in (terrain,world,weather,*payload):
        identity.update(struct.pack('<Q',len(entry)))
        identity.update(entry)
    path=folder/(phase+'-'+identity.hexdigest()[:24]+'.zip')
    if not path.is_file():
        with tempfile.NamedTemporaryFile(dir=folder,delete=False) as temporary:
            work=Path(temporary.name)
        try:
            with zipfile.ZipFile(work,'w',compression=zipfile.ZIP_DEFLATED,compresslevel=1) as pack:
                pack.writestr(GROUP+'terrain.bin',terrain)
                with pack.open(GROUP+'watershed.bin','w',force_zip64=sum(map(len,payload))>=2**31) as stream:
                    for chunk in payload:stream.write(chunk)
                pack.writestr(GROUP+'world.json',world)
                pack.writestr(GROUP+'weather.tsv',weather)
            try:os.replace(work,path)
            except PermissionError:
                if not path.is_file():raise
        finally:work.unlink(missing_ok=True)
    # The original phase filenames are also consumed by offline readers.
    with tempfile.NamedTemporaryFile(dir=folder,delete=False) as temporary:
        alias=Path(temporary.name)
    try:
        alias.unlink()
        try:os.link(path,alias)
        except OSError:shutil.copyfile(path,alias)
        os.replace(alias,folder/(phase+'.zip'))
    finally:alias.unlink(missing_ok=True)
    return path.name


def other_islands(text, record, island_field, downstream_field):
    """保留整段或整湖的原始明细，重排保留下来的编号及下游引用。"""
    header, blocks = [], []
    for line in text.splitlines():
        if line.split(maxsplit=1)[:1] == [record]:
            blocks.append([line.split(), []])
        elif blocks:
            blocks[-1][1].append(line)
        else:
            header.append(line)
    kept = [(row, details) for row, details in blocks if int(row[island_field]) != ISLAND]
    numbers = {int(row[1]): index for index, (row, _) in enumerate(kept)}
    for row, details in kept:
        row[1] = str(numbers[int(row[1])])
        downstream = int(row[downstream_field])
        if downstream >= 0:
            row[downstream_field] = str(numbers[downstream])
        header.append(' '.join(row))
        header.extend(details)
    return ('\n'.join(header) + '\n').encode('utf-8')


def mesh_at(bed, window):
    with np.load(bed / 'mesh.npz') as saved:
        state = dict(saved)
    state.update(read(bed / 'mesh.json'))
    with np.load(bed / 'final-passage-map.npz') as channels:
        ports = np.concatenate((channels['inlet'], channels['spring']))
    pins = np.union1d(ports, np.load(window / 'water-subdivision.npy'))
    return core.local_mesh_restore(state).hydraulic_mesh(pins.astype(int).tolist())


def update_raster(original, state, wet_triangles, lithology, source_ids, source_height, nearest):
    raw = bytearray(original)
    version, rows, cols, spacing, x0, z0 = struct.unpack_from('<IIIddd', raw, 4)
    if raw[:4] != b'ZZWG' or version != 8:
        raise ValueError('需要正式的 ZZWG v8 地形包')
    count = rows * cols
    def field(offset, dtype):
        return np.frombuffer(raw, dtype=dtype, count=count, offset=40+count*offset).reshape(rows, cols)
    height = field(0, '<f4')
    shore = field(4, '<f4')
    island_ids = field(8, 'u1')
    stream = field(10, 'u1')
    # The companion source network overrides the legacy river products on this island.
    # The M map still reads the raster. Mark the pixels reached by the clipped wet faces.
    target = (island_ids == ISLAND) & (shore > 0)
    np.testing.assert_array_equal(target, source_ids==ISLAND)
    height[target] = source_height[target]
    stream[target] = 0
    for offset, dtype in ((11,'u1'),(12,'<f4'),(16,'<u2'),(18,'<u2')):
        field(offset,dtype)[target] = 0
    nodes = state['nodes']
    grid = (nodes[:,:2] - [x0,z0]) / spacing
    actual = (np.abs(grid-np.rint(grid)).max(axis=1) < 1e-7)
    col, row = np.rint(grid[actual]).astype(int).T
    if not target[row, col].all():
        raise ValueError('实际源地形节点越出岛岸')
    height[row,col] = nodes[actual,2] + nodes[actual,3]
    # A shoreline vertex with no incident land triangle keeps its actual coarse
    # geological height. Extend the same land samples into the void edge padding.
    void = (source_ids < 0) & (island_ids == ISLAND)
    height[void] = height.ravel()[nearest[void]]
    # v8: fields through patch (2 bytes) total 30 bytes per grid cell.
    field(30,'u1')[row,col] = lithology[actual]
    # Source samples keep the 100-m overview from showing the preceding river course.
    center = wet_triangles[:,:,:2].mean(axis=1)
    col, row = np.floor((center-[x0,z0])/spacing + .5).astype(int).T
    valid = target[row,col]
    stream[row[valid],col[valid]] = 1
    return raw, height, shore, (x0,z0,spacing), int(actual.sum())


def update_far_lods(path, out, nodes, height, shore, grid):
    """保留各级远景的岸线和岛号，按原分块的最高点更新 6068 轮廓。"""
    data = bytearray(path.read_bytes())
    version, size = struct.unpack_from('<II', data, 4)
    if data[:4] != b'ZZLD' or version != 1:
        raise ValueError('远景包版本无效')
    entry = struct.Struct('<IfffHHHHQI')
    x0,z0,fine = grid
    rr,cc = np.nonzero(shore > 0)
    x = np.r_[x0+cc*fine,nodes[:,0]]
    z = np.r_[z0+rr*fine,nodes[:,1]]
    h = np.r_[height[rr,cc],nodes[:,2:4].sum(axis=1)]
    changed = 0
    for index in range(size):
        node,spacing,ox,oy,rows,cols,islands,_,start,nb = entry.unpack_from(data,12+index*entry.size)
        if node != 6068:
            continue
        col = np.floor((x-ox*1000)/spacing).astype(int)
        row = np.floor((z+oy*1000)/spacing).astype(int)
        valid = (col>=0)&(row>=0)&(col<cols)&(row<rows)
        peak = np.full(rows*cols, -np.inf)
        np.maximum.at(peak,row[valid]*cols+col[valid],h[valid])
        struct.pack_into('<f',data,start+24*ISLAND+16,float(nodes[:,2:4].sum(axis=1).max()))
        pos,cell = start+24*islands,0
        while pos < start+nb:
            tag = struct.unpack_from('<H',data,pos)[0]
            pos += 2
            length = tag & 0x7fff
            if tag & 0x8000:
                run = np.ndarray((length,),np.dtype([('h','<u2'),('cover','u1'),('island','u1')]),buffer=data,offset=pos)
                values = peak[cell:cell+length]
                use = (run['island']==ISLAND)&np.isfinite(values)
                run['h'][use] = np.clip(np.rint(values[use]),0,65535).astype(np.uint16)
                pos += 4*length
            cell += length
        if cell != rows*cols or pos != start+nb:
            raise ValueError('远景行程长度与索引不符')
        changed += 1
    if not changed:
        raise ValueError('远景包中缺少 6068')
    out.write_bytes(data)
    return changed


def weather_tsv(base, yearly, year):
    if year == 0:
        return base
    header = [line for line in base.decode('utf-8').splitlines() if line.startswith('#')]
    def col(name): return yearly[f'{name}_{year}']
    precip,temp,kind,wind,speed,sail,storm = [col(n) for n in ('precip_mm','temp_c','type','wind_from_deg','wind_ms','sailable','storm_event')]
    for day in range(len(precip)):
        header.append('\t'.join(map(str,(day,round(float(precip[day]),1),round(float(temp[day]),1),WEATHER_TYPES[int(kind[day])],round(float(wind[day])),round(float(speed[day]),1),int(sail[day]),int(storm[day])))))
    return ('\n'.join(header)+'\n').encode('utf-8')


def export_moment(phase, evidence, game, weather, stations, source_ids, source_height, nearest, water_sources=None):
    if water_sources is not None:
        proof=water_sources['snapshots'][phase]
        bed=ROOT/proof['source_bed_directory']
    else:
        prefix = '6068/marker/weather/6068/storm-half-hour'
        if phase == 'opening':
            key = prefix+'-hydraulic-end/native-85.3125/chronological/opening-acceptance.json'
        else:
            key = prefix+f'/native-85.3125/first-playable-year/{phase}-acceptance.json'
        proof = evidence['water'][key]
        bed = (STUDY/key).parent.parent
    window = ROOT/proof['native_window']
    if digest(bed/'mesh.npz') != proof['source_bed_sha256'] or digest(window/(phase+'.npz')) != proof['source_water_sha256']:
        raise ValueError(f'{phase} 床面或水面与归档实测不一致')
    if water_sources is not None:
        for path in (bed/'mesh.json',bed/'final-passage-map.npz',window/'water-subdivision.npy'):
            if digest(path)!=proof['hydraulic_inputs_sha256'][path.name]:
                raise ValueError(f'{phase} {path.name} 与建立水力网格时的来源不一致')
        if 'rock_registration_sha256' in water_sources and digest(bed/'registered-rock.json')!=water_sources['rock_registration_sha256']:
            raise ValueError(f'{phase} 与该床面的岩层调查记录不一致')
    mesh = mesh_at(bed, window)
    state = mesh.state(); nodes = state['nodes']
    with np.load(window/(phase+'.npz')) as frame:
        stage = mesh.dry_levels(); stage[frame['cells']] = frame['stage']
        volume = np.zeros_like(stage); volume[frame['cells']] = frame['volume']
        flux = frame['flow']
        inventory = float(frame['volume'].sum())
    faces = mesh.flow_surface_geometry(stage,volume,flux)
    surface_audit = check_surface(state,stage,volume,faces)
    current = mesh.surface_current(stage,volume,flux)[state['triangles'][:,3]]
    clipped_faces = core.watershed_wet_faces(faces)
    wet = clipped_faces[:,2:].reshape(-1,3,4)
    u,v,w = wet[:,0],wet[:,1],wet[:,2]
    area = .5*np.abs((v[:,0]-u[:,0])*(w[:,1]-u[:,1])-(v[:,1]-u[:,1])*(w[:,0]-u[:,0]))
    clipped = float(area @ (wet[:,:,3]-wet[:,:,2]).mean(axis=1))
    np.testing.assert_allclose(clipped,inventory,rtol=1e-9,atol=1e-5)
    original = ROOT/'game'/GROUP
    terrain,height,shore,grid,land_cells = update_raster((original/'terrain.bin').read_bytes(),state,wet[clipped_faces[:,1]!=3],np.asarray(mesh.node_lith()),source_ids,source_height,nearest)
    if phase == 'opening':
        lods = update_far_lods(ROOT/'game/planet/seed42/lods.bin',game/'planet/seed42/lods.bin',nodes,height,shore,grid)
        print(f'{lods} 个远景档，{land_cells} 个原生陆地格，{len(faces)} 个地形三角面',flush=True)
    day = int(proof['day']); hour = 7.5 if phase=='opening' else 12.
    world = read(original/'world.json')
    world['hydro'].update(watershed_snapshot=1,watershed_island=ISLAND,year=day//336,day_of_year=day%336,hour=hour)
    records = np.column_stack((faces,current)).astype('<f8',copy=False)
    material=proof.get('ground_material')
    if material is None:
        payload=[b'ZWS2'+struct.pack('<I',len(faces)),memoryview(records).cast('B')]
    else:
        stock_file=bed/'alluvium.npz'
        config_file=ROOT/material['configuration']
        if digest(stock_file)!=material['alluvium_sha256'] or digest(config_file)!=material['configuration_sha256']:
            raise ValueError(f'{phase} 地表岩土来源与该床面不一致')
        cover_scale=read(config_file)['config']['surface']['h_star_m']
        with np.load(stock_file) as stock:
            appearance=mesh.terrain_appearance(stock['thickness'],cover_scale)
            # The exposure law is nonlinear. Interpolate physical thickness at
            # the sample before turning it into a visible material fraction.
            appearance[:,3]=nodes[:,3]
            appearance[:,4]=np.minimum(stock['thickness'],nodes[:,3])
        corners=state['triangles'][:,:3].astype('<u4')
        if len(appearance)!=len(nodes) or len(corners)!=len(faces):
            raise ValueError('岩土顶点和地貌三角网不对应')
        payload=[b'ZWS4'+struct.pack('<IId',len(faces),len(nodes),cover_scale),memoryview(records).cast('B'),
                 memoryview(np.ascontiguousarray(corners)).cast('B'),memoryview(np.ascontiguousarray(appearance,dtype='<f4')).cast('B')]
        world['source']['ground_material_model']='sediment-thickness-and-fan-normals-v2'
    checksum=hashlib.sha256()
    for block in payload:checksum.update(block)
    surface_sha=checksum.hexdigest()
    world['source'].update(river_roam=phase,bed_sha256=proof['source_bed_sha256'],water_sha256=proof['source_water_sha256'],
                           water_surface_model='conservative-connected-surface-v2',surface_geometry_sha256=surface_sha,
                           current_model='signed-face-discharge-v1')
    if water_sources is not None:
        world['source']['terrain_model']=water_sources['terrain_model']
        if 'registered_initial' in water_sources:
            world['source']['initial_rock_sha256']=water_sources['registered_initial']['mesh_sha256']
    weather_bytes = weather_tsv((original/'weather.tsv').read_bytes(),weather,day//336)
    pack_file=publish_pack(game/'roam',phase,terrain,payload,encode(world),weather_bytes)
    # Independent readback points include both banks, the registered deep water,
    # the upper/lower trunk and dry interior ground well away from the valley.
    points = [[24790.,-32330.],[24709.375,-32309.375],[24834.375,-32421.875],*stations]
    for row in evidence['drainage']['g6068-marker-500-8']['largest']['stations'][::6]:
        points.append(row[1:3])
    for axis in (0,1):
        for position in (np.argmin(nodes[:,axis]),np.argmax(nodes[:,axis])):
            points.append(nodes[position,:2].tolist())
    points = np.array(points)
    ids = np.frombuffer(terrain,dtype='u1',count=height.size,offset=40+8*height.size).reshape(height.shape).astype(np.int16)
    queries = np.c_[points,np.full(len(points),ISLAND)]
    samples=core.watershed_geometry_probe(np.ascontiguousarray(height,dtype=np.float64),np.ascontiguousarray(ids),*grid,faces,queries)
    probes = [dict(x=float(x),z=float(z),bed=float(result[0]),depth=max(0.,float(result[1]-result[0]))) for (x,z),result in zip(points,samples)]
    vertices=faces[:,2:].reshape(-1,3,4)
    centres=vertices.mean(axis=1)
    current_probes=[]
    for target in [[24140.,-32210.],[24110.,-32250.],[24071.,-32302.],[24167.,-32174.]]:
        idx=int(np.argmin(np.sum((centres[:,:2]-target)**2,axis=1)))
        x,z,bed_z,stage_z=centres[idx]
        current_probes.append(dict(x=float(x),z=float(z),depth_m=max(0.,float(stage_z-bed_z)),
                              current_known=bool(current[idx,2] and stage_z>bed_z),
                              x_m_s=float(current[idx,0]),z_m_s=float(current[idx,1])))
    np.testing.assert_allclose(probes[0]['depth'],proof['player_footprint']['depth_at_original_player_m'],atol=1e-6)
    print(phase,day,hour,round(inventory),probes[0],flush=True)
    return dict(day=day,hour=hour,pack_file=pack_file,inventory_m3=inventory,wet_area_m2=float(area.sum()),triangles=len(faces),surface_audit=surface_audit,
                bed_sha256=proof['source_bed_sha256'],water_sha256=proof['source_water_sha256'],surface_geometry_sha256=surface_sha,
                current_probes=current_probes,ground_material_model=world['source'].get('ground_material_model',''),
                runoff_triangles=int(np.count_nonzero(faces[:,1]==3)),weather_label=WEATHER_TYPES[int(weather[f'type_{day//336}'][day%336])],
                rain_mm=float(weather[f'precip_mm_{day//336}'][day%336]),probes=probes)


def write_launchers(directory, game, exe, existing_only=False):
    relative = os.path.relpath(game,directory)
    entries=[('opening','开局暴雨'),('normal','平水'),('dry','枯水')]
    if existing_only:entries.append(('opening','开局试玩'))
    for phase,name in entries:
        path=directory/('6068-'+name+'.cmd')
        if existing_only and not path.is_file():continue
        cmd=f'@echo off\nstart "" "{exe}" --path "%~dp0{relative}" -- --river-phase={phase}\n'
        publish_bytes(path,cmd.replace('\n','\r\n').encode('ascii'))


def write_playable_launchers(out, game, exe):
    write_launchers(out, game, exe)
    if out != PLAYABLE:
        return
    for folder in ('river-roam-20261125','river-roam-fixed-20261125','river-roam-alluvium-6068',
                   'river-roam-6068-connected','river-roam-6068-waterline','river-roam-6068-lake-opening'):
        previous = ROOT / 'build' / folder
        marker = previous / 'game/roam/preview.id'
        if marker.is_file() and marker.read_text('ascii') == '6068-regional-valley':
            write_launchers(previous, game, exe, existing_only=True)


def prepare(out, water_sources_path=DEFAULT_WATER_SOURCES):
    import xml.etree.ElementTree as ET
    evidence = read(EVIDENCE)
    water_sources=read(water_sources_path) if water_sources_path is not None else None
    if water_sources is not None and (set(water_sources['snapshots'])!={'opening','normal','dry'} or
            water_sources['weather_sha256']!=evidence['input_receipts']['6068']['weather_sha256']):
        raise ValueError('三份水情须来自同一岛群的真实天气')
    if water_sources is not None and 'registered_initial' in water_sources:
        rock=water_sources['registered_initial'];directory=ROOT/rock['directory']
        record=read(directory/'source.json')
        if ((record['node'],record['island'],record['role'])!=(6068,ISLAND,'registered-initial-rock') or
                any(digest(directory/name)!=rock[key] or record.get(key)!=rock[key]
                    for name,key in [('mesh.npz','mesh_sha256'),('rock-adjustment.npz','adjustment_sha256')]) or
                digest(directory/'source.json')!=rock['receipt_sha256'] or record['initial_sha256']!=rock['initial_sha256'] or
                digest(STUDY/'6068/marker/common-input/initial.npz')!=rock['initial_sha256']):
            raise ValueError('早期岩层与6068原始岩土、登记材料或位置不一致')
    original = ROOT/'game'
    game = out/'game'
    if game.resolve() == original.resolve() or original.resolve() in game.resolve().parents:
        raise ValueError('试玩副本必须位于正式项目之外')
    game.mkdir(parents=True,exist_ok=True)
    if any(game.iterdir()) and not (game/'roam/preview.id').is_file():
        raise ValueError('目标目录已有其他项目')
    shutil.copytree(original,game,dirs_exist_ok=True,ignore=shutil.ignore_patterns('*.pdb','*.ilk','editor','shader_cache'))
    roam = game/'roam';roam.mkdir(exist_ok=True);(roam/'preview.id').write_text('6068-regional-valley',encoding='ascii')
    project=(original/'project.godot').read_text(encoding='utf-8')
    app_name='ZhouzhuRiverRoam6068'
    if water_sources is not None:app_name+='-'+water_sources['snapshots']['opening']['source_bed_sha256'][:10]
    project=project.replace('config/name="州渚"',f'config/name="{app_name}"')
    project=project.replace('DeveloperTools="*res://dev_tools.tscn"','DeveloperTools="*res://dev_tools.tscn"\nRiverRoam="*res://roam/session.gd"')
    if 'ZhouzhuRiverRoam6068' not in project or 'RiverRoam="' not in project: raise ValueError('游戏入口配置与预期不符')
    (game/'project.godot').write_text(project,encoding='utf-8')
    for script in ('session.gd','probe.gd'):
        shutil.copy2(HERE/script,roam/script)
    for name,tag,col,down in [('rivers.tsv','stem',5,2),('lakes.tsv','lake',2,4)]:
        (game/GROUP/name).write_bytes(other_islands((original/GROUP/name).read_text(encoding='utf-8'),tag,col,down))
    preserved_point = next(line.split() for line in (game/GROUP/'rivers.tsv').read_text(encoding='utf-8').splitlines() if line.startswith('point '))
    result={}
    source=ROOT/'build/local-watershed-source-cap-20261106/6068/weather.npz'
    if digest(source)!=evidence['input_receipts']['6068']['weather_sha256']:raise ValueError('源天气与归档不符')
    stations=[[24765.65154543469,-32360.909609879753],[26050.,-29150.],[28850.,-27550.],[22050.,-35450.],
              [24210.,-32230.],[23930.,-32230.]]
    with np.load(STUDY/'6068/marker/input/initial.npz') as condition:
        source_ids=condition['island_id'];source_height=condition['height']
    _,nearest=core.nearest_propagate((source_ids>=0).astype(np.uint8),max(source_ids.shape),100.,None)
    with np.load(source) as weather:
        for phase in ('opening','normal','dry'):
            result[phase]=export_moment(phase,evidence,game,weather,stations,source_ids,source_height,nearest,water_sources)
            result[phase]['neighbor_river_xz'] = [float(preserved_point[1]),float(preserved_point[2])]
    publish_bytes(roam/'moments.json',encode(result))
    exe=ET.parse(RIDER).find('.//configuration').get('RUN_PATH')
    write_playable_launchers(out, game, exe)
    print('可玩项目',game,flush=True)


if __name__ == '__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output',type=Path,default=PLAYABLE)
    parser.add_argument('--water-sources',type=Path,default=DEFAULT_WATER_SOURCES,
                        help='通过原位复核的地形和三份真实水情来源')
    options=parser.parse_args()
    prepare(options.output.resolve(),options.water_sources)
