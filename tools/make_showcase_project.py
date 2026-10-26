#!/usr/bin/env python3
"""Generates projects/showcase: the Phase 11 showcase project (no editor, no big binary asset in git).

Usage: make_showcase_project.py [folder]      default: projects/showcase next to this tools/ folder

Writes <folder>/showcase.stokproj, config/project.cfg, particles/*.json (copies of the fps_game effects plus fire, smoke and sparks),
assets/*.gltf (+ .meta, shared .bin files, three small PNG textures) and scenes/showcase.scene. The scene is hand-built in code:
a courtyard with a pergola colonnade (sun + cascades, striped shadows), a row of coloured lamps (clustered lights), a polished floor and chrome
objects (reflection probe, SSR), bullet-hole decals, braziers (GPU particles), fog volumes, PBR sample spheres, bouncing balls (physics:
motion vectors for TAA) and a Cornell-box corner whose renderers are `Static` (the only ones the lightmap baker bakes).
Bake the lightmaps afterwards (tools/showcase.py --bake does it):
  stok_player --headless --bake-lightmaps --project projects/showcase --set lightmap.bake.atlas_size=512 --set lightmap.bake.samples=256
Everything here is deterministic: running the generator again gives the same files (the baked atlas and the lightmap fields of the scene are
rewritten by the bake, so run the generator first, the bake second).
"""
import base64
import colorsys
import hashlib
import json
import math
import random
import shutil
import struct
import sys
import zlib
from pathlib import Path

S2 = math.sqrt(0.5)


# ------------------------------------------------------------------------------------------------------------------ small math
def qmul(a, b):
    ax, ay, az, aw = a
    bx, by, bz, bw = b
    return (aw * bx + ax * bw + ay * bz - az * by, aw * by - ax * bz + ay * bw + az * bx, aw * bz + ax * by - ay * bx + az * bw,
            aw * bw - ax * bx - ay * by - az * bz)


def qaxis(axis, degrees):
    s = math.sin(math.radians(degrees) / 2)
    return (axis[0] * s, axis[1] * s, axis[2] * s, math.cos(math.radians(degrees) / 2))


def norm(v):
    n = math.sqrt(sum(c * c for c in v))
    return tuple(c / n for c in v)


def cross(a, b):
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])


def qfrom_matrix(right, up, back):
    """quaternion of the rotation whose columns are right, up, back (the entity's local X, Y, Z in the world)"""
    m00, m10, m20 = right
    m01, m11, m21 = up
    m02, m12, m22 = back
    trace = m00 + m11 + m22
    if trace > 0:
        s = math.sqrt(trace + 1.0) * 2
        q = ((m21 - m12) / s, (m02 - m20) / s, (m10 - m01) / s, 0.25 * s)
    elif m00 > m11 and m00 > m22:
        s = math.sqrt(1.0 + m00 - m11 - m22) * 2
        q = (0.25 * s, (m01 + m10) / s, (m02 + m20) / s, (m21 - m12) / s)
    elif m11 > m22:
        s = math.sqrt(1.0 + m11 - m00 - m22) * 2
        q = ((m01 + m10) / s, 0.25 * s, (m12 + m21) / s, (m02 - m20) / s)
    else:
        s = math.sqrt(1.0 + m22 - m00 - m11) * 2
        q = ((m02 + m20) / s, (m12 + m21) / s, 0.25 * s, (m10 - m01) / s)
    return tuple(round(c, 6) for c in norm(q))


def look_at(eye, target):
    back = norm(tuple(e - t for e, t in zip(eye, target)))
    right = norm(cross((0, 1, 0), back))
    up = cross(back, right)
    return qfrom_matrix(right, up, back)


def direction_rotation(direction):
    """rotation that makes the entity's -Z point along `direction` (lights)"""
    return look_at((0, 0, 0), direction)


Q_ID = (0, 0, 0, 1)
Q_FLOOR = (-S2, 0, 0, S2)       # quad normal +Z -> +Y
Q_CEIL = (S2, 0, 0, S2)         # quad normal +Z -> -Y
Q_FACE_PX = (0, S2, 0, S2)      # +Z -> +X (left wall's inner face)
Q_FACE_NX = (0, -S2, 0, S2)     # +Z -> -X (right wall's inner face)


