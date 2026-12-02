"""逐群核对行星地形包，并可用同一 seed 和游戏配置重建每座岛群的河湖源数据。"""
import argparse
import collections
import concurrent.futures
import ctypes
import hashlib
import json
import os
from pathlib import Path
import random
import struct
import sys
import time
import zlib

import numpy as np

ROOT = Path(__file__).resolve().parents[1]
GEN = ROOT / 'extern/skyisle-gen'
sys.path.insert(0, str(GEN))


def digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def save(path, value):
    temporary = path.with_suffix('.tmp')
    temporary.write_text(json.dumps(value, ensure_ascii=False, allow_nan=False) + '\n', 'utf8')
    temporary.replace(path)


def read(path):
    return json.loads(path.read_text('utf8'))


def read_lods(path, groups):
    data = memoryview(path.read_bytes())
    magic, version, count = struct.unpack_from('<4sII', data)
    if magic != b'ZZLD' or version != 1:
        raise ValueError('远景包版本无效')
    layout = struct.Struct('<IfffHHHHQI')
    occupied_type = np.dtype([('height', '<u2'), ('cover_land', 'u1'), ('island', 'u1')])
    coverage = collections.defaultdict(list)
    total = occupied = 0
    for record in layout.iter_unpack(data[12:12+count*layout.size]):
        node, resolution, east, north, rows, cols, islands, _, pos, length = record
        end = pos + length
        if node >= groups or end > len(data) or pos < 12+count*layout.size or not np.isfinite(resolution+east+north) or resolution <= 0:
            raise ValueError(f'远景索引无效，岛群 {node}')
        metadata = np.frombuffer(data, '<f4', count=islands*6, offset=pos)
        if not np.isfinite(metadata).all():
            raise ValueError(f'远景岛屿高程参数无效，岛群 {node}')
        pos += metadata.nbytes
        n = 0
        blocks = bytearray()
        while pos < end:
            header, = struct.unpack_from('<H', data, pos)
            size = header & 0x7fff
            if size == 0 or n+size > rows*cols:
                raise ValueError(f'远景行程无效，岛群 {node}')
            pos += 2
            if header & 0x8000:
                blocks.extend(data[pos:pos+4*size])
                pos += 4*size
            n += size
        if pos != end or n != rows*cols:
            raise ValueError(f'远景格数无效，岛群 {node}')
        land = np.frombuffer(blocks, occupied_type)
        if np.any((land['cover_land'] & 15) == 0) or np.any(land['island'] >= islands):
            raise ValueError(f'陆格比例或岛号无效，岛群 {node}')
        total += n
        occupied += len(land)
        coverage[node].append(resolution)
    if set(coverage) != set(range(groups)) or any(len(v) != len(set(v)) for v in coverage.values()):
        raise ValueError('远景有缺失的岛群或重复档位')
    return dict(groups=groups, entries=count, raster_cells=total, land_cell_records=occupied,
                resolutions=dict(collections.Counter(res for items in coverage.values() for res in items)))


def island_config(path):
    tables = {'num': {}, 'vec': {}, 'str': {}}
    for line in path.read_text('utf8').splitlines():
        if not line.startswith('island\t'):
            continue
        _, kind, key, raw = line.split('\t', 3)
        if kind == 'num':
            tables[kind][key] = float(raw)
        elif kind == 'vec':
            tables[kind][key] = [float(x) for x in raw.split(',')]
        elif kind == 'str':
            tables[kind][key] = raw
        else:
            raise ValueError(f'未知配置类型 {kind}')
    return tables


def verify_planet_columns(path, run):
    data=memoryview(path.read_bytes())
    _,_,_,nodes,columns,_,header_size=struct.unpack_from('<4s6I',data)
    pos=28+header_size
    verified=[]
    with np.load(run/'s03_islands/islands.npz') as geology, np.load(run/'s04_climate/climate_islands.npz') as climate:
        for _ in range(columns):
            length=data[pos]
            name=bytes(data[pos+1:pos+1+length]).decode('utf8')
            pos+=length+1
            dtype=('<f4','<i4','<i2','u1')[data[pos]]
            values=np.frombuffer(data,dtype=dtype,offset=pos+1,count=nodes)
            pos+=1+values.nbytes
            stage,_,key=name.partition('.')
            source={'s03':geology,'s04':climate}.get(stage)
            if source is not None and key in source:
                np.testing.assert_array_equal(values,source[key].astype(dtype),err_msg=name)
                verified.append(name)
    if not {'s03.lat','s03.lon','s03.area_km2','s04.precip','s04.has_river'}.issubset(verified):
        raise ValueError('行星缺少核对地形与气候所需的原字段')
    return verified


