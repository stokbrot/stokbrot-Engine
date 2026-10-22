#!/usr/bin/env python3
"""Writes the small glTF test models in test_assets/models/ (Task 3.3a).

The models are generated, not downloaded, so they have no third-party licence (they are CC0, see test_assets/README.md).
Run `python tools/make_test_models.py` to regenerate them; the output is deterministic.

  box.gltf         a unit cube, external box.bin, 24 vertices / 12 triangles, normals + uvs, uint16 indices
  multi_node.gltf  embedded base64 buffer: two meshes (one with two primitives, one with tangents), a node hierarchy with
                   TRS and matrix transforms, the first mesh instanced twice
  grid.glb         a 33x33 wavy grid (2048 triangles, uint16 indices, no normals) as a binary glTF
  cutout.glb       Task 3.5: a ring-shaped alpha-mask quad (double sided, base colour texture embedded as a PNG in a buffer view) in front of a
                   single-sided opaque blue backdrop quad: materials, image sub-assets, alpha mask and double-sided drawing
  skinned_arm.glb  Task 7.8b: a two-joint strip (a 1 m "base" joint with a child "tip" joint 1 m above it) with weights 1 / 0.5+0.5 / 1 along
                   its height, the skin's joint list in the order [tip, base] (so the importer must reorder), a mesh node placed at x=5 (a
                   skinned mesh node's transform is ignored) and one animation "bend": the tip rotates 90 degrees about Z while the base moves
                   1 m along +X; a further channel targets the mesh node and is ignored
"""
import base64
import json
import math
import os
import struct
import sys
import zlib

OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "test_assets", "models")

FLOAT, USHORT, UINT = 5126, 5123, 5125
ARRAY_BUFFER, ELEMENT_ARRAY_BUFFER = 34962, 34963


class Builder:
    """Collects binary data and the bufferViews/accessors that point into it."""

    def __init__(self):
        self.data = bytearray()
        self.views = []
        self.accessors = []

    def _align(self):
        while len(self.data) % 4:
            self.data.append(0)

    def add(self, blob, target, component, count, kind, with_bounds=False, values=None):
        self._align()
        view = {"buffer": 0, "byteOffset": len(self.data), "byteLength": len(blob), "target": target}
        self.data += blob
        self.views.append(view)
        accessor = {"bufferView": len(self.views) - 1, "componentType": component, "count": count, "type": kind}
        if with_bounds:
            width = len(values[0])
            accessor["min"] = [min(v[i] for v in values) for i in range(width)]
            accessor["max"] = [max(v[i] for v in values) for i in range(width)]
        self.accessors.append(accessor)
        return len(self.accessors) - 1

    def floats(self, values, kind, bounds=False):
        flat = [c for v in values for c in v]
        return self.add(struct.pack("<%df" % len(flat), *flat), ARRAY_BUFFER, FLOAT, len(values), kind, bounds, values)

    def indices(self, values):
        return self.add(struct.pack("<%dH" % len(values), *values), ELEMENT_ARRAY_BUFFER, USHORT, len(values), "SCALAR")


def write_json(name, doc):
    with open(os.path.join(OUT, name), "w", encoding="utf-8", newline="\n") as f:
        json.dump(doc, f, indent=2)
        f.write("\n")


def box():
    b = Builder()
    faces = [  # normal, tangent-free; each face is 4 corners
        ((0, 0, 1), [(-1, -1, 1), (1, -1, 1), (1, 1, 1), (-1, 1, 1)]),
        ((0, 0, -1), [(1, -1, -1), (-1, -1, -1), (-1, 1, -1), (1, 1, -1)]),
        ((1, 0, 0), [(1, -1, 1), (1, -1, -1), (1, 1, -1), (1, 1, 1)]),
        ((-1, 0, 0), [(-1, -1, -1), (-1, -1, 1), (-1, 1, 1), (-1, 1, -1)]),
        ((0, 1, 0), [(-1, 1, 1), (1, 1, 1), (1, 1, -1), (-1, 1, -1)]),
        ((0, -1, 0), [(-1, -1, -1), (1, -1, -1), (1, -1, 1), (-1, -1, 1)]),
    ]
    positions, normals, uvs, indices = [], [], [], []
    corner_uv = [(0, 1), (1, 1), (1, 0), (0, 0)]
    for normal, corners in faces:
        base = len(positions)
        for corner, uv in zip(corners, corner_uv):
            positions.append(tuple(0.5 * c for c in corner))
            normals.append(normal)
            uvs.append(uv)
        indices += [base, base + 1, base + 2, base, base + 2, base + 3]
    pos = b.floats(positions, "VEC3", bounds=True)
    nor = b.floats(normals, "VEC3")
    tex = b.floats(uvs, "VEC2")
    idx = b.indices(indices)
    with open(os.path.join(OUT, "box.bin"), "wb") as f:
        f.write(b.data)
    write_json("box.gltf", {
        "asset": {"version": "2.0", "generator": "tools/make_test_models.py"},
        "scene": 0,
        "scenes": [{"nodes": [0]}],
        "nodes": [{"mesh": 0, "name": "box"}],
        "meshes": [{"primitives": [{"attributes": {"POSITION": pos, "NORMAL": nor, "TEXCOORD_0": tex}, "indices": idx, "material": 0}]}],
        "materials": [{"name": "box material"}],
        "buffers": [{"uri": "box.bin", "byteLength": len(b.data)}],
        "bufferViews": b.views,
        "accessors": b.accessors,
    })


