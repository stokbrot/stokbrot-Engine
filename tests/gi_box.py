#!/usr/bin/env python3
"""Task 11.9b: the `gi_box` test project, a Cornell box, created headless (no editor, no binary asset in git).

Usage: gi_box.py <folder>      writes <folder>/gi_box.stokproj, assets/*.gltf (+ .meta) and scenes/gi_box.scene

The room is 4 x 4 x 4 m (x -2..2, y 0..4, z -2..2), open towards +Z: a red left wall, a green right wall, white floor, ceiling and back wall, a
tall and a short white box, one point light under the ceiling. Every renderer is Static and has a model with lightmap UVs (the cooker makes them).
"""
import base64
import json
import math
import struct
import sys
from pathlib import Path

LIGHT_POSITION = (0.0, 3.5, 0.0)
LIGHT_INTENSITY = 30.0  # candela

COLORS = {"white": (0.73, 0.73, 0.73), "red": (0.65, 0.05, 0.05), "green": (0.12, 0.45, 0.15)}
GUIDS = {
    "quad_white": "6a1b0000000000000000000000000001",
    "quad_red": "6a1b0000000000000000000000000002",
    "quad_green": "6a1b0000000000000000000000000003",
    "cube_white": "6a1b0000000000000000000000000004",
}
S2 = math.sqrt(0.5)


def gltf(name, positions, normals, uvs, indices, color):
    blob = bytearray()
    views = []
    accessors = []

    def add(data, fmt, comp, ctype, target, minmax=False):
        while len(blob) % 4:
            blob.append(0)
        offset = len(blob)
        count = len(data)
        for item in data:
            blob.extend(struct.pack("<" + fmt * comp, *item) if comp > 1 else struct.pack("<" + fmt, item))
        views.append({"buffer": 0, "byteOffset": offset, "byteLength": len(blob) - offset, "target": target})
        accessor = {"bufferView": len(views) - 1, "componentType": ctype, "count": count, "type": {1: "SCALAR", 2: "VEC2", 3: "VEC3"}[comp]}
        if minmax:
            accessor["min"] = [min(p[i] for p in data) for i in range(3)]
            accessor["max"] = [max(p[i] for p in data) for i in range(3)]
        accessors.append(accessor)
        return len(accessors) - 1

    pos = add(positions, "f", 3, 5126, 34962, True)
    nor = add(normals, "f", 3, 5126, 34962)
    tex = add(uvs, "f", 2, 5126, 34962)
    idx = add(indices, "H", 1, 5123, 34963)
    document = {
        "asset": {"version": "2.0", "generator": "tests/gi_box.py"},
        "scene": 0,
        "scenes": [{"nodes": [0]}],
        "nodes": [{"mesh": 0, "name": name}],
        "meshes": [{"name": name, "primitives": [{"attributes": {"POSITION": pos, "NORMAL": nor, "TEXCOORD_0": tex}, "indices": idx, "material": 0}]}],
        "materials": [{"name": name, "pbrMetallicRoughness": {"baseColorFactor": [*color, 1.0], "metallicFactor": 0.0, "roughnessFactor": 1.0}}],
        "buffers": [{"byteLength": len(blob), "uri": "data:application/octet-stream;base64," + base64.b64encode(bytes(blob)).decode()}],
        "bufferViews": views,
        "accessors": accessors,
    }
    return json.dumps(document, indent=1)


def quad():
    positions = [(-0.5, -0.5, 0.0), (0.5, -0.5, 0.0), (0.5, 0.5, 0.0), (-0.5, 0.5, 0.0)]
    normals = [(0.0, 0.0, 1.0)] * 4
    uvs = [(0.0, 1.0), (1.0, 1.0), (1.0, 0.0), (0.0, 0.0)]
    return positions, normals, uvs, [0, 1, 2, 0, 2, 3]


