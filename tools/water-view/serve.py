"""用舟渚子模块、登记的水文源和指定的本机行星目录启动岛群调试台。"""
import argparse
from pathlib import Path
import sys


def main():
    here = Path(__file__).resolve().parent
    root = here.parents[1]
    generator = root/"extern"/"skyisle-gen"
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, default=generator/"out")
    parser.add_argument("--port", type=int, default=8642)
    parser.add_argument("--native-dir", type=Path, help="core/build.py --extension-dir 的输出目录")
    parser.add_argument("--water-sources", type=Path, default=here/"sources.json")
    parser.add_argument("--water-cache", type=Path, default=root/"build/water-view-cache")
    args = parser.parse_args()
    sys.path.insert(0, str(generator))
    import skyisle_gen
    if args.native_dir:
        skyisle_gen.__path__.insert(0, str(args.native_dir.resolve()))
    from skyisle_gen import _core
    from skyisle_gen.web.water_view import VIEW_FORMAT
    if getattr(_core, "WATER_VIEW_FORMAT", None) != VIEW_FORMAT:
        parser.error("请用当前子模块的 core/build.py 编译流域视图扩展")
    from skyisle_gen.cli import main as run
    return run(["serve", "--host", "127.0.0.1", "--port", str(args.port), "--no-open",
                "--out", str(args.out.resolve()), "--water-sources", str(args.water_sources.resolve()),
                "--water-cache", str(args.water_cache.resolve())])


if __name__ == "__main__":
    raise SystemExit(main())
