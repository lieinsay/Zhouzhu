"""为长任务与只读量测选择同名的独立原生内核。"""
from pathlib import Path
import importlib.util,os,sys
ROOT=Path(__file__).resolve().parents[1]
GEN=ROOT/'extern/skyisle-gen'
if str(GEN) not in sys.path:sys.path.insert(0,str(GEN))
requested=os.environ.get('SKYISLE_LOCAL_KERNEL')
existing=sys.modules.get('skyisle_gen._core')
if requested and existing is None:
 spec=importlib.util.spec_from_file_location('skyisle_gen._core',requested)
 module=importlib.util.module_from_spec(spec);spec.loader.exec_module(module);sys.modules['skyisle_gen._core']=module
elif requested and Path(existing.__file__).resolve()!=Path(requested).resolve():
 raise RuntimeError('已加载另一原生内核；请在新进程开始时选择版本')
from skyisle_gen import _core as core
