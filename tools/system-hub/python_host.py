"""只给管理台启动的 Python 服务使用。管道关闭时走原脚本的 Ctrl+C 清理路径。"""
import _thread
import os
import runpy
import sys
import threading
from pathlib import Path


def watch_parent():
    os.read(0, 1)
    _thread.interrupt_main()


if __name__ == "__main__":
    sys.argv = sys.argv[1:]
    sys.path[0] = str(Path(sys.argv[0]).resolve().parent)
    threading.Thread(target=watch_parent, daemon=True).start()
    runpy.run_path(sys.argv[0], run_name="__main__")
