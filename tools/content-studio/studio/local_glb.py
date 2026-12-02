"""把 Astra 的静态道具几何描述写成自包含 glTF 2.0 二进制模型。"""
import argparse
import json
import math
import struct
from pathlib import Path

from .common import read_json

SHAPES = ('box', 'cylinder', 'ellipsoid', 'torus', 'lathe', 'mesh')
MAX_TRIANGLES = 100_000
VECTOR = {'type': 'array', 'items': {'type': 'number'}}
PARTS_SCHEMA = {
    'type': 'array', 'items': {
        'type': 'object', 'additionalProperties': False,
        'required': ['name', 'shape', 'center', 'size', 'rotation', 'color', 'roughness', 'metallic',
                     'profile', 'vertices', 'triangles'],
        'properties': {
            'name': {'type': 'string'}, 'shape': {'type': 'string', 'enum': list(SHAPES)},
            **{key: VECTOR for key in ('center', 'size', 'rotation', 'color')},
            'roughness': {'type': 'number'}, 'metallic': {'type': 'number'},
            'profile': {'type': 'array', 'items': VECTOR}, 'vertices': {'type': 'array', 'items': VECTOR},
            'triangles': {'type': 'array', 'items': {'type': 'array', 'items': {'type': 'integer'}}},
        },
    },
}
DESCRIPTION = ('parts 是模型的零件列表。每个零件有名称、形状、center [x,y,z]、size [宽,高,深]、'
               'rotation [x,y,z]（度）、color [r,g,b]（0 到 1）、roughness、metallic。'
               'Y 向上，以米为单位，物体底部接近 Y=0。box、cylinder、ellipsoid、torus 都是以原点为中心的单位尺寸，'
               '柱体沿 Y，圆环默认水平，可用 rotation 立起。lathe 的 profile 为局部 [半径, 高度] 序列，'
               '可从外底沿外壁向上、再沿内壁回落来构造中空容器。mesh 通过 vertices（三元组）和 triangles（从 0 开始的三元索引）描述自定义形体。'
               '无关的 profile、vertices、triangles 用空数组。隐蔽面按器物结构补全，保留孔、把手和构件间的空隙，材质分件。')


def number(value, low, high):
    if type(value) not in (int, float) or not low <= value <= high:
        raise ValueError('模型数值超出有效范围。')
    return float(value)


def vector(values, length, low, high):
    if not isinstance(values, list) or len(values) != length:
        raise ValueError(f'模型坐标需要 {length} 个数值。')
    return [number(value, low, high) for value in values]


def subtract(a, b):
    return tuple(x-y for x, y in zip(a, b))


def cross(a, b):
    return a[1]*b[2]-a[2]*b[1], a[2]*b[0]-a[0]*b[2], a[0]*b[1]-a[1]*b[0]


def box():
    points, faces = [], []
    for axis in range(3):
        for sign in (-1, 1):
            start = len(points)
            corners = [(-.5, -.5), (.5, -.5), (.5, .5), (-.5, .5)]
            for u, v in corners if sign > 0 else reversed(corners):
                point = [0, 0, 0]
                point[axis], point[(axis+1) % 3], point[(axis+2) % 3] = sign*.5, u, v
                points.append(point)
            faces.extend(((start, start+1, start+2), (start, start+2, start+3)))
    return points, faces


def rings(profile, steps=32, close=False):
    points, faces = [], []
    for radius, height in profile:
        points.extend((radius*math.cos(angle*math.tau/steps), height, radius*math.sin(angle*math.tau/steps))
                      for angle in range(steps))
    for lower in range(len(profile) if close else len(profile)-1):
        upper = (lower+1) % len(profile)
        for angle in range(steps):
            after = (angle+1) % steps
            a, b, c, d = lower*steps+angle, upper*steps+angle, upper*steps+after, lower*steps+after
            faces.extend(((a,b,c), (a,c,d)))
    return points, faces


def geometry(part):
    shape = part['shape']
    if shape == 'box':
        return box()
    if shape == 'cylinder':
        return rings([(0,-.5), (.5,-.5), (.5,-.5), (.5,.5), (.5,.5), (0,.5)])
    if shape == 'ellipsoid':
        angles = [math.pi*i/16 - math.pi/2 for i in range(17)]
        return rings([(.5*math.cos(angle), .5*math.sin(angle)) for angle in angles])
    if shape == 'torus':
        angles = [math.tau*i/16 for i in range(16)]
        return rings([(.38+.12*math.cos(angle), .12*math.sin(angle)) for angle in angles], close=True)
    if shape == 'lathe':
        profile = part['profile']
        if not 2 <= len(profile) <= 100:
            raise ValueError('旋转体的剖面需要 2～100 个点。')
        return rings([(number(r, 0, 100), number(h, -100, 100)) for r, h in
                      (vector(row, 2, -100, 100) for row in profile)])
    if shape != 'mesh':
        raise ValueError('无法识别几何类型。')
    vertices, faces = part['vertices'], part['triangles']
    if not 3 <= len(vertices) <= MAX_TRIANGLES*3 or not 1 <= len(faces) <= MAX_TRIANGLES:
        raise ValueError('自定义网格大小无效。')
    points = [vector(point, 3, -100, 100) for point in vertices]
    if any(len(face) != 3 or any(type(i) is not int or not 0 <= i < len(points) for i in face) for face in faces):
        raise ValueError('自定义网格包含无效三角索引。')
    return points, faces


