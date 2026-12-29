"""Writes the high-density benchmark scene (adaptive rendering plan, section 3.1) into a project, made if the folder
has none:

    python tools/benchmarks/make_high_density.py <project root>

It makes three generated meshes under assets/meshes/Benchmark (no third-party art):
  Rock.glb  - a noisy icosphere, 81,920 triangles, two materials (top and bottom halves)
  Knot.glb  - a torus knot tube, 73,728 triangles, one material
  Cards.glb - 400 loose foliage-like cards, 800 triangles (too small and too open to decimate)
and assets/scenes/Benchmarks/HighDensity.hescene with 576 of them on a 24 x 24 grid around a fixed camera, a
ground and a shadowing sun, plus ManyInstances.hescene with 4,096 small cubes (many identical draws) and ManyLights.hescene with 256 point
lights over 1,024 cubes. Rerunning overwrites those files only.
"""
import json
import math
import os
import random
import struct
import sys


def write_glb(path, parts):
    """parts: list of (positions, normals, uvs, indices, colour) with shared nothing; one primitive each."""
    blob = bytearray()
    views, accessors, primitives, materials = [], [], [], []

    def add(data, fmt, count, kind, target, comp, minmax=None):
        while len(blob) % 4:
            blob.append(0)
        offset = len(blob)
        blob.extend(struct.pack('<' + fmt * (len(data) // len(fmt)) if len(fmt) == 1 else fmt, *data))
        views.append({'buffer': 0, 'byteOffset': offset, 'byteLength': len(blob) - offset, 'target': target})
        acc = {'bufferView': len(views) - 1, 'componentType': comp, 'count': count, 'type': kind}
        if minmax:
            acc['min'], acc['max'] = minmax
        accessors.append(acc)
        return len(accessors) - 1

    for positions, normals, uvs, indices, colour in parts:
        flat = [c for p in positions for c in p]
        lo = [min(p[k] for p in positions) for k in range(3)]
        hi = [max(p[k] for p in positions) for k in range(3)]
        pa = add(flat, 'f', len(positions), 'VEC3', 34962, 5126, (lo, hi))
        na = add([c for n in normals for c in n], 'f', len(normals), 'VEC3', 34962, 5126)
        ua = add([c for u in uvs for c in u], 'f', len(uvs), 'VEC2', 34962, 5126)
        ia = add(indices, 'I', len(indices), 'SCALAR', 34963, 5125)
        materials.append({'pbrMetallicRoughness': {'baseColorFactor': colour + [1.0], 'metallicFactor': 0.0,
                                                   'roughnessFactor': 0.8}})
        primitives.append({'attributes': {'POSITION': pa, 'NORMAL': na, 'TEXCOORD_0': ua}, 'indices': ia,
                           'material': len(materials) - 1})
    gltf = {'asset': {'version': '2.0', 'generator': 'Hephaestus make_high_density.py'}, 'scene': 0,
            'scenes': [{'nodes': [0]}], 'nodes': [{'mesh': 0}], 'meshes': [{'primitives': primitives}],
            'materials': materials, 'buffers': [{'byteLength': len(blob)}], 'bufferViews': views,
            'accessors': accessors}
    text = json.dumps(gltf, separators=(',', ':')).encode()
    text += b' ' * ((4 - len(text) % 4) % 4)
    while len(blob) % 4:
        blob.append(0)
    with open(path, 'wb') as f:
        f.write(struct.pack('<III', 0x46546C67, 2, 12 + 8 + len(text) + 8 + len(blob)))
        f.write(struct.pack('<II', len(text), 0x4E4F534A) + text)
        f.write(struct.pack('<II', len(blob), 0x004E4942) + blob)


def normalise(v):
    l = math.sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]) or 1.0
    return (v[0] / l, v[1] / l, v[2] / l)


def vertex_normals(positions, indices):
    acc = [[0.0, 0.0, 0.0] for _ in positions]
    for t in range(0, len(indices), 3):
        a, b, c = (positions[i] for i in indices[t:t + 3])
        u = (b[0] - a[0], b[1] - a[1], b[2] - a[2])
        v = (c[0] - a[0], c[1] - a[1], c[2] - a[2])
        n = (u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0])
        for i in indices[t:t + 3]:
            for k in range(3):
                acc[i][k] += n[k]
    return [normalise(n) for n in acc]