# ------------------------------------------------------------------------------------------------------------------ textures
def png(path, size, pixel):
    rows = bytearray()
    for y in range(size):
        rows.append(0)
        for x in range(size):
            rows.extend(pixel(x, y))
    def chunk(tag, data):
        body = tag + data
        return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body) & 0xFFFFFFFF)
    data = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", size, size, 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(bytes(rows), 9)) + chunk(b"IEND", b"")
    path.write_bytes(data)


def make_textures(folder):
    rng = random.Random(7)
    noise = [[rng.random() for _ in range(64)] for _ in range(64)]

    def n(x, y, scale):
        return noise[(y // scale) % 64][(x // scale) % 64]

    def tiles(x, y):  # 2 x 2 tiles of a chequered stone floor with grout lines
        tx, ty = (x // 64) % 2, (y // 64) % 2
        edge = x % 64 < 2 or y % 64 < 2
        base = 0.62 if (tx + ty) % 2 == 0 else 0.34
        v = base * (0.9 + 0.1 * n(x, y, 4))
        if edge:
            v = 0.12
        c = int(255 * v)
        return (c, c, c)

    def plaster(x, y):
        v = 0.86 + 0.14 * (0.5 * n(x, y, 8) + 0.5 * n(x, y, 2))
        c = int(255 * v)
        return (c, int(c * 0.98), int(c * 0.94))

    def brick(x, y):  # 4 rows of bricks, running bond
        row = y // 32
        offset = 32 if row % 2 else 0
        bx = (x + offset) % 64
        if y % 32 < 3 or bx < 3:
            return (70, 66, 62)
        v = 0.75 + 0.25 * n(x + offset, y, 4)
        return (int(190 * v), int(98 * v), int(74 * v))

    (folder / "assets").mkdir(parents=True, exist_ok=True)
    png(folder / "assets" / "tex_tiles.png", 128, tiles)
    png(folder / "assets" / "tex_plaster.png", 128, plaster)
    png(folder / "assets" / "tex_brick.png", 128, brick)


# ------------------------------------------------------------------------------------------------------------------ geometry
def geo_quad(uv):
    p = [(-0.5, -0.5, 0.0), (0.5, -0.5, 0.0), (0.5, 0.5, 0.0), (-0.5, 0.5, 0.0)]
    return p, [(0, 0, 1)] * 4, [(0, uv[1]), (uv[0], uv[1]), (uv[0], 0), (0, 0)], [0, 1, 2, 0, 2, 3]


def geo_cube(uv):
    positions, normals, uvs, indices = [], [], [], []
    axes = [((1, 0, 0), (0, 1, 0)), ((0, 1, 0), (0, 0, 1)), ((0, 0, 1), (1, 0, 0))]
    for sign in (1, -1):
        for u, v in axes:
            nn = cross(u, v)
            if sign < 0:
                u, v = v, u
                nn = tuple(-c for c in nn)
            base = len(positions)
            for a, b in ((-1, -1), (1, -1), (1, 1), (-1, 1)):
                positions.append(tuple(0.5 * (nn[i] + a * u[i] + b * v[i]) for i in range(3)))
                normals.append(tuple(float(c) for c in nn))
                uvs.append(((0.5 + 0.5 * a) * uv[0], (0.5 - 0.5 * b) * uv[1]))
            indices += [base, base + 1, base + 2, base, base + 2, base + 3]
    return positions, normals, uvs, indices


def geo_sphere(uv, rings=20, segments=32):
    positions, normals, uvs, indices = [], [], [], []
    for i in range(rings + 1):
        phi = math.pi * i / rings
        for j in range(segments + 1):
            theta = 2 * math.pi * j / segments
            nn = (math.sin(phi) * math.cos(theta), math.cos(phi), math.sin(phi) * math.sin(theta))
            positions.append(tuple(0.5 * c for c in nn))
            normals.append(nn)
            uvs.append((j / segments * uv[0], i / rings * uv[1]))
    for i in range(rings):
        for j in range(segments):
            a = i * (segments + 1) + j
            b = a + segments + 1
            indices += [a, a + 1, b, a + 1, b + 1, b]
    return positions, normals, uvs, indices


def geo_cylinder(uv, segments=32):  # radius 0.5, height 1 (y -0.5..0.5), with caps
    positions, normals, uvs, indices = [], [], [], []
    for j in range(segments + 1):
        theta = 2 * math.pi * j / segments
        c, s = math.cos(theta), math.sin(theta)
        for y, v in ((-0.5, 1.0), (0.5, 0.0)):
            positions.append((0.5 * c, y, 0.5 * s))
            normals.append((c, 0.0, s))
            uvs.append((j / segments * uv[0], v * uv[1]))
    for j in range(segments):
        a = 2 * j
        indices += [a, a + 2, a + 1, a + 1, a + 2, a + 3]
    for y, ny in ((0.5, 1.0), (-0.5, -1.0)):
        center = len(positions)
        positions.append((0.0, y, 0.0))
        normals.append((0.0, ny, 0.0))
        uvs.append((0.5, 0.5))
        for j in range(segments + 1):
            theta = 2 * math.pi * j / segments
            positions.append((0.5 * math.cos(theta), y, 0.5 * math.sin(theta)))
            normals.append((0.0, ny, 0.0))
            uvs.append((0.5 + 0.5 * math.cos(theta), 0.5 + 0.5 * math.sin(theta)))
        for j in range(segments):
            if ny > 0:
                indices += [center, center + 2 + j, center + 1 + j]
            else:
                indices += [center, center + 1 + j, center + 2 + j]
    return positions, normals, uvs, indices


SHAPES = {"quad": geo_quad, "cube": geo_cube, "sphere": geo_sphere, "cylinder": geo_cylinder}


def make_bin(folder, shape, uv):
    positions, normals, uvs, indices = SHAPES[shape](uv)
    blob = bytearray()
    views, accessors = [], []

    def add(data, fmt, comp, ctype, target, minmax=False):
        while len(blob) % 4:
            blob.append(0)
        offset = len(blob)
        for item in data:
            blob.extend(struct.pack("<" + fmt * comp, *item) if comp > 1 else struct.pack("<" + fmt, item))
        views.append({"buffer": 0, "byteOffset": offset, "byteLength": len(blob) - offset, "target": target})
        accessor = {"bufferView": len(views) - 1, "componentType": ctype, "count": len(data), "type": {1: "SCALAR", 2: "VEC2", 3: "VEC3"}[comp]}
        if minmax:
            accessor["min"] = [min(p[i] for p in data) for i in range(3)]
            accessor["max"] = [max(p[i] for p in data) for i in range(3)]
        accessors.append(accessor)

    add(positions, "f", 3, 5126, 34962, True)
    add(normals, "f", 3, 5126, 34962)
    add(uvs, "f", 2, 5126, 34962)
    add(indices, "I", 1, 5125, 34963)
    return bytes(blob), views, accessors


# ------------------------------------------------------------------------------------------------------------------ materials and models
# name: (base colour, metallic, roughness, emissive rgb, texture or None)
MATERIALS = {
    "floor": ((0.85, 0.88, 1.0), 0.55, 0.14, (0, 0, 0), "tex_tiles.png"),
    "plaster": ((1.0, 0.97, 0.92), 0.0, 0.9, (0, 0, 0), "tex_plaster.png"),
    "brick": ((1.0, 1.0, 1.0), 0.0, 0.85, (0, 0, 0), "tex_brick.png"),
    "stone": ((0.78, 0.76, 0.72), 0.0, 0.7, (0, 0, 0), "tex_plaster.png"),
    "wood": ((0.34, 0.2, 0.1), 0.0, 0.6, (0, 0, 0), None),
    "iron": ((0.06, 0.06, 0.07), 0.9, 0.5, (0, 0, 0), None),
    "chrome": ((0.95, 0.95, 0.97), 1.0, 0.03, (0, 0, 0), None),
    "gold": ((1.0, 0.76, 0.34), 1.0, 0.12, (0, 0, 0), None),
    "copper": ((0.95, 0.45, 0.3), 1.0, 0.2, (0, 0, 0), None),
    "white": ((0.73, 0.73, 0.73), 0.0, 1.0, (0, 0, 0), None),
    "red": ((0.65, 0.05, 0.05), 0.0, 1.0, (0, 0, 0), None),
    "green": ((0.12, 0.45, 0.15), 0.0, 1.0, (0, 0, 0), None),
    "coal": ((0.02, 0.02, 0.02), 0.0, 1.0, (1.6, 0.35, 0.05), None),
    "ball_blue": ((0.1, 0.25, 0.9), 0.0, 0.08, (0, 0, 0), None),
    "ball_red": ((0.9, 0.1, 0.1), 0.0, 0.08, (0, 0, 0), None),
    "ball_yellow": ((0.95, 0.8, 0.1), 0.0, 0.08, (0, 0, 0), None),
    "ball_green": ((0.1, 0.8, 0.25), 0.0, 0.08, (0, 0, 0), None),
    "ball_white": ((0.9, 0.9, 0.9), 0.0, 0.08, (0, 0, 0), None),
}
for i in range(5):  # PBR sample spheres: roughness 0.05 .. 1 for a metal and a dielectric row
    r = [0.05, 0.25, 0.5, 0.75, 1.0][i]
    MATERIALS[f"pbr_metal_{i}"] = ((1.0, 0.78, 0.55), 1.0, r, (0, 0, 0), None)
    MATERIALS[f"pbr_dielectric_{i}"] = ((0.8, 0.12, 0.12), 0.0, r, (0, 0, 0), None)
for i in range(6):  # lamp bulbs (emissive, same colours as their lights)
    rgb = colorsys.hsv_to_rgb(i / 6.0, 0.7, 1.0)
    MATERIALS[f"bulb_{i}"] = ((0.1, 0.1, 0.1), 0.0, 0.5, tuple(round(1.0 * c, 3) for c in rgb), None)
MATERIALS["bulb_small"] = ((0.1, 0.1, 0.1), 0.0, 0.5, (1.0, 0.85, 0.55), None)


class Models:
    def __init__(self, folder):
        self.folder = folder
        self.bins = {}
        self.made = {}

    def get(self, shape, material, uv=(1, 1), lightmap=False):
        key = (shape, material, uv, lightmap)
        if key in self.made:
            return self.made[key]
        suffix = "_".join(str(int(round(c))) for c in uv)
        bin_name = f"{shape}_{suffix}.bin"
        if bin_name not in self.bins:
            blob, views, accessors = make_bin(self.folder, shape, uv)
            (self.folder / "assets" / bin_name).write_bytes(blob)
            self.bins[bin_name] = (len(blob), views, accessors)
        length, views, accessors = self.bins[bin_name]
        color, metallic, roughness, emissive, texture = MATERIALS[material]
        pbr = {"baseColorFactor": [*color, 1.0], "metallicFactor": metallic, "roughnessFactor": roughness}
        mat = {"name": material, "pbrMetallicRoughness": pbr}
        document = {
            "asset": {"version": "2.0", "generator": "tools/make_showcase_project.py"},
            "scene": 0,
            "scenes": [{"nodes": [0]}],
            "nodes": [{"mesh": 0, "name": shape}],
            "meshes": [{"name": shape, "primitives": [{"attributes": {"POSITION": 0, "NORMAL": 1, "TEXCOORD_0": 2}, "indices": 3, "material": 0}]}],
            "materials": [mat],
            "buffers": [{"uri": bin_name, "byteLength": length}],
            "bufferViews": views,
            "accessors": accessors,
        }
        if texture:
            pbr["baseColorTexture"] = {"index": 0}
            document["textures"] = [{"source": 0, "sampler": 0}]
            document["images"] = [{"uri": texture}]
            document["samplers"] = [{"magFilter": 9729, "minFilter": 9987, "wrapS": 10497, "wrapT": 10497}]
        if any(emissive):
            mat["emissiveFactor"] = list(emissive)
        name = f"{shape}_{material}_{suffix}" + ("_lm" if lightmap else "")
        (self.folder / "assets" / (name + ".gltf")).write_text(json.dumps(document, indent=1))
        guid = hashlib.md5(name.encode()).hexdigest()
        settings = {"lightmapTexelsPerMeter": 12} if lightmap else {"lightmapTexelsPerMeter": 0}
        (self.folder / "assets" / (name + ".gltf.meta")).write_text(json.dumps({"guid": guid, "importer": "model", "metaVersion": 1, "settings": settings}, indent=2) + "\n")
        self.made[key] = guid
        return guid


# ------------------------------------------------------------------------------------------------------------------ the scene
class Scene:
    def __init__(self, models):
        self.models = models
        self.entities = []

    def add(self, name, components):
        index = len(self.entities) + 1
        self.entities.append({"id": "%032x" % index, "components": {"Name": {"value": name}, **components}})
        return index

    @staticmethod
    def transform(position, rotation=Q_ID, scale=(1, 1, 1)):
        return {"Transform": {"position": [round(c, 5) for c in position], "rotation": [round(c, 6) for c in rotation], "scale": [round(c, 5) for c in scale]}}

    def mesh(self, name, shape, material, position, rotation=Q_ID, scale=(1, 1, 1), uv=(1, 1), static=False, cast=True, extra=None):
        guid = self.models.get(shape, material, uv, lightmap=static)
        components = {**self.transform(position, rotation, scale), "MeshRenderer": {"model": guid, "castsShadow": cast}}
        if static:
            components["Static"] = {}
        components.update(extra or {})
        return self.add(name, components)

    def light(self, name, position, color, intensity, range_, kind="Point", rotation=Q_ID, shadows=False):
        return self.add(name, {**self.transform(position, rotation), "Light": {"kind": kind, "color": [round(c, 4) for c in color], "intensity": intensity, "range": range_, "castsShadows": shadows}})


SUN_TOWARDS = norm((-0.5, 0.62, 0.55))  # direction towards the sun; light travels the other way

CAMERAS = {  # name: (eye, target, fovY)   (tools/showcase.py swaps the active camera per shot)
    "hero": ((0.6, 2.3, 8.2), (0.2, 1.5, -3.0), 1.0),
    "lightmaps": ((-4.0, 1.8, 0.3), (-7.0, 1.7, -5.5), 1.0),
    "reflections": ((2.6, 0.9, 5.6), (0.0, 1.0, -1.0), 1.0),
    "decals": ((3.2, 1.8, 3.5), (8.0, 1.8, -3.0), 1.0),
    "particles": ((3.2, 1.7, 0.0), (7.2, 1.3, -4.6), 0.95),
    "gtao": ((1.6, 1.5, -1.4), (3.2, 0.9, -6.0), 0.95),
    "lights": ((-0.5, 2.4, 6.5), (0.0, 2.8, -1.0), 1.05),
    "taa": ((-1.5, 1.5, 5.5), (-1.0, 1.2, 0.5), 0.8),
}


def build(folder):
    models = Models(folder)
    scene = Scene(models)

    # camera: the first entity, so it has the lowest id (the renderer takes the active camera with the lowest id)
    eye, target, fov = CAMERAS["hero"]
    scene.add("Camera", {**scene.transform(eye, look_at(eye, target)), "Camera": {"active": True, "farPlane": 120.0, "fovY": fov, "nearPlane": 0.1}})

    scene.light("Sun", (0, 10, 0), (1.0, 0.93, 0.82), 4.0, 100.0, kind="Directional", rotation=direction_rotation(tuple(-c for c in SUN_TOWARDS)), shadows=True)

    # --- courtyard shell: floor, walls
    scene.mesh("Floor", "quad", "floor", (0, 0, 0.5), Q_FLOOR, (20, 17, 1), uv=(10, 8.5))
    scene.add("Floor collider", {**scene.transform((0, -0.5, 0.5)), "RigidBody": {"kind": "Static"}, "Collider": {"shape": "Box", "halfExtents": [10, 0.5, 8.5]}})
    scene.mesh("Back wall", "quad", "plaster", (0, 3.0, -8.0), Q_ID, (20, 6, 1), uv=(10, 3))
    scene.mesh("Left wall", "quad", "plaster", (-10, 3.0, 0.5), Q_FACE_PX, (17, 6, 1), uv=(9, 3))
    scene.mesh("Right wall", "quad", "brick", (10, 3.0, 0.5), Q_FACE_NX, (17, 6, 1), uv=(6, 2))
    scene.mesh("Wall plinth back", "cube", "stone", (0, 0.15, -7.9), Q_ID, (20, 0.3, 0.3), cast=False)

    # --- colonnade and pergola
    for side in (-1, 1):
        for z in (4.0, 1.0, -2.0):
            scene.mesh("Pillar", "cylinder", "stone", (side * 6.5, 2.1, z), Q_ID, (0.7, 4.2, 0.7))
            scene.mesh("Pillar base", "cube", "stone", (side * 6.5, 0.15, z), Q_ID, (1.0, 0.3, 1.0))
            scene.mesh("Pillar cap", "cube", "stone", (side * 6.5, 4.3, z), Q_ID, (1.0, 0.2, 1.0))
    for z in (4.0, 1.0, -2.0):
        scene.mesh("Beam", "cube", "wood", (0, 4.5, z), Q_ID, (14.4, 0.28, 0.4))
    for side in (-1, 1):
        scene.mesh("Side beam", "cube", "wood", (side * 6.5, 4.75, 1.0), Q_ID, (0.4, 0.28, 6.4))
    for i in range(14):
        scene.mesh("Rafter", "cube", "wood", (-6.0 + i * 12.0 / 13, 4.82, 1.0), Q_ID, (0.14, 0.14, 6.6))

    # --- lamps: a row of coloured point lights (12 under the pergola, 24 small lanterns along the back wall)
    lamp = 0
    for z in (4.0, 1.0, -2.0):
        for x in (-4.5, -1.5, 1.5, 4.5):
            hue = lamp % 6
            rgb = colorsys.hsv_to_rgb(hue / 6.0, 0.75, 1.0)
            scene.mesh("Lamp cord", "cube", "iron", (x, 4.0, z), Q_ID, (0.03, 1.0, 0.03), cast=False)
            scene.mesh("Lamp bulb", "sphere", f"bulb_{hue}", (x, 3.45, z), Q_ID, (0.26, 0.26, 0.26), cast=False)
            scene.light("Lamp", (x, 3.35, z), rgb, 28.0, 7.0)
            lamp += 1
    for i in range(24):
        x = -5.75 + i * 0.5
        scene.mesh("Lantern", "sphere", "bulb_small", (x, 0.5, -7.6), Q_ID, (0.12, 0.12, 0.12), cast=False)
        scene.light("Lantern light", (x, 0.55, -7.4), (1.0, 0.72, 0.4), 2.2, 2.8)

    # --- PBR sample spheres: two rows on a plinth in front of the back wall
    scene.mesh("PBR plinth", "cube", "stone", (0.0, 0.35, -6.4), Q_ID, (7.4, 0.7, 1.6))
    scene.mesh("PBR plinth top", "cube", "stone", (0.0, 1.45, -6.9), Q_ID, (7.4, 0.3, 0.6))
    for i in range(5):
        x = (i - 2) * 1.35
        scene.mesh(f"PBR dielectric {i}", "sphere", f"pbr_dielectric_{i}", (x, 1.05, -6.3), Q_ID, (1.0, 1.0, 1.0))
        scene.mesh(f"PBR metal {i}", "sphere", f"pbr_metal_{i}", (x, 2.1, -6.9), Q_ID, (1.0, 1.0, 1.0))

    # --- shiny objects around the middle of the floor
    scene.mesh("Chrome pedestal", "cylinder", "stone", (0.0, 0.3, -1.2), Q_ID, (1.4, 0.6, 1.4))
    scene.mesh("Chrome sphere", "sphere", "chrome", (0.0, 1.5, -1.2), Q_ID, (1.8, 1.8, 1.8))
    scene.mesh("Gold sphere", "sphere", "gold", (-2.6, 0.55, -0.4), Q_ID, (1.1, 1.1, 1.1))
    scene.mesh("Copper sphere", "sphere", "copper", (2.5, 0.5, -0.2), Q_ID, (1.0, 1.0, 1.0))
    scene.mesh("Chrome cube", "cube", "chrome", (-2.2, 0.45, -3.6), qaxis((0, 1, 0), 28), (0.9, 0.9, 0.9))
    scene.mesh("Gold cube", "cube", "gold", (2.6, 0.4, -3.4), qaxis((0, 1, 0), -20), (0.8, 0.8, 0.8))
    scene.mesh("Crate", "cube", "wood", (4.2, 0.5, 2.6), qaxis((0, 1, 0), 15), (1.0, 1.0, 1.0))
    scene.mesh("Crate small", "cube", "wood", (4.4, 1.3, 2.7), qaxis((0, 1, 0), -25), (0.6, 0.6, 0.6))
    scene.mesh("Stone block", "cube", "stone", (-4.2, 0.4, 3.6), qaxis((0, 1, 0), 40), (1.4, 0.8, 0.9))

    # --- bouncing balls (dynamic bodies: they move all the time, which makes motion vectors and TAA visible)
    for i, (x, z, material) in enumerate([(-1.2, 3.2, "ball_red"), (0.4, 2.6, "ball_blue"), (1.8, 3.4, "ball_yellow"), (-0.4, 1.0, "ball_green"), (2.9, 1.2, "ball_white")]):
        scene.mesh(f"Ball {i}", "sphere", material, (x, 3.0 - 0.35 * i, z), Q_ID, (0.5, 0.5, 0.5),
                   extra={"RigidBody": {"kind": "Dynamic", "mass": 1.0, "restitution": 0.93, "friction": 0.2, "linearDamping": 0.0, "angularDamping": 0.0},
                          "Collider": {"shape": "Sphere", "radius": 0.5}})

    # --- braziers with GPU particles
    for name, (x, z) in (("Brazier right", (7.9, -4.6)), ("Brazier left", (-8.3, 1.6))):
        scene.mesh(name, "cylinder", "iron", (x, 0.45, z), Q_ID, (0.9, 0.9, 0.9))
        scene.mesh(name + " coals", "cylinder", "coal", (x, 0.92, z), Q_ID, (0.78, 0.08, 0.78), cast=False)
        scene.light(name + " light", (x, 1.5, z), (1.0, 0.55, 0.2), 40.0, 9.0, shadows=False)
        up = (-S2, 0, 0, S2)  # local +Z -> +Y
        for effect in ("fire", "smoke", "sparks"):
            scene.add(f"{name} {effect}", {**scene.transform((x, 1.0, z), up), "ParticleEmitter": {"effect": effect, "rateScale": 1.0}})

    # --- decals: bullet holes in a pattern on the back wall (above the plinth), the right wall and the floor
    rng = random.Random(3)
    serial = 1

    def decal(position, rotation, size, tint):
        nonlocal serial
        scene.add("Decal", {**scene.transform(position, rotation), "Decal": {"size": list(size), "color": list(tint), "fadeAngle": 1.3, "fadeDistance": 80.0, "normalStrength": 1.0, "serial": serial}})
        serial += 1

    for i in range(26):  # right wall: a spray of holes (the wall's inner face looks to -X, +Z of the decal = the normal)
        decal((9.95, 0.9 + rng.random() * 2.6, -6.0 + rng.random() * 7.5), Q_FACE_NX, (0.35 + rng.random() * 0.4,) * 2 + (0.3,), (1, 1, 1, 1))
    for i in range(14):  # back wall, left of the plinth and high up
        decal((-9.0 + rng.random() * 18.0, 3.4 + rng.random() * 1.9, -7.95), Q_ID, (0.4 + rng.random() * 0.4,) * 2 + (0.3,), (1, 1, 1, 1))
    for i in range(3):  # big scorch marks on the floor under the braziers and the middle
        decal((7.2 + i * 0.4, 0.0, -2.2 + i * 0.5), Q_FLOOR, (1.6, 1.6, 0.4), (0.2, 0.2, 0.2, 0.9))
    for i in range(12):
        decal((-3.0 + rng.random() * 6.0, 0.0, 3.0 + rng.random() * 3.5), Q_FLOOR, (0.5, 0.5, 0.4), (0.9, 0.5, 0.3, 1.0))

    # --- reflection probe over the whole courtyard, fog volumes
    scene.add("Reflection probe", {**scene.transform((0.0, 2.0, 0.5)), "ReflectionProbe": {"extents": [9.9, 3.0, 8.4], "blendDistance": 1.5, "resolution": 256, "importance": 0}})
    scene.add("Fog volume centre", {**scene.transform((0.0, 1.6, 0.0)), "FogVolume": {"size": [14.0, 3.2, 14.0], "color": [0.75, 0.85, 1.0], "density": 0.03, "blendDistance": 2.0}})
    scene.add("Fog volume brazier", {**scene.transform((7.9, 1.8, -4.6)), "FogVolume": {"size": [4.0, 3.6, 4.0], "color": [1.0, 0.8, 0.6], "density": 0.12, "blendDistance": 1.0}})

    # --- Cornell corner (Static: baked): 4 x 4 x 4 m room open towards +Z at x -9..-5, z -7.5..-3.5; the light is inside
    cx, cz = -7.0, -5.5
    scene.mesh("Cornell back wall", "quad", "white", (cx, 2.0, cz - 2.0), Q_ID, (4, 4, 1), static=True)
    scene.mesh("Cornell floor", "quad", "white", (cx, 0.03, cz), Q_FLOOR, (4, 4, 1), static=True)
    scene.mesh("Cornell ceiling", "quad", "white", (cx, 4.0, cz), Q_CEIL, (4, 4, 1), static=True)
    scene.mesh("Cornell left wall", "quad", "red", (cx - 2.0, 2.0, cz), Q_FACE_PX, (4, 4, 1), static=True)
    scene.mesh("Cornell right wall", "quad", "green", (cx + 2.0, 2.0, cz), Q_FACE_NX, (4, 4, 1), static=True)
    scene.mesh("Cornell tall box", "cube", "white", (cx - 0.7, 1.2, cz - 0.9), qaxis((0, 1, 0), 18), (1.2, 2.4, 1.2), static=True)
    scene.mesh("Cornell short box", "cube", "white", (cx + 0.8, 0.6, cz + 0.4), qaxis((0, 1, 0), -16), (1.2, 1.2, 1.2), static=True)
    scene.light("Cornell light", (cx, 3.5, cz), (1.0, 0.95, 0.85), 12.0, 9.0)

    return scene


def write_project(folder):
    folder = Path(folder)
    for sub in ("assets", "scenes", "particles", "config"):
        (folder / sub).mkdir(parents=True, exist_ok=True)
    (folder / "showcase.stokproj").write_text(json.dumps({"name": "Showcase", "engineVersion": "0.2.0", "startScene": "scenes/showcase.scene", "settings": {"fixedTickRate": 60}}, indent=2) + "\n")
    sun = " ".join(f"{c:.3f}" for c in SUN_TOWARDS)
    (folder / "config" / "project.cfg").write_text(
        "# Showcase project defaults: sky lighting (needed by the reflection probe) and the sun direction of the scene's Sun entity.\n"
        "render.environment = sky\n"
        f'render.environment.sun = "{sun}"\n'
        "render.environment.intensity = 0.5\n"
        "render.exposure.auto = false\n"
        "render.exposure = 1.0\n"
        "camera.fly_speed = 4\n")
    fps_particles = Path(__file__).resolve().parent.parent / "projects" / "fps_game" / "particles"
    for name in ("impact_sparks.json", "muzzle_flash.json"):
        shutil.copyfile(fps_particles / name, folder / "particles" / name)
    effects = {
        "fire": {"additive": True, "rate": 140, "lifetimeMin": 0.7, "lifetimeMax": 1.3, "speedMin": 1.5, "speedMax": 3.0, "coneAngle": 0.22, "radius": 0.25,
                 "sizeStart": 0.95, "sizeEnd": 0.15, "color0": [5.0, 1.8, 0.35, 1.0], "color1": [1.2, 0.1, 0.0, 0.0], "gravity": [0.0, 1.5, 0.0], "drag": 0.6, "softness": 0.3, "spin": 1.5},
        "smoke": {"additive": False, "rate": 24, "lifetimeMin": 2.5, "lifetimeMax": 3.5, "speedMin": 0.6, "speedMax": 1.2, "coneAngle": 0.3, "radius": 0.3,
                  "sizeStart": 0.8, "sizeEnd": 3.0, "color0": [0.22, 0.22, 0.24, 0.5], "color1": [0.1, 0.1, 0.12, 0.0], "gravity": [0.0, 0.6, 0.0], "drag": 0.8, "softness": 0.6, "spin": 0.4},
        "sparks": {"additive": True, "rate": 28, "lifetimeMin": 0.8, "lifetimeMax": 1.6, "speedMin": 2.0, "speedMax": 4.5, "coneAngle": 0.7, "radius": 0.2,
                   "sizeStart": 0.035, "sizeEnd": 0.01, "color0": [8.0, 3.5, 0.6, 1.0], "color1": [3.0, 0.5, 0.1, 0.0], "gravity": [0.0, -6.0, 0.0], "drag": 0.3, "softness": 0.0, "stretch": 0.05},
    }
    for name, data in effects.items():
        (folder / "particles" / f"{name}.json").write_text(json.dumps({"$type": "stok.ParticleEffect", **data}, indent=2) + "\n")
    make_textures(folder)
    scene = build(folder)
    (folder / "scenes" / "showcase.scene").write_text(json.dumps({"entities": scene.entities, "format": "stok.scene", "version": 1}, indent=2) + "\n")
    (folder / "cameras.json").write_text(json.dumps({k: {"eye": v[0], "target": v[1], "fovY": v[2], "rotation": look_at(v[0], v[1])} for k, v in CAMERAS.items()}, indent=2) + "\n")
    print(f"{len(scene.entities)} entities, {len(scene.models.made)} models -> {folder}")


if __name__ == "__main__":
    out = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parent.parent / "projects" / "showcase"
    write_project(out)