def indexed_normals(points, faces):
    normals = [[0.,0.,0.] for _ in points]
    indices = []
    for a, b, c in faces:
        n = cross(subtract(points[b], points[a]), subtract(points[c], points[a]))
        if math.hypot(*n) < 1e-14:
            continue
        indices.extend((a,b,c))
        for index in (a,b,c):
            for axis in range(3):
                normals[index][axis] += n[axis]
    def unit(v):
        length = math.hypot(*v)
        return [value/length for value in v] if length else [0.,1.,0.]
    return [unit(n) for n in normals], indices


def rotation_quaternion(rot):
    a, b, c = (math.radians(x)/2 for x in rot)
    x, y, z, w = math.sin(a), math.sin(b), math.sin(c), math.cos(a)
    v, u = math.cos(b), math.cos(c)
    return [x*v*u-w*y*z, w*y*u+x*v*z, w*v*z-x*y*u, w*v*u+x*y*z]


def compile_glb(model):
    parts = model.get('parts') if isinstance(model, dict) else None
    if not isinstance(parts, list) or not 1 <= len(parts) <= 100:
        raise ValueError('模型需要 1～100 个有效零件。')
    buffer = bytearray()
    doc = dict(asset=dict(version='2.0', generator='Zhouzhu Codex asset drafts'),
               scene=0, scenes=[dict(nodes=[])], meshes=[], nodes=[], materials=[], accessors=[], bufferViews=[])

    def accessor(data, component, kind, count, target, **bounds):
        doc['bufferViews'].append(dict(buffer=0, byteOffset=len(buffer), byteLength=len(data), target=target))
        buffer.extend(data)
        doc['accessors'].append(dict(bufferView=len(doc['bufferViews'])-1, componentType=component,
                                     count=count, type=kind, **bounds))
        return len(doc['accessors'])-1

    total = 0
    for index, part in enumerate(parts):
        name = part['name'][:80]
        center = vector(part['center'], 3, -100, 100)
        size = vector(part['size'], 3, .0001, 100)
        quaternion = rotation_quaternion(vector(part['rotation'], 3, -360, 360))
        color = vector(part['color'], 3, 0, 1)
        material = dict(name=name, pbrMetallicRoughness=dict(baseColorFactor=[*color, 1.],
                    roughnessFactor=number(part['roughness'], 0, 1), metallicFactor=number(part['metallic'], 0, 1)))
        points, faces = geometry(part)
        normals, indices = indexed_normals(points, faces)
        total += len(indices)//3
        if not indices or total > MAX_TRIANGLES:
            raise ValueError('模型零件没有有效三角形，或总面数超过 10 万。')
        positions = b''.join(struct.pack('<3f', *point) for point in points)
        p = accessor(positions, 5126, 'VEC3', len(points), 34962,
                     min=[min(axis) for axis in zip(*points)], max=[max(axis) for axis in zip(*points)])
        n = accessor(b''.join(struct.pack('<3f', *normal) for normal in normals), 5126, 'VEC3', len(normals), 34962)
        i = accessor(struct.pack(f'<{len(indices)}I', *indices), 5125, 'SCALAR', len(indices), 34963)
        doc['meshes'].append(dict(name=name, primitives=[dict(attributes=dict(POSITION=p, NORMAL=n), indices=i, material=index)]))
        doc['materials'].append(material)
        doc['nodes'].append(dict(name=name, mesh=index, translation=center, rotation=quaternion, scale=size))
        doc['scenes'][0]['nodes'].append(index)

    doc['buffers'] = [dict(byteLength=len(buffer))]
    data = json.dumps(doc, ensure_ascii=False, separators=(',', ':')).encode('utf-8')
    data += b' ' * (-len(data) % 4)
    return (struct.pack('<4sIIII', b'glTF', 2, 28+len(data)+len(buffer), len(data), 0x4e4f534a)
            + data + struct.pack('<II', len(buffer), 0x004e4942) + buffer)


def write_glb(plan, output):
    data = compile_glb(plan)
    temporary = output.with_suffix('.tmp')
    try:
        temporary.write_bytes(data)
        temporary.replace(output)
    finally:
        temporary.unlink(missing_ok=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description='将《州渚》Codex 建模描述编译为 GLB')
    parser.add_argument('plan', type=Path)
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    write_glb(read_json(args.plan), args.output)
