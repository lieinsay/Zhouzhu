"""在同版生产GroupWorld中核对源水域；默认无头，--pixels使用屏外GPU窗口。"""
from pathlib import Path
import argparse,json,re,subprocess,time,sys,hashlib
ROOT=Path(__file__).resolve().parents[1]
def main():
 p=argparse.ArgumentParser(description=__doc__);p.add_argument('--package',type=Path,required=True);p.add_argument('--output',type=Path,required=True);p.add_argument('--pixels',action='store_true');p.add_argument('--timeout',type=int,default=300);p.add_argument('--render-freeze',type=Path,help='核对本轮共同冻结的DLL、取景脚本与水文内核版本')
 a=p.parse_args();out=a.output.resolve();package=a.package.resolve();out.mkdir(parents=True,exist_ok=True)
 manifest=json.loads((package/'manifest.json').read_text(encoding='utf-8'))
 for name,expected in manifest.items():
  if Path(name).name!=name or hashlib.sha256((package/name).read_bytes()).hexdigest()!=expected:raise ValueError(f'package manifest mismatch: {name}')
 rider=(ROOT/'.run/zhouzhu.run.xml').read_text(encoding='utf-8');exe=re.search('RUN_PATH="([^"]+)"',rider).group(1)
 command=[exe,'--path',str(ROOT/'game')]
 command+=['--position','-4000,-4000','--resolution','1600x900'] if a.pixels else ['--headless']
 command+=['--script','res://tests/watershed_view.gd','--',f'--package={package.as_posix()}',f'--output={out.as_posix()}']
 if a.pixels:command+=['--pixels']
 started=time.monotonic();timed_out=False
 extension_sha256=hashlib.sha256((ROOT/'game/bin/zhouzhu.windows.template_debug.x86_64.dll').read_bytes()).hexdigest()
 view_script_sha256=hashlib.sha256((ROOT/'game/tests/watershed_view.gd').read_bytes()).hexdigest()
 render_assets={name:ROOT/'game/shaders'/name for name in ('river.gdshader','lake.gdshader','water_optics.gdshaderinc')}
 render_asset_sha256={name:hashlib.sha256(path.read_bytes()).hexdigest() for name,path in render_assets.items()}
 render_freeze_sha256=None
 if a.render_freeze:
  frozen=a.render_freeze.read_bytes();freeze=json.loads(frozen);render_freeze_sha256=hashlib.sha256(frozen).hexdigest()
  if extension_sha256!=freeze['render_dll_sha256'] or view_script_sha256!=freeze['view_script_sha256']:raise ValueError('game DLL/view script differs from the shared render freeze')
  if 'render_asset_sha256' in freeze and render_asset_sha256!=freeze['render_asset_sha256']:raise ValueError('water optical shader differs from the shared render freeze')
  source=json.loads((package/'world.json').read_text(encoding='utf-8'))['source']
  if source.get('water_kernel_sha256')!=freeze['water_kernel_sha256']:raise ValueError('package water kernel differs from the shared render freeze')
 package_sha256={name:hashlib.sha256((package/name).read_bytes()).hexdigest() for name in ('terrain.bin','watershed.bin','weather.tsv','world.json','view.json')}
 with (out/'engine.log').open('wb') as log:
  proc=subprocess.Popen(command,cwd=ROOT,stdout=log,stderr=subprocess.STDOUT,creationflags=subprocess.CREATE_NO_WINDOW)
  (out/'run-start.json').write_text(json.dumps(dict(pid=proc.pid,command=command),indent=2),encoding='utf-8')
  try:code=proc.wait(timeout=a.timeout)
  except subprocess.TimeoutExpired:timed_out=True;proc.kill();proc.wait();code=124
 log=(out/'engine.log').read_text(encoding='utf-8',errors='replace');report={};metadata_normalized=False
 if (out/'game-report.json').exists():
  raw=(out/'game-report.json').read_text(encoding='utf-8')
  # Godot 4.4's serializer writes lower-case nonfinite tokens for unavailable
  # weather values. Normalize only JSON numeric tokens, preserving the raw file.
  normalized=re.sub(r'(?<=[:\s])(?:nan|inf|-inf)(?=\s*[,}\]])','null',raw)
  metadata_normalized=normalized!=raw
  if metadata_normalized:
   (out/'game-report.raw.json').write_text(raw,encoding='utf-8')
   (out/'game-report.json').write_text(normalized,encoding='utf-8')
  report=json.loads(normalized)
 checked=code or (2 if 'ERROR:' in log or not report.get('done') else 0)
 render_unchanged=extension_sha256==hashlib.sha256((ROOT/'game/bin/zhouzhu.windows.template_debug.x86_64.dll').read_bytes()).hexdigest() and view_script_sha256==hashlib.sha256((ROOT/'game/tests/watershed_view.gd').read_bytes()).hexdigest() and all(render_asset_sha256[name]==hashlib.sha256(path.read_bytes()).hexdigest() for name,path in render_assets.items())
 if not render_unchanged:checked=checked or 3
 result=dict(command=command,engine_exit=code,checked_exit=checked,timed_out=timed_out,wall_seconds=time.monotonic()-started,pixels=a.pixels,production_group_world=True,nonfinite_metadata_normalized=metadata_normalized,extension_sha256=extension_sha256,view_script_sha256=view_script_sha256,render_asset_sha256=render_asset_sha256,render_freeze_sha256=render_freeze_sha256,render_unchanged=render_unchanged,package_sha256=package_sha256)
 (out/'run.json').write_text(json.dumps(result,ensure_ascii=False,indent=2),encoding='utf-8');print(json.dumps(result,ensure_ascii=False));print(log[-2000:]);return checked
if __name__=='__main__':sys.exit(main())