def multi_node():
    b = Builder()
    # mesh 0, primitive A: a quad with normals, uvs and tangents; primitive B: one triangle, positions only, no indices
    quad = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]
    quad_n = [(0, 0, 1)] * 4
    quad_uv = [(0, 1), (1, 1), (1, 0), (0, 0)]
    quad_t = [(1, 0, 0, 1)] * 4
    a_pos = b.floats(quad, "VEC3", bounds=True)
    a_nor = b.floats(quad_n, "VEC3")
    a_uv = b.floats(quad_uv, "VEC2")
    a_tan = b.floats(quad_t, "VEC4")
    a_idx = b.indices([0, 1, 2, 0, 2, 3])
    tri = [(0, 0, 0.5), (1, 0, 0.5), (0.5, 1, 0.5)]
    b_pos = b.floats(tri, "VEC3", bounds=True)
    # mesh 1: a tilted triangle strip of 2 triangles, normals only
    strip = [(-1, 0, 0), (0, 0, 0), (-1, 1, 0), (0, 1.5, 0)]
    s_pos = b.floats(strip, "VEC3", bounds=True)
    s_nor = b.floats([(0, 0, 1)] * 4, "VEC3")
    s_idx = b.indices([0, 1, 2, 2, 1, 3])
    c, s = math.cos(math.pi / 4), math.sin(math.pi / 4)  # 90 degrees about Y as a quaternion
    matrix = [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 5, 0, 0, 1]  # column-major: translate x by 5
    nodes = [
        {"name": "root", "translation": [1, 2, 3], "rotation": [0, s, 0, c], "scale": [2, 2, 2], "children": [1, 2]},
        {"name": "quad instance", "mesh": 0, "translation": [0, 1, 0]},
        {"name": "strip instance", "mesh": 1, "matrix": matrix},
        {"name": "second quad", "mesh": 0, "translation": [-3, 0, 0]},
    ]
    uri = "data:application/octet-stream;base64," + base64.b64encode(bytes(b.data)).decode("ascii")
    write_json("multi_node.gltf", {
        "asset": {"version": "2.0", "generator": "tools/make_test_models.py"},
        "scene": 0,
        "scenes": [{"nodes": [0, 3]}],
        "nodes": nodes,
        "meshes": [
            {"name": "quad+triangle", "primitives": [
                {"attributes": {"POSITION": a_pos, "NORMAL": a_nor, "TEXCOORD_0": a_uv, "TANGENT": a_tan}, "indices": a_idx, "material": 0},
                {"attributes": {"POSITION": b_pos}, "material": 1},
            ]},
            {"name": "strip", "primitives": [{"attributes": {"POSITION": s_pos, "NORMAL": s_nor}, "indices": s_idx}]},
        ],
        "materials": [{"name": "a"}, {"name": "b"}],
        "buffers": [{"uri": uri, "byteLength": len(b.data)}],
        "bufferViews": b.views,
        "accessors": b.accessors,
    })