def cube():
    positions, normals, uvs, indices = [], [], [], []
    axes = [((1, 0, 0), (0, 1, 0)), ((0, 1, 0), (0, 0, 1)), ((0, 0, 1), (1, 0, 0))]
    for sign in (1, -1):
        for u, v in axes:
            n = (u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0])
            if sign < 0:
                u, v = v, u
                n = tuple(-c for c in n)
            base = len(positions)
            for a, b in ((-1, -1), (1, -1), (1, 1), (-1, 1)):
                positions.append(tuple(0.5 * (n[i] + a * u[i] + b * v[i]) for i in range(3)))
                normals.append(tuple(float(c) for c in n))
                uvs.append((0.5 + 0.5 * a, 0.5 - 0.5 * b))
            indices += [base, base + 1, base + 2, base, base + 2, base + 3]
    return positions, normals, uvs, indices


def entity(index, name, components, parent=None):
    return {"id": "%032x" % index, "components": {"Name": {"value": name}, **components}}


def mesh_entity(index, name, model, position, rotation, scale):
    return entity(index, name, {
        "Transform": {"position": list(position), "rotation": list(rotation), "scale": list(scale)},
        "MeshRenderer": {"model": GUIDS[model], "castsShadow": True},
        "Static": {},
    })


def create(folder):
    folder = Path(folder)
    (folder / "assets").mkdir(parents=True, exist_ok=True)
    (folder / "scenes").mkdir(parents=True, exist_ok=True)
    (folder / "gi_box.stokproj").write_text(json.dumps({"name": "GI Box", "engineVersion": "0.2.0", "startScene": "scenes/gi_box.scene"}, indent=2) + "\n")
    meshes = {"quad": quad(), "cube": cube()}
    for key, guid in GUIDS.items():
        shape, color = key.split("_")
        (folder / "assets" / (key + ".gltf")).write_text(gltf(key, *meshes[shape], COLORS[color]))
        (folder / "assets" / (key + ".gltf.meta")).write_text(json.dumps({"guid": guid, "importer": "model", "metaVersion": 1, "settings": {"lightmapTexelsPerMeter": 8}}, indent=2) + "\n")
    entities = [
        mesh_entity(1, "Back wall", "quad_white", (0, 2, -2), (0, 0, 0, 1), (4, 4, 1)),
        mesh_entity(2, "Floor", "quad_white", (0, 0, 0), (-S2, 0, 0, S2), (4, 4, 1)),
        mesh_entity(3, "Ceiling", "quad_white", (0, 4, 0), (S2, 0, 0, S2), (4, 4, 1)),
        mesh_entity(4, "Left wall", "quad_red", (-2, 2, 0), (0, S2, 0, S2), (4, 4, 1)),
        mesh_entity(5, "Right wall", "quad_green", (2, 2, 0), (0, -S2, 0, S2), (4, 4, 1)),
        mesh_entity(6, "Tall box", "cube_white", (-0.8, 1.2, -0.7), (0, math.sin(math.radians(10)), 0, math.cos(math.radians(10))), (1.2, 2.4, 1.2)),
        mesh_entity(7, "Short box", "cube_white", (0.9, 0.6, 0.5), (0, math.sin(math.radians(-8)), 0, math.cos(math.radians(-8))), (1.2, 1.2, 1.2)),
        entity(8, "Light", {
            "Transform": {"position": list(LIGHT_POSITION), "rotation": [0, 0, 0, 1], "scale": [1, 1, 1]},
            "Light": {"kind": "Point", "color": [1.0, 1.0, 1.0], "intensity": LIGHT_INTENSITY, "range": 30.0, "castsShadows": False},
        }),
        entity(9, "Camera", {
            "Transform": {"position": [0, 2, 7], "rotation": [0, 0, 0, 1], "scale": [1, 1, 1]},
            "Camera": {"active": True, "farPlane": 100.0, "fovY": 1.0471976, "nearPlane": 0.1},
        }),
    ]
    (folder / "scenes" / "gi_box.scene").write_text(json.dumps({"entities": entities, "format": "stok.scene", "version": 1}, indent=2) + "\n")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    create(sys.argv[1])
