"""量精细床面、同址河槽断面、真正的外排鞍点及同网格无损格式开销。"""
import hashlib
import json
from pathlib import Path
import sys
import zlib

import numpy as np

ROOT = Path(__file__).resolve().parents[2]
BUILD = ROOT/"build/terrain-sample-v3"
sys.path.insert(0, str(ROOT/"extern/skyisle-gen"))
import skyisle_gen
skyisle_gen.__path__.insert(0, str(BUILD/"native-final"))
from skyisle_gen.web.water_source import Archive, published_bed
from skyisle_gen.web.water_view import measure_stations


def basin_outlet(mesh, xyz, triangles, point):
    # On a linear triangle each corner can be reached without rising above
    # the higher of that corner and the sample. From the corner use the native
    # minimax path to the actual island rim, not a cropped survey boundary.
    x, z, bed = point["x"], point["z"], point["bed_m"]
    corners = set()
    for chunk in np.array_split(triangles[:, :3], max(1, len(triangles)//65536)):
        a, b, c = xyz[chunk].transpose(1,0,2)
        bx, bz, cx, cz = b[:,0]-a[:,0], b[:,2]-a[:,2], c[:,0]-a[:,0], c[:,2]-a[:,2]
        det = bx*cz-bz*cx
        u = ((x-a[:,0])*cz-(z-a[:,2])*cx)/det
        v = (bx*(z-a[:,2])-bz*(x-a[:,0]))/det
        corners.update(chunk[(u>=-1e-10)&(v>=-1e-10)&(u+v<=1.+1e-10)].ravel().tolist())
    spill = max(bed, min(mesh.depression_at(k)["spill_level_m"] for k in corners))
    hits = np.flatnonzero(np.abs(xyz[:,1]-spill)<1e-7)
    return {"spill_m":spill, "unique_saddle_xz_m":xyz[hits[0],[0,2]].tolist() if len(hits)==1 else None,
            "vertices_at_spill":len(hits)}


def inspect(folder, locations):
    stamp = json.loads((folder/"stamp.json").read_bytes())
    path = folder/"watershed/bed-1.bin"
    archive = Archive(path, b"ZWB1", 6068, stamp["run"]["island_sha1"])
    ordinary_bytes = 56+len(zlib.compress(archive.raw, 1))
    mesh = published_bed(archive, 1, {"num":{}, "vec":{}})
    del archive
    view = mesh.view_mesh()
    xyz, tri = view["xyz"], view["triangles"]
    readings = measure_stations(locations, xyz, tri, None)
    return {"vertices":len(xyz), "triangles":len(tri), "bed_bytes":path.stat().st_size,
            "same_bed_ordinary_bytes":ordinary_bytes, "bed_sha256":hashlib.sha256(path.read_bytes()).hexdigest(),
            "group_bytes":sum(p.stat().st_size for p in folder.rglob("*") if p.is_file()),
            "formation":stamp.get("direct_formation"), "beds_m":{p["name"]:p["bed_m"] for p in readings},
            "outlet":basin_outlet(mesh, xyz, tri, readings[-1])}


def main():
    locations = json.loads((ROOT/"game/terrain_review/terrain_sample_points.json").read_bytes())["points"]
    locations += [{"name":f"河槽横向 {dx:+g} m", "x":25075.+dx, "z":-32393.75} for dx in (-12.5,12.5)]
    locations.append({"name":"原湖内固定点", "x":24531.25, "z":-32260.42})
    paths = {"reference":ROOT/"game/planet/seed42/groups/6068", "returned":ROOT/"game/planet/terrain-sample/groups/6068",
             "candidate":ROOT/"game/planet/terrain-sample-v3/groups/6068"}
    old_survey = ROOT/"build/terrain-sample/resolution-25/groups/6068"
    if (old_survey/"stamp.json").is_file():
        paths["returned_25m"] = old_survey
    result = {name:inspect(folder, locations) for name,folder in paths.items()}
    filename = BUILD/"terrain-measurements.json"
    filename.write_text(json.dumps(result, ensure_ascii=False, indent=2), encoding="utf-8")
    print(filename)


if __name__ == "__main__":
    main()
