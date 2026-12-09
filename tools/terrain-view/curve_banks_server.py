"""岛屿地形调查台的独立曲线岸线样板。只读已登记的网页源。"""
import argparse
import gzip
import hashlib
from http.server import BaseHTTPRequestHandler,ThreadingHTTPServer
import json
from pathlib import Path
import re
import threading
from urllib.parse import urlsplit

HERE=Path(__file__).resolve().parent
ROOT=HERE.parents[1]
STATIC={"/":("banks.html","text/html"),"/banks.html":("banks.html","text/html"),
        "/banks.js":("banks.js","text/javascript"),"/banks.css":("banks.css","text/css")}


def handler(directory,group):
    variants={"natural":("曲线河心与连续岸坡",directory.parent/"natural-gallery"),
              "aligned":("岸线约束水量单元",directory.parent/"aligned-gallery"),
              "sections":("整段岸坡曲线",directory.parent/"ribbon-gallery"),
              "corners":("逐角倒圆对照",directory)}
    cached={};lock=threading.Lock();source_id=None
    def ready():
        return [key for key,(_,folder) in variants.items() if (folder/"report.json").is_file()]
    def current(key):
        nonlocal source_id
        with lock:
            file=variants[key][1]/"report.json";stamp=file.stat().st_mtime_ns
            if key in cached and cached[key][0]==stamp:return cached[key]
            raw=file.read_bytes();report=json.loads(raw)
            if (report["seed"],report["node"],report["island"])!=(42,6068,1):raise ValueError("样板岛登记不符")
            identity=report["source"]["bed"],report["source"]["weather"]
            if identity!=source_id:
                for name,digest in zip(("bed-1.bin","weather.bin"),identity,strict=True):
                    with (group/"watershed"/name).open("rb") as stream:
                        if hashlib.file_digest(stream,"sha256").hexdigest()!=digest:raise ValueError("参考床面或天气指纹不符")
                source_id=identity
            assets=report["assets"]
            if any(not re.fullmatch(r"[a-z0-9-]+\.png",n) or not re.fullmatch(r"[a-f0-9]{64}",s) for n,s in assets.items()):
                raise ValueError("曲线调查图集无效")
            cached[key]=(stamp,raw,gzip.compress(raw,compresslevel=1,mtime=0),assets)
            return cached[key]
    if not ready():raise ValueError("缺少已生成的曲线网页，请先制备源床面与切岸图。")
    current(ready()[0])
    class Handler(BaseHTTPRequestHandler):
        def send(self,code,mime,data,compressed=False):
            self.send_response(code);self.send_header("Content-Type",mime);self.send_header("Content-Length",str(len(data)))
            self.send_header("Cache-Control","no-cache")
            if compressed:self.send_header("Content-Encoding","gzip")
            self.end_headers();self.wfile.write(data)
        def do_GET(self):
            name=urlsplit(self.path).path
            try:
                if name in STATIC:
                    file,mime=STATIC[name];return self.send(200,mime+"; charset=utf-8",(HERE/"static"/file).read_bytes())
                if name=="/api/variants":
                    return self.send(200,"application/json; charset=utf-8",json.dumps([dict(id=k,label=variants[k][0]) for k in ready()],ensure_ascii=False).encode())
                if not name.startswith("/data/"):return self.send_error(404)
                parts=name.removeprefix("/data/").split("/")
                if len(parts)==1:key,asset=ready()[0],parts[0]
                elif len(parts)==2 and parts[0] in variants:key,asset=parts
                else:return self.send_error(404)
                _,raw,packed,assets=current(key)
                if asset=="report.json":
                    use="gzip" in self.headers.get("Accept-Encoding","")
                    return self.send(200,"application/json; charset=utf-8",packed if use else raw,use)
                if asset in assets:
                    data=(variants[key][1]/asset).read_bytes()
                    if hashlib.sha256(data).hexdigest()!=assets[asset]:raise ValueError("画面与源记录不符")
                    return self.send(200,"image/png",data)
                self.send_error(404)
            except (ValueError,OSError,KeyError) as e:
                if isinstance(e,(BrokenPipeError,ConnectionResetError)):return
                self.send(409,"text/plain; charset=utf-8",str(e).encode("utf8"))
        def log_message(self,*_):pass
    return Handler


if __name__=="__main__":
    p=argparse.ArgumentParser(description=__doc__);p.add_argument("--port",type=int,default=8665)
    p.add_argument("--data",type=Path,default=ROOT/"build/curve-shore-6068/published")
    p.add_argument("--group",type=Path,default=ROOT/"build/reach-review-6068/both-6m/groups/6068")
    a=p.parse_args()
    with ThreadingHTTPServer(("127.0.0.1",a.port),handler(a.data,a.group)) as server:
        print(f"曲线岸线网页 http://127.0.0.1:{a.port}/banks.html",flush=True);server.serve_forever()
