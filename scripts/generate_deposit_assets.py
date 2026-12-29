"""Writes the deposit models in assets/deposits as self-contained glTF 2.0 files.

Every model fits a unit radius around its origin with +Y along the surface normal; the game scales
it to the deposit's radius. A finite deposit's ground line is at y = +0.3. Each material is one
primitive: the rock it grows from, then the ore. Shapes are flat shaded repetitions of a few simple
solids, laid out from a fixed random seed so the files only change when this script does.
"""

import base64
import json
import math
import random
import struct
import sys
from pathlib import Path

GOLDEN = (1 + 5**0.5) / 2


def normalize(v):
    length = math.sqrt(sum(c * c for c in v))
    return tuple(c / length for c in v)


def cross(a, b):
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])


def sub(a, b):
    return tuple(x - y for x, y in zip(a, b))


def icosahedron():
    vertices = [normalize(v) for v in [
        (-1, GOLDEN, 0), (1, GOLDEN, 0), (-1, -GOLDEN, 0), (1, -GOLDEN, 0),
        (0, -1, GOLDEN), (0, 1, GOLDEN), (0, -1, -GOLDEN), (0, 1, -GOLDEN),
        (GOLDEN, 0, -1), (GOLDEN, 0, 1), (-GOLDEN, 0, -1), (-GOLDEN, 0, 1)]]
    faces = [(0, 11, 5), (0, 5, 1), (0, 1, 7), (0, 7, 10), (0, 10, 11), (1, 5, 9), (5, 11, 4), (11, 10, 2), (10, 7, 6), (7, 1, 8),
             (3, 9, 4), (3, 4, 2), (3, 2, 6), (3, 6, 8), (3, 8, 9), (4, 9, 5), (2, 4, 11), (6, 2, 10), (8, 6, 7), (9, 8, 1)]
    return vertices, faces


def subdivided_icosahedron():
    vertices, faces = icosahedron()
    vertices = list(vertices)
    midpoints = {}

    def midpoint(a, b):
        key = (min(a, b), max(a, b))
        if key not in midpoints:
            midpoints[key] = len(vertices)
            vertices.append(normalize(tuple((x + y) / 2 for x, y in zip(vertices[a], vertices[b]))))
        return midpoints[key]

    result = []
    for a, b, c in faces:
        ab, bc, ca = midpoint(a, b), midpoint(b, c), midpoint(c, a)
        result += [(a, ab, ca), (b, bc, ab), (c, ca, bc), (ab, bc, ca)]
    return vertices, result


def octahedron():
    vertices = [(1, 0, 0), (-1, 0, 0), (0, 1, 0), (0, -1, 0), (0, 0, 1), (0, 0, -1)]
    faces = [(2, 4, 0), (2, 0, 5), (2, 5, 1), (2, 1, 4), (3, 0, 4), (3, 5, 0), (3, 1, 5), (3, 4, 1)]
    return vertices, faces


def hexagonal_crystal(length):
    """A hexagonal prism of unit radius along +Y from 0 to length, with a pyramid tip."""
    ring = [(math.cos(i * math.pi / 3), math.sin(i * math.pi / 3)) for i in range(6)]
    vertices = [(x, 0, z) for x, z in ring] + [(x, length, z) for x, z in ring] + [(0, length + 0.9, 0), (0, 0, 0)]
    faces = []
    for i in range(6):
        j = (i + 1) % 6
        faces += [(i, i + 6, j + 6), (i, j + 6, j), (i + 6, 12, j + 6), (i, j, 13)]
    return vertices, faces


def hexagonal_prism(length):
    """A hexagonal prism of unit radius along +Y from 0 to length."""
    ring = [(math.cos(i * math.pi / 3), math.sin(i * math.pi / 3)) for i in range(6)]
    vertices = [(x, 0, z) for x, z in ring] + [(x, length, z) for x, z in ring] + [(0, length, 0), (0, 0, 0)]
    faces = []
    for i in range(6):
        j = (i + 1) % 6
        faces += [(i, i + 6, j + 6), (i, j + 6, j), (i + 6, 12, j + 6), (i, j, 13)]
    return vertices, faces


class Mesh:
    def __init__(self):
        self.positions = []
        self.normals = []

    def add(self, solid, scale, rotation, offset, jitter=None):
        vertices, faces = solid
        placed = []
        for index, v in enumerate(vertices):
            s = scale if jitter is None else tuple(c * jitter[index] for c in scale)
            local = tuple(c * k for c, k in zip(v, s))
            placed.append(tuple(sum(rotation[r][c] * local[c] for c in range(3)) + offset[r] for r in range(3)))
        for a, b, c in faces:
            normal = normalize(cross(sub(placed[b], placed[a]), sub(placed[c], placed[a])))
            for i in (a, b, c):
                self.positions.append(placed[i])
                self.normals.append(normal)