def rock():
    t = (1 + math.sqrt(5)) / 2
    verts = [normalise(v) for v in [(-1, t, 0), (1, t, 0), (-1, -t, 0), (1, -t, 0), (0, -1, t), (0, 1, t), (0, -1, -t),
                                    (0, 1, -t), (t, 0, -1), (t, 0, 1), (-t, 0, -1), (-t, 0, 1)]]
    faces = [(0, 11, 5), (0, 5, 1), (0, 1, 7), (0, 7, 10), (0, 10, 11), (1, 5, 9), (5, 11, 4), (11, 10, 2), (10, 7, 6),
             (7, 1, 8), (3, 9, 4), (3, 4, 2), (3, 2, 6), (3, 6, 8), (3, 8, 9), (4, 9, 5), (2, 4, 11), (6, 2, 10),
             (8, 6, 7), (9, 8, 1)]
    for _ in range(6):
        cache, out = {}, []

        def mid(a, b):
            key = (min(a, b), max(a, b))
            if key not in cache:
                pa, pb = verts[a], verts[b]
                verts.append(normalise(((pa[0] + pb[0]) / 2, (pa[1] + pb[1]) / 2, (pa[2] + pb[2]) / 2)))
                cache[key] = len(verts) - 1
            return cache[key]
        for a, b, c in faces:
            ab, bc, ca = mid(a, b), mid(b, c), mid(c, a)
            out += [(a, ab, ca), (b, bc, ab), (c, ca, bc), (ab, bc, ca)]
        faces = out

    def bump(p):
        return 1.0 + 0.12 * math.sin(3.1 * p[0] + 1.3) * math.sin(2.7 * p[1]) + 0.05 * math.sin(9.0 * p[2] + 4 * p[0]) \
            + 0.02 * math.sin(23.0 * p[1] + 7 * p[2])
    positions = [(p[0] * bump(p), p[1] * bump(p) * 0.8, p[2] * bump(p)) for p in verts]
    uvs = [(0.5 + math.atan2(p[2], p[0]) / (2 * math.pi), 0.5 - math.asin(max(-1, min(1, p[1]))) / math.pi) for p in verts]
    indices = [i for f in faces for i in f]
    normals = vertex_normals(positions, indices)
    top = [i for f in faces if sum(verts[k][1] for k in f) >= 0 for i in f]
    bottom = [i for f in faces if sum(verts[k][1] for k in f) < 0 for i in f]
    return [(positions, normals, uvs, top, [0.55, 0.5, 0.45]), (positions, normals, uvs, bottom, [0.35, 0.32, 0.3])]


def knot(segments=768, sides=48, p=2, q=3, tube=0.18):
    def curve(u):
        r = 0.6 + 0.3 * math.cos(q * u)
        return (r * math.cos(p * u), 0.3 * math.sin(q * u), r * math.sin(p * u))
    positions, uvs = [], []
    for i in range(segments):
        u = 2 * math.pi * i / segments
        c, n = curve(u), curve(u + 0.001)
        tangent = normalise((n[0] - c[0], n[1] - c[1], n[2] - c[2]))
        side = normalise((tangent[1] * 0 - tangent[2] * 1, tangent[2] * 0 - tangent[0] * 0, tangent[0] * 1 - tangent[1] * 0))
        up = (tangent[1] * side[2] - tangent[2] * side[1], tangent[2] * side[0] - tangent[0] * side[2],
              tangent[0] * side[1] - tangent[1] * side[0])
        for j in range(sides):
            a = 2 * math.pi * j / sides
            positions.append(tuple(c[k] + tube * (math.cos(a) * side[k] + math.sin(a) * up[k]) for k in range(3)))
            uvs.append((i / segments * 8, j / sides))
    indices = []
    for i in range(segments):
        for j in range(sides):
            a, b = i * sides + j, ((i + 1) % segments) * sides + j
            c, d = i * sides + (j + 1) % sides, ((i + 1) % segments) * sides + (j + 1) % sides
            indices += [a, b, c, c, b, d]
    return [(positions, vertex_normals(positions, indices), uvs, indices, [0.3, 0.45, 0.7])]


def cards(count=400):
    rng = random.Random(7)
    positions, uvs, normals, indices = [], [], [], []
    for _ in range(count):
        x, z, y = rng.uniform(-0.8, 0.8), rng.uniform(-0.8, 0.8), rng.uniform(0, 0.6)
        a, s = rng.uniform(0, math.pi), rng.uniform(0.15, 0.3)
        dx, dz = math.cos(a) * s, math.sin(a) * s
        base = len(positions)
        positions += [(x - dx, y, z - dz), (x + dx, y, z + dz), (x + dx, y + 2 * s, z + dz), (x - dx, y + 2 * s, z - dz)]
        uvs += [(0, 1), (1, 1), (1, 0), (0, 0)]
        normals += [normalise((-dz, 0, dx))] * 4
        indices += [base, base + 1, base + 2, base, base + 2, base + 3]
    return [(positions, normals, uvs, indices, [0.25, 0.55, 0.2])]