def start_worker(run, config_path):
    global context, view, config, kernel
    from local_watershed_kernel import core
    from skyisle_gen.cli import _ctx_from_run
    from skyisle_gen.island.engine import planet_obj
    kernel = core
    context = _ctx_from_run(str(run))
    view = planet_obj(context)
    config = core.make_config(island_config(config_path))
    if os.name == 'nt':
        api=ctypes.windll.kernel32
        api.GetCurrentProcess.restype=ctypes.c_void_p
        api.SetPriorityClass.argtypes=(ctypes.c_void_p, ctypes.c_uint32)
        api.SetPriorityClass(api.GetCurrentProcess(),0x4000)


def inspect_group(node):
    from skyisle_gen.island import _node_inputs
    from skyisle_gen.island.engine import inputs
    started = time.monotonic()
    native_input = inputs(context, node, _node_inputs(context, node), full=True)
    row = kernel.audit_group_water(native_input, view, config, 1)
    row.update(node=node, seconds=round(time.monotonic()-started, 2))
    return row


def remaining_memory():
    if os.name != 'nt':
        return float('inf')
    class Memory(ctypes.Structure):
        _fields_ = [('size',ctypes.c_ulong), ('load',ctypes.c_ulong)] + [
            (name,ctypes.c_uint64) for name in ('ram','free','commit','free_commit','address','free_address','extended')]
    usage = Memory()
    usage.size = ctypes.sizeof(usage)
    if not ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(usage)):
        raise OSError('无法读取可用内存')
    return min(usage.free, usage.free_commit) / 2**30


def native_audit(run, planet, ids, directory, workers):
    rows = directory/'groups'
    rows.mkdir(exist_ok=True)
    pending = [i for i in ids if not (rows/f'{i}.json').is_file()]
    random.Random(42).shuffle(pending)
    tasks = {}
    with concurrent.futures.ProcessPoolExecutor(max_workers=workers, initializer=start_worker,
            initargs=(run, planet/'config.tsv')) as pool:
        while pending or tasks:
            if pending and len(tasks) < workers and (not tasks or remaining_memory() > 6.):
                i = pending.pop()
                tasks[pool.submit(inspect_group, i)] = i
            ready, _ = concurrent.futures.wait(tasks, timeout=.6, return_when=concurrent.futures.FIRST_COMPLETED)
            for future in ready:
                node = tasks.pop(future)
                try:
                    result = future.result()
                except MemoryError:
                    # Retry with less competing work; preserve completed groups.
                    if workers == 1:
                        raise
                    workers = max(1, workers-1)
                    pending.insert(0,node)
                    continue
                except Exception as exc:
                    save(rows/f'{node}.error.json',dict(node=node,error=str(exc)))
                    print(f'岛群 {node} 未通过生成检查：{exc}',flush=True)
                    continue
                if result['node'] != node:
                    raise ValueError('生成返回了其他岛群')
                save(rows/f'{node}.json',result)
                done = len(ids)-len(pending)-len(tasks)
                if done == len(ids) or done % 100 == 0:
                    print(f'已核对 {done}/{len(ids)} 群',flush=True)
    complete = [read(rows/f'{i}.json') for i in ids if (rows/f'{i}.json').is_file()]
    missing = [i for i in ids if not (rows/f'{i}.json').is_file()]
    columns = ('islands','land_cells','river_stems','river_points','basins','drawn_lakes','wet_basin_cells',
               'invalid_ground','invalid_river','invalid_lake','cycles_cut','flow_basins','daily_flow_samples',
               'invalid_basin_references','invalid_daily_flow')
    faults=('invalid_ground','invalid_river','invalid_lake','cycles_cut','invalid_basin_references','invalid_daily_flow')
    return dict(groups=len(complete), missing=missing, **{k:sum(row[k] for row in complete) for k in columns},
                groups_over_256_flow_basins=sum(row['flow_basins']>256 for row in complete),
                maximum_flow_basins_per_group=max((row['flow_basins'] for row in complete),default=0),
                maximum_relative_water_residual=max((row['maximum_relative_water_residual'] for row in complete),default=0.),
                violations=missing+[row['node'] for row in complete if any(row[k] for k in faults) or row['maximum_relative_water_residual']>1e-8])