def grid():
    n = 32  # quads per side
    b = Builder()
    positions, uvs = [], []
    for j in range(n + 1):
        for i in range(n + 1):
            x, z = i / n * 4 - 2, j / n * 4 - 2
            positions.append((x, 0.25 * math.sin(2.1 * x) * math.cos(1.7 * z), z))
            uvs.append((i / n, j / n))
    indices = []
    for j in range(n):
        for i in range(n):
            a = j * (n + 1) + i
            indices += [a, a + n + 1, a + 1, a + 1, a + n + 1, a + n + 2]
    pos = b.floats(positions, "VEC3", bounds=True)
    tex = b.floats(uvs, "VEC2")
    idx = b.indices(indices)
    doc = {
        "asset": {"version": "2.0", "generator": "tools/make_test_models.py"},
        "scene": 0,
        "scenes": [{"nodes": [0]}],
        "nodes": [{"mesh": 0, "name": "grid"}],
        "meshes": [{"primitives": [{"attributes": {"POSITION": pos, "TEXCOORD_0": tex}, "indices": idx}]}],
        "buffers": [{"byteLength": len(b.data)}],
        "bufferViews": b.views,
        "accessors": b.accessors,
    }
    json_bytes = json.dumps(doc, separators=(",", ":")).encode("utf-8")
    json_bytes += b" " * (-len(json_bytes) % 4)
    bin_bytes = bytes(b.data) + b"\0" * (-len(b.data) % 4)
    total = 12 + 8 + len(json_bytes) + 8 + len(bin_bytes)
    with open(os.path.join(OUT, "grid.glb"), "wb") as f:
        f.write(struct.pack("<III", 0x46546C67, 2, total))
        f.write(struct.pack("<II", len(json_bytes), 0x4E4F534A) + json_bytes)
        f.write(struct.pack("<II", len(bin_bytes), 0x004E4942) + bin_bytes)


def skinned_arm():
    b = Builder()
    positions = [(-0.25, 0, 0), (0.25, 0, 0), (-0.25, 1, 0), (0.25, 1, 0), (-0.25, 2, 0), (0.25, 2, 0)]
    normals = [(0, 0, 1)] * 6
    # skin joint list order: slot 0 = tip (node 2), slot 1 = base (node 1)
    joints = [(1, 0, 0, 0), (1, 0, 0, 0), (1, 0, 0, 0), (1, 0, 0, 0), (0, 0, 0, 0), (0, 0, 0, 0)]
    weights = [(1, 0, 0, 0), (1, 0, 0, 0), (0.5, 0.5, 0, 0), (0.5, 0.5, 0, 0), (1, 0, 0, 0), (1, 0, 0, 0)]
    indices = [0, 1, 2, 1, 3, 2, 2, 3, 4, 3, 5, 4]
    pos = b.floats(positions, "VEC3", bounds=True)
    nrm = b.floats(normals, "VEC3")
    jnt = b.add(b"".join(struct.pack("<4B", *j) for j in joints), ARRAY_BUFFER, 5121, 6, "VEC4")
    wgt = b.floats(weights, "VEC4")
    idx = b.indices(indices)
    # column-major inverse bind matrices: tip = translate(0, -1, 0), base = identity
    tip_ibm = [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, -1, 0, 1]
    base_ibm = [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1]
    ibm = b.add(struct.pack("<32f", *(tip_ibm + base_ibm)), ARRAY_BUFFER, FLOAT, 2, "MAT4")
    times = b.floats([(0.0,), (1.0,)], "SCALAR", bounds=True)
    s2 = math.sqrt(0.5)
    tip_rot = b.floats([(0, 0, 0, 1), (0, 0, s2, s2)], "VEC4")
    base_move = b.floats([(0, 0, 0), (1, 0, 0)], "VEC3")
    mesh_move = b.floats([(5, 0, 0), (6, 0, 0)], "VEC3")
    doc = {
        "asset": {"version": "2.0", "generator": "tools/make_test_models.py"},
        "scene": 0,
        "scenes": [{"nodes": [0, 1]}],
        "nodes": [
            {"name": "skin_mesh", "mesh": 0, "skin": 0, "translation": [5, 0, 0]},
            {"name": "base", "children": [2]},
            {"name": "tip", "translation": [0, 1, 0]},
        ],
        "meshes": [{"primitives": [{"attributes": {"POSITION": pos, "NORMAL": nrm, "JOINTS_0": jnt, "WEIGHTS_0": wgt}, "indices": idx}]}],
        "skins": [{"joints": [2, 1], "inverseBindMatrices": ibm, "skeleton": 1}],
        "animations": [{
            "name": "bend",
            "samplers": [{"input": times, "output": tip_rot}, {"input": times, "output": base_move}, {"input": times, "output": mesh_move}],
            "channels": [{"sampler": 0, "target": {"node": 2, "path": "rotation"}},
                         {"sampler": 1, "target": {"node": 1, "path": "translation"}},
                         {"sampler": 2, "target": {"node": 0, "path": "translation"}}],
        }],
        "buffers": [{"byteLength": len(b.data)}],
        "bufferViews": b.views,
        "accessors": b.accessors,
    }
    json_bytes = json.dumps(doc, separators=(",", ":")).encode("utf-8")
    json_bytes += b" " * (-len(json_bytes) % 4)
    bin_bytes = bytes(b.data) + b"\0" * (-len(b.data) % 4)
    total = 12 + 8 + len(json_bytes) + 8 + len(bin_bytes)
    with open(os.path.join(OUT, "skinned_arm.glb"), "wb") as f:
        f.write(struct.pack("<III", 0x46546C67, 2, total))
        f.write(struct.pack("<II", len(json_bytes), 0x4E4F534A) + json_bytes)
        f.write(struct.pack("<II", len(bin_bytes), 0x004E4942) + bin_bytes)


