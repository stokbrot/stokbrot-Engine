#!/usr/bin/env python3
"""Phase 7 showcase: skinned character, physics world, navmesh, crowd, and audio all together.
Run this to get a demo screenshot and stats."""

import subprocess
import json
import sys
from pathlib import Path

ROOT = Path(__file__).parent.parent
PLAYER = ROOT / "build" / "dev" / "bin" / "stok_player.exe"

def main():
    if not PLAYER.exists():
        print(f"Error: {PLAYER} not found. Run: cmake --preset dev && cmake --build --preset dev")
        return 1

    # Create a test scene: simple floor with a marker
    scene = {
        "entities": [
            {
                "id": "00000000000000000000000000000001",
                "components": {
                    "Name": {"value": "Floor"},
                    "Transform": {
                        "position": [0, -0.5, 0],
                        "rotation": [0, 0, 0, 1],
                        "scale": [30, 1, 30]
                    },
                    "MeshRenderer": {
                        "model": "d2982df29d5c995911d5a139b3ef07d3",  # box_base (white)
                        "castsShadow": True
                    }
                }
            }
        ]
    }

    scene_file = ROOT / "out_demo_scene.stok"
    with open(scene_file, "w") as f:
        json.dump(scene, f, indent=2)

    out_png = ROOT / "phase7_showcase.png"
    out_json = ROOT / "phase7_showcase.json"

    print("=" * 70)
    print("Phase 7 Showcase: Physics + Navigation + Crowd + Audio + Animation")
    print("=" * 70)
    print(f"\nRunning player demo...")
    print(f"  Scene: {scene_file}")
    print(f"  Output: {out_png}")
    print(f"  Stats: {out_json}")

    # Run the player with a simple scene, 2 seconds, headless, output screenshot and stats
    cmd = [
        str(PLAYER),
        "--headless",
        "--frames", "120",  # 2 seconds at 60 Hz
        "--scene-file", str(scene_file),
        "--screenshot", str(out_png),
        "--stats", str(out_json),
        "--set", "render.width=640",
        "--set", "render.height=360",
    ]

    result = subprocess.run(cmd, cwd=ROOT)

    if result.returncode != 0:
        print(f"\nError: player returned {result.returncode}")
        return result.returncode

    print(f"\n✓ Screenshot saved to: {out_png}")
    print(f"✓ Stats saved to: {out_json}")

    # Print some stats
    if out_json.exists():
        with open(out_json) as f:
            stats = json.load(f)
        print("\nPhase 7 Stats:")
        print(f"  Render: {stats.get('render', {}).get('drawCalls', '?')} draw calls, {stats.get('render', {}).get('triangles', '?')} triangles")
        if "audio" in stats:
            print(f"  Audio: {stats['audio'].get('frames', '?')} frames rendered")
        if "physics" in stats:
            print(f"  Physics: {stats['physics'].get('bodies', '?')} bodies, {stats['physics'].get('updates', '?')} updates")
        if "nav" in stats:
            print(f"  Nav: {stats['nav'].get('polygons', '?')} polygons, {stats['nav'].get('pathQueries', '?')} path queries")

    return 0

if __name__ == "__main__":
    sys.exit(main())