def compare_installed_groups(planet, results):
    comparison={}
    for group in sorted((planet/'groups').iterdir()):
        if not group.is_dir() or not group.name.isdigit():
            continue
        source=results/'groups'/(group.name+'.json')
        if not source.is_file():
            continue
        measured=read(source)
        packed = group/'rivers.bin'
        if packed.is_file():
            data=packed.read_bytes()
            magic, length=struct.unpack_from('<4sQ',data)
            table=zlib.decompress(data[12:])
            if magic!=b'ZZR1' or len(table)!=length:
                raise ValueError(f'压缩河表长度或标识无效 {packed}')
            rivers=collections.Counter(line.split(None,1)[0] for line in table.decode('utf8').splitlines() if line.strip())
        else:
            with (group/'rivers.tsv').open(encoding='utf8') as f:
                rivers=collections.Counter(line.split(None,1)[0] for line in f if line.strip())
        with (group/'lakes.tsv').open(encoding='utf8') as f:
            lakes=sum(line.startswith('lake ') for line in f)
        shipped=[rivers['stem'],rivers['point'],lakes]
        regenerated=[measured['river_stems'],measured['river_points'],measured['basins']]
        comparison[group.name]=dict(shipped=shipped,regenerated=regenerated,match=shipped==regenerated)
    return comparison


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--planet',type=Path,default=ROOT/'game/planet/seed42')
    parser.add_argument('--output',type=Path,required=True)
    parser.add_argument('--native-run',type=Path,help='已生成同一行星的 run，核对按需近景源数据')
    parser.add_argument('--groups',nargs='+',type=int,help='定向复核指定群，缺省全星球')
    parser.add_argument('--workers',type=int,default=4)
    args=parser.parse_args()
    with (args.planet/'planet.bin').open('rb') as stream:
        magic,version,seed,count=struct.unpack('<4sIII',stream.read(16))
    if magic!=b'ZZPL' or version!=1 or not count or args.workers<1:
        parser.error('无效的行星包或并发数')
    args.output.mkdir(exist_ok=True,parents=True)
    receipt={name:digest(args.planet/name) for name in ('planet.bin','lods.bin','config.tsv')}
    if args.native_run:
        from local_watershed_kernel import core
        if read(args.native_run/'manifest.json')['seed']!=seed:
            parser.error('生成记录与游戏行星的种子不一致')
        receipt.update(kernel=digest(Path(core.__file__)),run_config=digest(args.native_run/'config.resolved.toml'))
    marker=args.output/'inputs.json'
    cached=marker.is_file()
    if cached and read(marker)!=receipt:
        parser.error('该输出属于另一份输入，请使用其他输出目录')
    save(marker,receipt)
    lod_receipt=args.output/'lods.json'
    result=dict(seed=seed,lods=read(lod_receipt) if cached and lod_receipt.is_file() else read_lods(args.planet/'lods.bin',count))
    save(args.output/'lods.json',result['lods'])
    print('已核对远景',result['lods'],flush=True)
    if args.native_run:
        ids=list(range(count)) if not args.groups else sorted(set(args.groups))
        if not ids or min(ids)<0 or max(ids)>=count:
            parser.error('岛群编号超出行星范围')
        result['matched_planet_columns']=verify_planet_columns(args.planet/'planet.bin',args.native_run)
        result['near']=native_audit(args.native_run.resolve(),args.planet.resolve(),ids,args.output,args.workers)
        result['installed_group_counts']=compare_installed_groups(args.planet,args.output)
    save(args.output/'results.json',result)
    print(result,flush=True)
    return int(bool(result.get('near',{}).get('violations')))


if __name__=='__main__':
    sys.exit(main())