def rotation_to(direction, spin):
    """Rotation matrix taking +Y to direction, turned by spin about it."""
    up = normalize(direction)
    helper = (1, 0, 0) if abs(up[0]) < 0.9 else (0, 0, 1)
    right = normalize(cross(helper, up))
    forward = cross(right, up)
    c, s = math.cos(spin), math.sin(spin)
    right, forward = tuple(c * r + s * f for r, f in zip(right, forward)), tuple(-s * r + c * f for r, f in zip(right, forward))
    return [[right[r], up[r], forward[r]] for r in range(3)]


IDENTITY = [[1, 0, 0], [0, 1, 0], [0, 0, 1]]


def random_direction(rng, min_y):
    while True:
        v = (rng.uniform(-1, 1), rng.uniform(-1, 1), rng.uniform(-1, 1))
        length = math.sqrt(sum(c * c for c in v))
        if 0.2 < length <= 1 and v[1] / length >= min_y:
            return tuple(c / length for c in v)


def finite_rock(rng):
    rock = Mesh()
    ico = icosahedron()
    rock.add(ico, (0.95, 0.55, 0.95), rotation_to((0, 1, 0), 0.3), (0, 0.05, 0), [rng.uniform(0.85, 1.1) for _ in ico[0]])
    for i in range(5):
        angle = i * 2 * math.pi / 5 + rng.uniform(-0.3, 0.3)
        r = rng.uniform(0.22, 0.32)
        rock.add(ico, (r, r * 0.8, r), rotation_to((0, 1, 0), angle), (0.78 * math.cos(angle), 0.25, 0.78 * math.sin(angle)))
    return rock


def coal_finite(rng):
    ore = Mesh()
    for _ in range(9):
        d = random_direction(rng, 0.35)
        r = rng.uniform(0.2, 0.34)
        ore.add(octahedron(), (r, r * 1.15, r), rotation_to(d, rng.uniform(0, math.pi)), tuple(c * 0.55 for c in d))
    return finite_rock(rng), ore


def white_metal_finite(rng):
    """A low mound of gravel, dug with a shovel."""
    mound = Mesh()
    ico = subdivided_icosahedron()
    mound.add(ico, (0.95, 0.45, 0.95), IDENTITY, (0, 0.15, 0), [rng.uniform(0.95, 1.05) for _ in ico[0]])
    ore = Mesh()
    for _ in range(60):
        angle = rng.uniform(0, 2 * math.pi)
        distance = 0.88 * math.sqrt(rng.uniform(0, 1))
        height = 0.15 + 0.45 * math.sqrt(max(0.0, 1 - (distance / 0.95) ** 2))
        r = rng.uniform(0.05, 0.09)
        ore.add(octahedron(), (r, r * 0.8, r), rotation_to(random_direction(rng, -1), rng.uniform(0, math.pi)), (distance * math.cos(angle), height, distance * math.sin(angle)))
    return mound, ore


def loose_stone_finite(rng):
    stones = Mesh()
    ico = icosahedron()
    for _ in range(9):
        angle = rng.uniform(0, 2 * math.pi)
        distance = 0.75 * math.sqrt(rng.uniform(0, 1))
        r = rng.uniform(0.12, 0.24)
        stones.add(ico, (r, r * 0.7, r), rotation_to((0, 1, 0), rng.uniform(0, math.pi)), (distance * math.cos(angle), 0.3 + r * 0.4, distance * math.sin(angle)),
                   [rng.uniform(0.8, 1.15) for _ in ico[0]])
    return stones


def fiber_plant_finite(rng):
    blades = Mesh()
    for _ in range(7):
        angle = rng.uniform(0, 2 * math.pi)
        distance = 0.7 * math.sqrt(rng.uniform(0, 1))
        base = (distance * math.cos(angle), 0.28, distance * math.sin(angle))
        for _ in range(12):
            lean = normalize((rng.uniform(-0.6, 0.6), 1, rng.uniform(-0.6, 0.6)))
            r = rng.uniform(0.012, 0.02)
            blades.add(hexagonal_crystal(rng.uniform(20, 36)), (r, r, r * 0.3), rotation_to(lean, rng.uniform(0, math.pi)), base)
    return blades


def fallen_stick_finite(rng):
    sticks = Mesh()
    for i in range(8):
        angle = rng.uniform(0, math.pi)
        length = rng.uniform(0.9, 1.5)
        direction = (math.cos(angle), rng.uniform(-0.05, 0.05), math.sin(angle))
        r = rng.uniform(0.025, 0.04)
        centre = (rng.uniform(-0.3, 0.3), 0.3 + r + 0.03 * i, rng.uniform(-0.3, 0.3))
        start = tuple(c - d * length * 0.5 for c, d in zip(centre, normalize(direction)))
        sticks.add(hexagonal_prism(length / r), (r, r, r), rotation_to(direction, rng.uniform(0, math.pi)), start)
    return sticks


