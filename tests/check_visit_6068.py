"""对照 P0 清单，检查逐岛路径的全部岛体、样板岛和两版天气的公共区间。"""

import hashlib
import json
from pathlib import Path
import struct
import sys
import zlib


def check(ok, field):
    if not ok:
        raise ValueError(f"与 P0 不符 {field}")


def weather(path, magic, spec, lengths):
    data = path.read_bytes()
    header = struct.Struct("<4sq40sI")
    version, group, config, size = header.unpack_from(data)
    check((version, group, config.decode()) == (magic, spec["group"], spec["island_sha1"]), path)
    raw = zlib.decompress(data[header.size:])
    check(len(raw) == size, "天气长度")
    fields = [raw[:32]]  # 四个 f64 标量
    pos = 32
    for n in lengths:
        check(struct.unpack_from("<I", raw, pos)[0] == n, "天气天数")
        pos += 4
        fields.append(raw[pos:pos + n * 8])
        pos += n * 8
    check(pos == len(raw), "天气尾部")
    return fields


def main(group):
    spec = json.loads((Path(__file__).parent / "fixtures/p0-6068-1-hydro2-v1.json").read_text())
    visit = spec["visit_6068"]
    new = group / "watershed"
    files = sorted(new.glob("island-*.zib"))
    check(len(files) == visit["island_count"], "岛体数量")
    rows = []
    for path in files:
        data = path.read_bytes()
        check(struct.unpack_from("<4sI", data) == (b"ZIB1", spec["body_version"]), path)
        rows.append(f"{path.name} {len(data)} {hashlib.sha256(data).hexdigest()}\n")
    digest = hashlib.sha256("".join(rows).encode("ascii")).hexdigest()
    check(digest == visit["island_list_sha256"], digest)
    name = f"island-{spec['island']}.zib"
    old = next(Path(item["path"]).parent for item in spec["inputs"] if Path(item["path"]).name == name)
    check((old / name).read_bytes() == (new / name).read_bytes(), name)
    n, prior = visit["current_days"], visit["antecedent_days"]
    history = weather(old / "weather.bin", spec["weather"].encode(), spec, [2016, 2016, n])
    current = weather(new / "weather.bin", visit["weather"].encode(), spec, [n, n, n, prior, prior])
    for i, key in enumerate(("标量", "首年降水", "首年气温", "参考气温")):
        check(history[i][:len(current[i])] == current[i], key)
    print(f"{len(files)} ZIB1 v{spec['body_version']} {digest}, {name} OK, ZWW1/ZWW2 {n}+{prior} OK")


if __name__ == "__main__":
    main(Path(sys.argv[1]))