def main():
    root = sys.argv[1]
    project = os.path.join(root, 'project.heproject')
    if not os.path.exists(project):  # a project of its own, starting in this scene
        os.makedirs(root, exist_ok=True)
        with open(project, 'w') as f:
            json.dump({'formatVersion': 1, 'name': 'Benchmarks', 'description': 'Generated benchmark scenes',
                       'defaultScene': 'assets/scenes/Benchmarks/HighDensity.hescene'}, f, indent=4)
    meshes = os.path.join(root, 'assets', 'meshes', 'Benchmark')
    scenes = os.path.join(root, 'assets', 'scenes', 'Benchmarks')
    os.makedirs(meshes, exist_ok=True)
    os.makedirs(scenes, exist_ok=True)
    for name, parts in (('Rock', rock()), ('Knot', knot()), ('Cards', cards())):
        write_glb(os.path.join(meshes, name + '.glb'), parts)

    entities = []

    def entity(name, components):
        entities.append({'id': len(entities) + 1, 'name': name, 'parent': None, 'components': components})

    entity('Sun', {'Transform': {'position': [0, 0, 0], 'rotation': [-0.9, 0.6, 0], 'scale': [1, 1, 1]},
                   'Light': {'type': 'Directional', 'enabled': True, 'color': [1.0, 0.96, 0.9], 'intensity': 3.0,
                             'castsShadow': True}})
    entity('Camera', {'Transform': {'position': [0, 9, 0], 'rotation': [-0.28, 0.0, 0.0], 'scale': [1, 1, 1]},
                      'Camera': {'fov': 60.0, 'near': 0.1, 'far': 2000.0, 'projection': 'Perspective', 'isActive': True,
                                 'isPrimary': True, 'showEditorMesh': False}})
    entity('Ground', {'Transform': {'position': [0, -0.5, 0], 'rotation': [0, 0, 0], 'scale': [200, 1, 200]},
                      'MeshRenderer': {'visible': True, 'hideInGame': False, 'meshSource': 'builtin://cube',
                                       'meshImported': False, 'backfaceCulling': True}})
    rng = random.Random(3)
    kinds = ['Rock', 'Knot', 'Rock', 'Cards']
    for gx in range(24):
        for gz in range(24):
            kind = kinds[(gx * 7 + gz * 3) % len(kinds)]
            s = rng.uniform(1.2, 2.4)
            entity(f'{kind} {gx}-{gz}', {
                'Transform': {'position': [(gx - 11.5) * 7.0, s * 0.8, (gz - 11.5) * 7.0],
                              'rotation': [0, rng.uniform(0, 6.28), 0], 'scale': [s, s, s]},
                'MeshRenderer': {'visible': True, 'hideInGame': False, 'meshSource': f'assets/meshes/Benchmark/{kind}.glb',
                                 'meshImported': True, 'backfaceCulling': kind != 'Cards'}})
    scene = {'schema': 'HephaestusScene', 'version': 1, 'name': 'HighDensity', 'entityCount': len(entities),
             'prefabInstanceCount': 0, 'prefabInstances': [], 'entities': entities}
    with open(os.path.join(scenes, 'HighDensity.hescene'), 'w') as f:
        json.dump(scene, f, indent=1)

    # Many small identical draws (instance batching measurements): 4,096 cubes around the same camera.
    entities = entities[:3]
    for gx in range(64):
        for gz in range(64):
            entity(f'Cube {gx}-{gz}', {
                'Transform': {'position': [(gx - 31.5) * 2.0, 0.5, (gz - 31.5) * 2.0], 'rotation': [0, (gx * gz) % 7 * 0.3, 0],
                              'scale': [0.8, 0.8, 0.8]},
                'MeshRenderer': {'visible': True, 'hideInGame': False, 'meshSource': 'builtin://cube',
                                 'meshImported': False, 'backfaceCulling': True}})
    scene = dict(scene, name='ManyInstances', entityCount=len(entities), entities=entities)
    with open(os.path.join(scenes, 'ManyInstances.hescene'), 'w') as f:
        json.dump(scene, f, indent=1)

    # Many lights (Adaptive Lighting): 1,024 cubes under 256 coloured point lights and a dim sun.
    entities = entities[:3]
    entities[0]['components']['Light']['intensity'] = 0.3
    for gx in range(32):
        for gz in range(32):
            entity(f'Cube {gx}-{gz}', {
                'Transform': {'position': [(gx - 15.5) * 3.0, 0.5, (gz - 15.5) * 3.0], 'rotation': [0, 0, 0], 'scale': [1, 1, 1]},
                'MeshRenderer': {'visible': True, 'hideInGame': False, 'meshSource': 'builtin://cube',
                                 'meshImported': False, 'backfaceCulling': True}})
    for lx in range(16):
        for lz in range(16):
            hue = (lx * 16 + lz) * 0.618 % 1.0
            colour = [0.5 + 0.5 * math.cos(6.283 * (hue + k / 3.0)) for k in range(3)]
            entity(f'Light {lx}-{lz}', {
                'Transform': {'position': [(lx - 7.5) * 6.0, 2.0, (lz - 7.5) * 6.0], 'rotation': [0, 0, 0], 'scale': [1, 1, 1]},
                'Light': {'type': 'Point', 'enabled': True, 'color': colour, 'intensity': 4.0, 'range': 8.0,
                          'castsShadow': False}})
    scene = dict(scene, name='ManyLights', entityCount=len(entities), entities=entities)
    with open(os.path.join(scenes, 'ManyLights.hescene'), 'w') as f:
        json.dump(scene, f, indent=1)
    print('wrote', meshes, 'and', os.path.join(scenes, 'HighDensity.hescene'))


if __name__ == '__main__':
    main()
