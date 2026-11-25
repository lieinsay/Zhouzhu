"""从实机包截取的三角形复算浅水面积、地表存量和连续深水路径。仅需 NumPy。"""
import importlib.util
import json
from pathlib import Path

import numpy as np


HERE = Path(__file__).resolve().parent


def clip(polygon, axis, boundary, direction):
    if not polygon:
        return []
    result = []
    previous = polygon[-1]
    for vertex in polygon:
        a = (previous[axis] - boundary) * direction
        b = (vertex[axis] - boundary) * direction
        if (a > 0) != (b > 0):
            result.append(previous + (vertex - previous) * (a / (a - b)))
        if b > 0:
            result.append(vertex)
        previous = vertex
    return result


def integrate(polygon):
    area = volume = 0.
    for p, q in zip(polygon[1:-1], polygon[2:]):
        u, v = p - polygon[0], q - polygon[0]
        triangle = .5 * abs(u[0] * v[1] - u[1] * v[0])
        area += triangle
        volume += triangle * (polygon[0][2] + p[2] + q[2]) / 3.
    return np.array([area, volume])


def measure(faces, bounds):
    full_area = 0.
    wetted = np.zeros(2)
    shallow_area = 0.
    for vertices in faces:
        triangle = vertices[:, :3].copy()
        triangle[:, 2] = vertices[:, 3] - vertices[:, 2]
        polygon = list(triangle)
        for axis in (0, 1):
            polygon = clip(polygon, axis, bounds[0][axis], 1)
            polygon = clip(polygon, axis, bounds[1][axis], -1)
        full_area += integrate(polygon)[0]
        wetted += integrate(clip(polygon, 2, 0., 1))
        shallow_area += integrate(clip(clip(polygon, 2, .05, 1), 2, .20, -1))[0]
    return [full_area, wetted[0], shallow_area, wetted[1]]


def main():
    report = json.loads((HERE / 'results.json').read_text('utf8'))
    columns = ('polygon_area_m2', 'wet_area_m2', 'depth_5_to_20cm_area_m2', 'stock_m3')
    with np.load(HERE / 'site-geometry.npz') as data:
        cases = dict(report['published_site'], original_opening=report['original_published_site']['opening'])
        for phase, expected in cases.items():
            values = measure(data[phase], report['original_rectangle_xz_m'])
            np.testing.assert_allclose(values, [expected[c] for c in columns], rtol=1e-10, atol=1e-7)
            print(f'{phase}  5～20 厘米浅水 {values[2]:.1f} 平方米，地表存水 {values[3]:.1f} 立方米')
    verifier = HERE.parent / '20261124-deep-channel/verify.py'
    spec = importlib.util.spec_from_file_location('deep_route', verifier)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    normal = report['normal_deep_geometry']
    with np.load(HERE / 'normal-deep-witness.npz') as data:
        module.witnesses(data['triangle_xy'], data['triangle_bed'], data['head'], data['chords'], data['gate_xy'],
                         data['gate_width'], normal['certified_horizontal_lower_bound_m'], normal['constructed_deep_path_m'])
    print(f'平水期核实连续深过 3 米的水平长度 {normal["certified_horizontal_lower_bound_m"]:.1f} 米')


if __name__ == '__main__':
    main()