def core_rock(rng):
    rock = Mesh()
    ico = subdivided_icosahedron()
    rock.add(ico, (0.9, 0.9, 0.9), IDENTITY, (0, 0, 0), [rng.uniform(0.9, 1.08) for _ in ico[0]])
    return rock


def coal_core(rng):
    ore = Mesh()
    for _ in range(40):
        d = random_direction(rng, -1)
        r = rng.uniform(0.07, 0.14)
        ore.add(octahedron(), (r, r * 1.2, r), rotation_to(d, rng.uniform(0, math.pi)), tuple(c * 0.9 for c in d))
    return core_rock(rng), ore


def white_metal_core(rng):
    ore = Mesh()
    for _ in range(18):
        d = random_direction(rng, -1)
        for _ in range(3):
            leaning = normalize(tuple(c + rng.uniform(-0.35, 0.35) for c in d))
            r = rng.uniform(0.025, 0.045)
            ore.add(hexagonal_crystal(rng.uniform(2.5, 4.0)), (r, r, r), rotation_to(leaning, rng.uniform(0, math.pi)), tuple(c * 0.84 for c in d))
    return core_rock(rng), ore


def write_gltf(path, parts):
    """parts: list of (name, Mesh, base colour RGBA, metallic, roughness)."""
    blob = bytearray()
    buffer_views, accessors, primitives, materials = [], [], [], []
    for name, mesh, color, metallic, roughness in parts:
        count = len(mesh.positions)
        first = len(accessors)
        for values, size in ((mesh.positions, 3), (mesh.normals, 3), ([(0.0, 0.0)] * count, 2)):
            offset = len(blob)
            for value in values:
                blob += struct.pack(f"<{size}f", *value)
            buffer_views.append({"buffer": 0, "byteOffset": offset, "byteLength": len(blob) - offset, "target": 34962})
            accessor = {"bufferView": len(buffer_views) - 1, "componentType": 5126, "count": count, "type": f"VEC{size}"}
            if size == 3 and values is mesh.positions:
                accessor["min"] = [min(v[i] for v in values) for i in range(3)]
                accessor["max"] = [max(v[i] for v in values) for i in range(3)]
            accessors.append(accessor)
        materials.append({"name": name, "pbrMetallicRoughness": {"baseColorFactor": color, "metallicFactor": metallic, "roughnessFactor": roughness}})
        primitives.append({"attributes": {"POSITION": first, "NORMAL": first + 1, "TEXCOORD_0": first + 2}, "material": len(materials) - 1})
    document = {
        "asset": {"version": "2.0", "generator": "scripts/generate_deposit_assets.py"},
        "scene": 0,
        "scenes": [{"nodes": [0]}],
        "nodes": [{"mesh": 0, "name": path.stem}],
        "meshes": [{"name": path.stem, "primitives": primitives}],
        "materials": materials,
        "accessors": accessors,
        "bufferViews": buffer_views,
        "buffers": [{"byteLength": len(blob), "uri": "data:application/octet-stream;base64," + base64.b64encode(bytes(blob)).decode("ascii")}],
    }
    path.write_text(json.dumps(document, separators=(",", ":")) + "\n", encoding="utf-8", newline="\n")


def main():
    root = Path(__file__).resolve().parent.parent / "assets" / "deposits"
    root.mkdir(parents=True, exist_ok=True)
    stone = [0.36, 0.33, 0.31, 1.0]
    coal = ("Coal", [0.05, 0.05, 0.06, 1.0], 0.0, 0.35)
    white_metal = ("White metal", [0.88, 0.9, 0.95, 1.0], 0.85, 0.25)
    for file, build, ore_look in (("coal_deposit", coal_finite, coal), ("coal_core", coal_core, coal), ("white_metal_core", white_metal_core, white_metal)):
        rock, ore = build(random.Random(file))
        write_gltf(root / f"{file}.gltf", [("Rock", rock, stone, 0.0, 0.9), (ore_look[0], ore, *ore_look[1:])])
    mound, gravel = white_metal_finite(random.Random("white_metal_deposit"))
    write_gltf(root / "white_metal_deposit.gltf", [("Gravel bed", mound, [0.42, 0.41, 0.4, 1.0], 0.0, 0.95), ("White metal ore", gravel, [0.7, 0.72, 0.76, 1.0], 0.5, 0.5)])
    write_gltf(root / "loose_stone_deposit.gltf", [("Stone", loose_stone_finite(random.Random("loose_stone_deposit")), [0.5, 0.48, 0.45, 1.0], 0.0, 0.9)])
    write_gltf(root / "fiber_plant_deposit.gltf", [("Fiber plant", fiber_plant_finite(random.Random("fiber_plant_deposit")), [0.42, 0.55, 0.2, 1.0], 0.0, 0.8)])
    write_gltf(root / "fallen_stick_deposit.gltf", [("Wood", fallen_stick_finite(random.Random("fallen_stick_deposit")), [0.4, 0.27, 0.15, 1.0], 0.0, 0.85)])
    return 0


if __name__ == "__main__":
    sys.exit(main())