def png_rgba(width, height, pixel):
    """A deterministic RGBA8 PNG (stdlib only); pixel(x, y) -> (r, g, b, a)."""
    rows = b"".join(b"\x00" + bytes(c for x in range(width) for c in pixel(x, y)) for y in range(height))

    def chunk(kind, data):
        body = kind + data
        return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body))

    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(rows, 9)) + chunk(b"IEND", b""))


def cutout():
    size = 32

    def ring(x, y):  # opaque between radius 6 and 14 around the centre, fully transparent elsewhere; the colour runs from orange to yellow
        d = math.hypot(x + 0.5 - size / 2, y + 0.5 - size / 2)
        alpha = 255 if 6 <= d <= 14 else 0
        return (255, 120 + int(135 * y / (size - 1)), 20, alpha)

    image = png_rgba(size, size, ring)
    b = Builder()
    quad = [(-1, -1, 0), (1, -1, 0), (1, 1, 0), (-1, 1, 0)]
    back = [(-1.5, -1.5, -0.5), (1.5, -1.5, -0.5), (1.5, 1.5, -0.5), (-1.5, 1.5, -0.5)]
    uv = [(0, 1), (1, 1), (1, 0), (0, 0)]
    normal = [(0, 0, 1)] * 4
    q_pos, q_nor, q_uv = b.floats(quad, "VEC3", bounds=True), b.floats(normal, "VEC3"), b.floats(uv, "VEC2")
    q_idx = b.indices([0, 1, 2, 0, 2, 3])
    k_pos, k_nor, k_uv = b.floats(back, "VEC3", bounds=True), b.floats(normal, "VEC3"), b.floats(uv, "VEC2")
    k_idx = b.indices([0, 1, 2, 0, 2, 3])
    b._align()
    image_view = {"buffer": 0, "byteOffset": len(b.data), "byteLength": len(image)}
    b.data += image
    b.views.append(image_view)
    doc = {
        "asset": {"version": "2.0", "generator": "tools/make_test_models.py"},
        "scene": 0,
        "scenes": [{"nodes": [0, 1]}],
        "nodes": [{"mesh": 0, "name": "ring"}, {"mesh": 1, "name": "backdrop"}],
        "meshes": [
            {"primitives": [{"attributes": {"POSITION": q_pos, "NORMAL": q_nor, "TEXCOORD_0": q_uv}, "indices": q_idx, "material": 0}]},
            {"primitives": [{"attributes": {"POSITION": k_pos, "NORMAL": k_nor, "TEXCOORD_0": k_uv}, "indices": k_idx, "material": 1}]},
        ],
        "materials": [
            {"name": "ring", "alphaMode": "MASK", "alphaCutoff": 0.5, "doubleSided": True,
             "pbrMetallicRoughness": {"baseColorFactor": [1, 1, 1, 1], "baseColorTexture": {"index": 0}}},
            {"name": "backdrop", "pbrMetallicRoughness": {"baseColorFactor": [0.1, 0.25, 0.8, 1]}},
        ],
        "textures": [{"source": 0}],
        "images": [{"bufferView": len(b.views) - 1, "mimeType": "image/png"}],
        "buffers": [{"byteLength": len(b.data)}],
        "bufferViews": b.views,
        "accessors": b.accessors,
    }
    json_bytes = json.dumps(doc, separators=(",", ":")).encode("utf-8")
    json_bytes += b" " * (-len(json_bytes) % 4)
    bin_bytes = bytes(b.data) + b"\0" * (-len(b.data) % 4)
    total = 12 + 8 + len(json_bytes) + 8 + len(bin_bytes)
    with open(os.path.join(OUT, "cutout.glb"), "wb") as f:
        f.write(struct.pack("<III", 0x46546C67, 2, total))
        f.write(struct.pack("<II", len(json_bytes), 0x4E4F534A) + json_bytes)
        f.write(struct.pack("<II", len(bin_bytes), 0x004E4942) + bin_bytes)


if __name__ == "__main__":
    os.makedirs(OUT, exist_ok=True)
    box()
    multi_node()
    grid()
    cutout()
    skinned_arm()
    print("wrote", sorted(os.listdir(OUT)))
    sys.exit(0)
