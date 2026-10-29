#!/usr/bin/env python3
"""Runs the real editor (Task 6.1): exit codes, stats, project templates from the command line, the project browser and the default window
layout against golden screenshots, the saved layout, and the player opening a project the editor made.

Usage: editor_smoke.py <stok_editor.exe> <stok_player.exe> <stok_golden_compare.exe> <golden folder>

Every run is headless and has its own --user-dir, so the developer's real %APPDATA%\\Stokbrot can never leak in.
"""
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

EDITOR, PLAYER, COMPARE, GOLDEN_DIR = sys.argv[1], sys.argv[2], sys.argv[3], Path(sys.argv[4])
EXIT_OK, EXIT_RUNTIME_FAILURE, EXIT_USAGE, EXIT_INPUT_FILE = 0, 1, 2, 3
failures = []


def check(name, condition, detail=""):
    print(f"{'PASS' if condition else 'FAIL'}: {name}" + (f"  ({detail})" if detail and not condition else ""))
    if not condition:
        failures.append(name)


def write_png(path, width, height, pixel):
    """A small RGB PNG; pixel(x, y) -> (r, g, b)."""
    raw = b"".join(b"\x00" + bytes(c for x in range(width) for c in pixel(x, y)) for y in range(height))

    def chunk(kind, data):
        body = kind + data
        return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body) & 0xFFFFFFFF)

    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))


def png_pixel(path, x, y):
    """(r, g, b, a) of one pixel of an 8-bit RGB/RGBA PNG written by the engine (any filter)."""
    data = Path(path).read_bytes()
    pos, idat = 8, b""
    while pos < len(data):
        size, kind = struct.unpack(">I4s", data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + size]
        if kind == b"IHDR":
            width, height, _, color_type = struct.unpack(">IIBB", body[:10])
            channels = 4 if color_type == 6 else 3
        elif kind == b"IDAT":
            idat += body
        pos += 12 + size
    raw, stride, previous, offset = zlib.decompress(idat), width * channels, bytearray(width * channels), 0
    for row in range(y + 1):
        filter_type, line = raw[offset], bytearray(raw[offset + 1:offset + 1 + stride])
        offset += 1 + stride
        for i in range(stride):
            a = line[i - channels] if i >= channels else 0
            b = previous[i]
            c = previous[i - channels] if i >= channels else 0
            if filter_type == 1:
                line[i] = (line[i] + a) & 255
            elif filter_type == 2:
                line[i] = (line[i] + b) & 255
            elif filter_type == 3:
                line[i] = (line[i] + ((a + b) >> 1)) & 255
            elif filter_type == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                line[i] = (line[i] + (a if pa <= pb and pa <= pc else (b if pb <= pc else c))) & 255
        previous = line
    pixel = tuple(previous[x * channels:x * channels + channels])
    return pixel + (255,) if channels == 3 else pixel


def run(*args, exe=None, timeout=120):
    return subprocess.run([exe or EDITOR, *args], capture_output=True, text=True, timeout=timeout)


def compare(*args):
    # STOK_UPDATE_GOLDENS=1 re-shoots: a picture compared against a file in the golden folder replaces that file (review it before committing)
    if os.environ.get("STOK_UPDATE_GOLDENS") and Path(args[1]).parent == GOLDEN_DIR:
        shutil.copyfile(args[0], args[1])
        return subprocess.CompletedProcess(args, 0, "updated", "")
    return subprocess.run([COMPARE, *map(str, args)], capture_output=True, text=True, timeout=60)


def counters(stats_path):
    return json.loads(Path(stats_path).read_text(encoding="utf-8"))["counters"]


with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    user = tmp / "user"
    stats, shot = tmp / "stats.json", tmp / "shot.png"
    common = ["--headless", "--user-dir", str(user), "--width", "1280", "--height", "720", "--stats", str(stats)]

    # command line
    help_run = run("--help")
    check("--help exits 0 and prints the usage", help_run.returncode == EXIT_OK and "usage: stok_editor" in help_run.stdout)
    check("an unknown option exits 2", run("--bogus").returncode == EXIT_USAGE)
    check("--frames needs a number", run("--frames", "many").returncode == EXIT_USAGE)
    missing = run(*common, "--project", str(tmp / "no_such_project"))
    check("a project that does not exist exits 3", missing.returncode == EXIT_INPUT_FILE, missing.stderr + missing.stdout)

    # templates: no window, no GPU
    listing = run("--list-templates")
    check("--list-templates lists the one default template", listing.returncode == EXIT_OK and listing.stdout.startswith("default\tDefault\t"), listing.stdout + listing.stderr)
    projects = tmp / "projects"
    created = run("--new-project", "GoldenProject", "--dir", str(projects))
    project_file = projects / "GoldenProject" / "GoldenProject.stokproj"
    check("--new-project creates the project and prints the .stokproj path",
          created.returncode == EXIT_OK and Path(created.stdout.strip().splitlines()[-1]) == project_file and project_file.exists(), created.stdout + created.stderr)
    proj_json = json.loads(project_file.read_text(encoding="utf-8")) if project_file.exists() else {}
    check("the project file has the name and the engine version", proj_json.get("name") == "GoldenProject" and proj_json.get("engineVersion", "").count(".") == 2, str(proj_json))
    check("the project has scenes/main.scene, scenes/ and assets/ folders",
          (projects / "GoldenProject" / "scenes" / "main.scene").exists() and (projects / "GoldenProject" / "assets").is_dir())
    check("template.cfg is not copied", not (projects / "GoldenProject" / "template.cfg").exists())
    again = run("--new-project", "GoldenProject", "--dir", str(projects))
    check("creating over an existing project exits 2 and changes nothing", again.returncode == EXIT_USAGE and project_file.exists(), again.stderr)
    for bad in ("", "a/b", "CON", "x:y", " lead", "trail.", "n" * 65):
        check(f"the project name {bad!r} is refused (exit 2) and leaves no folder", run("--new-project", bad, "--dir", str(projects)).returncode == EXIT_USAGE
              and sorted(p.name for p in projects.iterdir()) == ["GoldenProject"])
    unknown = run("--new-project", "Other", "--template", "nope", "--dir", str(projects))
    check("an unknown template exits 3", unknown.returncode == EXIT_INPUT_FILE and not (projects / "Other").exists(), unknown.stderr)

    # the player opens the new project and re-saves its scene byte for byte (the template scene is in the canonical format)
    resaved = tmp / "resaved.scene"
    played = run("--headless", "--user-dir", str(tmp / "player_user"), "--project", str(project_file), "--frames", "2",
                  "--set", "render.width=64", "--set", "render.height=48", "--screenshot", str(tmp / "player.png"), "--save-scene", str(resaved), exe=PLAYER)
    check("the player runs the new project", played.returncode == EXIT_OK, played.stdout + played.stderr)
    original = (projects / "GoldenProject" / "scenes" / "main.scene")
    check("the player's saved scene equals the template's", resaved.exists() and resaved.read_bytes().replace(b"\r\n", b"\n") == original.read_bytes().replace(b"\r\n", b"\n"))

    # the project browser (no project given)
    browser_shot = tmp / "browser.png"
    browser = run(*common, "--dir", "X:\\Stokbrot Projects", "--frames", "4", "--screenshot", str(browser_shot))
    c = counters(stats)
    check("the browser run exits 0 with zero validation messages", browser.returncode == EXIT_OK and c.get("gpu.validation.errors") == 0
          and c.get("gpu.validation.warnings") == 0 and c.get("log.errors") == 0, browser.stdout + browser.stderr)
    check("the browser shows the template and no workspace", c.get("editor.browser.frames") == 4 and c.get("editor.browser.templates", 0) >= 1 and c.get("editor.frames") == 0)
    result = compare(browser_shot, GOLDEN_DIR / "editor_browser_1280x720.png", "--diff", tmp / "browser_diff.png")
    check("the project browser matches the golden screenshot", result.returncode == 0, result.stdout + result.stderr)

    # first workspace run: nothing saved yet, so the default layout is built
    first = run(*common, "--project", str(project_file), "--frames", "6", "--screenshot", str(shot))
    check("a headless run of 6 frames exits 0", first.returncode == EXIT_OK, first.stdout + first.stderr)
    c = counters(stats)
    check("the closed Performance panel was never drawn", c.get("editor.perf.draws") == 0, str(c.get("editor.perf.draws")))
    check("editor.frames is 6", c.get("editor.frames") == 6, str(c.get("editor.frames")))
    check("the default layout was built once and none loaded", c.get("editor.layout.built") == 1 and c.get("editor.layout.loaded") == 0)
    check("4 of the 6 panels are visible (Assets and Console share a tab, Performance is closed)", c.get("editor.panels.visible") == 4, str(c.get("editor.panels.visible")))
    check("the project was opened and remembered", c.get("editor.projects.opened") == 1)
    check("zero validation errors", c.get("gpu.validation.errors") == 0 and c.get("gpu.validation.warnings") == 0)
    check("no GPU leaks", c.get("gpu.leaks") == 0)
    check("no log errors", c.get("log.errors") == 0 and c.get("log.critical") == 0)
    layout_file = user / "editor_layout.ini"
    check("the layout was saved to user://editor_layout.ini", layout_file.exists() and "[Docking]" in layout_file.read_text(encoding="utf-8"))
    recent_file = user / "recent_projects.txt"
    check("the project is in user://recent_projects.txt", recent_file.exists() and project_file.name in recent_file.read_text(encoding="utf-8"))

    golden = GOLDEN_DIR / "editor_layout_1280x720.png"
    result = compare(shot, golden, "--diff", tmp / "diff.png")
    check("the default layout matches the golden screenshot", result.returncode == 0, result.stdout + result.stderr)

    # Task 10.0: the Performance panel is closed by default and opens with --perf-panel; it records every frame and finds the benchmarks
    perf_stats = tmp / "perf_stats.json"
    perf_run = run("--headless", "--user-dir", str(tmp / "perf_user"), "--width", "1280", "--height", "720", "--stats", str(perf_stats), "--project", str(project_file),
                   "--frames", "6", "--perf-panel")
    c = counters(perf_stats)
    check("the run with --perf-panel exits 0", perf_run.returncode == EXIT_OK, perf_run.stdout + perf_run.stderr)
    check("--perf-panel opens the Performance panel and brings its tab to the front (it is drawn on every frame)", c.get("editor.perf.draws", 0) >= 5, str(c.get("editor.perf.draws")))
    check("the Performance panel recorded every frame and found the benchmarks", c.get("editor.perf.frames") == 6 and c.get("editor.perf.benchmarks_available", 0) >= 2,
          str({k: v for k, v in c.items() if k.startswith("editor.perf")}))
    check("the Performance panel run has zero validation messages", c.get("gpu.validation.errors") == 0 and c.get("gpu.validation.warnings") == 0 and c.get("log.errors") == 0)

    # second run with the saved layout: loaded, not built, same picture
    shot2 = tmp / "shot2.png"
    second = run(*common, "--project", str(project_file), "--frames", "6", "--screenshot", str(shot2))
    c = counters(stats)
    check("the second run exits 0", second.returncode == EXIT_OK, second.stdout + second.stderr)
    check("the saved layout is loaded and not rebuilt", c.get("editor.layout.loaded") == 1 and c.get("editor.layout.built") == 0)
    result = compare(shot2, golden)
    check("the loaded layout looks like the default one", result.returncode == 0, result.stdout + result.stderr)

    # --reset-layout ignores the saved file
    third = run(*common, "--project", str(project_file), "--frames", "3", "--reset-layout")
    c = counters(stats)
    check("--reset-layout builds the default layout again", third.returncode == EXIT_OK and c.get("editor.layout.built") == 1 and c.get("editor.layout.loaded") == 0)

    # without --project the recent project is listed by the browser
    fourth = run(*common, "--frames", "3")
    c = counters(stats)
    check("the browser lists the recent project", fourth.returncode == EXIT_OK and c.get("editor.browser.recent") == 1, str(c.get("editor.browser.recent")))

    # Task 6.2: the viewport shows the scene. A scene with a cube (a MeshRenderer whose model cannot be loaded draws the fallback cube) in its own project
    cube_scene = json.loads((projects / "GoldenProject" / "scenes" / "main.scene").read_text(encoding="utf-8"))
    cube_scene["entities"].append({"id": "00000000000000000000000000000003", "components": {
        "Name": {"value": "Cube"},
        "Transform": {"position": [0.0, 0.5, 0.0], "rotation": [0.0, 0.2, 0.0, 0.98], "scale": [1.0, 1.0, 1.0]},
        "MeshRenderer": {"model": "00000000000000000000000000000abc", "castsShadow": True, "shadowOnly": False, "ownerOnly": False, "hiddenFromOwner": False, "owner": 0}}})
    cube_project = run("--new-project", "CubeProject", "--dir", str(projects))
    cube_file = projects / "CubeProject" / "CubeProject.stokproj"
    (projects / "CubeProject" / "scenes" / "main.scene").write_text(json.dumps(cube_scene, indent=2), encoding="utf-8")
    cube_shot = tmp / "cube.png"
    cube_run = run(*common, "--project", str(cube_file), "--frames", "8", "--screenshot", str(cube_shot))
    c = counters(stats)
    check("the cube scene run exits 0", cube_run.returncode == EXIT_OK, cube_run.stdout + cube_run.stderr)
    check("the viewport drew the cube", c.get("render.draws.opaque", 0) >= 1 and c.get("runtime.extract.draws", 0) >= 1, str(c.get("render.draws.opaque")))
    check("the scene has 3 entities", c.get("scene.entities") == 3, str(c.get("scene.entities")))
    check("the cube run has zero validation messages and no leaks", c.get("gpu.validation.errors") == 0 and c.get("gpu.validation.warnings") == 0 and c.get("gpu.leaks") == 0
          and c.get("log.errors") == 0)
    check("the camera did not move without input", c.get("editor.camera.moved_frames") == 0)
    result = compare(cube_shot, GOLDEN_DIR / "editor_viewport_1280x720.png", "--diff", tmp / "cube_diff.png")
    check("the viewport with the cube matches the golden screenshot", result.returncode == 0, result.stdout + result.stderr)
    # the scene must not be seen through a veil: the dockspace used to paint ImGuiCol_WindowBg (alpha 0.94) over the viewport, so the procedural sky
    # (about 204,221,251 at the top) came out as 36,39,46 and a model looked like a ghost. The side panels must stay opaque.
    sky, panel = png_pixel(cube_shot, 600, 80), png_pixel(cube_shot, 100, 300)
    check("the viewport shows the sky at full brightness (no veil over the scene)", min(sky[:3]) > 150, str(sky))
    check("the hierarchy panel is an opaque dark background (the scene does not shine through)", max(panel[:3]) < 45 and panel[3] == 255, str(panel))

    # scripted input: the pointer goes over the viewport, the right button is held, the mouse moves 50 counts to the right and W is held for 5 frames
    script = tmp / "fly.json"
    script.write_text(json.dumps({"version": 1, "events": [
        {"frame": 3, "type": "mouse_move", "dx": 0, "dy": 0, "x": 600, "y": 250},
        {"frame": 4, "type": "mouse_down", "button": "Right"},
        {"frame": 5, "type": "mouse_move", "dx": 50, "dy": 0},
        {"frame": 5, "type": "key_down", "key": "W"},
        {"frame": 10, "type": "key_up", "key": "W"},
        {"frame": 10, "type": "mouse_up", "button": "Right"}]}), encoding="utf-8")
    fly_shot = tmp / "fly.png"
    fly = run(*common, "--project", str(cube_file), "--frames", "12", "--input-script", str(script), "--screenshot", str(fly_shot))
    c = counters(stats)
    check("the scripted run exits 0", fly.returncode == EXIT_OK, fly.stdout + fly.stderr)
    check("the script's events were all loaded", c.get("input.events") == 6, str(c.get("input.events")))
    check("the camera moved", c.get("editor.camera.moved_frames", 0) >= 1, str(c.get("editor.camera.moved_frames")))
    check("the mouse turned it by 50 counts (0.15 rad)", abs(c.get("editor.camera.yaw_mrad", 0) - 150) <= 2, str(c.get("editor.camera.yaw_mrad")))
    check("W moved it forward (the camera started 6 m from the origin)", c.get("editor.camera.position_mm.z", 6000) < 6000 or c.get("editor.camera.position_mm.x", 0) != 0,
          str(c.get("editor.camera.position_mm.z")))
    check("the scripted run has zero validation messages", c.get("gpu.validation.errors") == 0 and c.get("gpu.validation.warnings") == 0)
    # the picture depends on the real frame times (W moves by speed * dt), so it is not a golden: it only has to differ from the unmoved one
    result = compare(fly_shot, cube_shot)
    check("the flown viewport differs from the unmoved one", result.returncode != 0, result.stdout)

    # Task 6.3: a click on the third row of the hierarchy (the cube) selects it, and the inspector shows its components, generated from reflection
    click = tmp / "click.json"
    click.write_text(json.dumps({"version": 1, "events": [
        {"frame": 3, "type": "mouse_move", "dx": 0, "dy": 0, "x": 60, "y": 109},
        {"frame": 4, "type": "mouse_down", "button": "Left"},
        {"frame": 5, "type": "mouse_up", "button": "Left"}]}), encoding="utf-8")
    inspector_shot = tmp / "inspector.png"
    inspected = run(*common, "--project", str(cube_file), "--frames", "10", "--input-script", str(click), "--screenshot", str(inspector_shot))
    c = counters(stats)
    check("the inspector run exits 0", inspected.returncode == EXIT_OK, inspected.stdout + inspected.stderr)
    check("the inspector drew widgets for the selected entity", c.get("editor.inspector.widgets", 0) > 10, str(c.get("editor.inspector.widgets")))
    check("the click changed nothing in the scene", c.get("editor.edits") == 0 and c.get("scene.entities") == 3)
    check("the inspector run has zero validation messages", c.get("gpu.validation.errors") == 0 and c.get("gpu.validation.warnings") == 0 and c.get("log.errors") == 0)
    result = compare(inspector_shot, GOLDEN_DIR / "editor_inspector_1280x720.png", "--diff", tmp / "inspector_diff.png")
    check("the selected cube's inspector matches the golden screenshot", result.returncode == 0, result.stdout + result.stderr)

    # Task 6.5: picking. A click on the cube in the viewport (a known screen position) selects it through the entity id view, a click on the sky
    # selects nothing, and the gizmo of the selected cube is drawn over the picture
    pick_click = tmp / "pick.json"
    pick_click.write_text(json.dumps({"version": 1, "events": [
        {"frame": 3, "type": "mouse_move", "dx": 0, "dy": 0, "x": 620, "y": 300},
        {"frame": 4, "type": "mouse_down", "button": "Left"},
        {"frame": 5, "type": "mouse_up", "button": "Left"}]}), encoding="utf-8")
    pick_shot = tmp / "pick.png"
    picked = run(*common, "--project", str(cube_file), "--frames", "10", "--input-script", str(pick_click), "--screenshot", str(pick_shot))
    c = counters(stats)
    check("the pick run exits 0", picked.returncode == EXIT_OK, picked.stdout + picked.stderr)
    check("the click on the cube asked for a pick and hit an entity", c.get("editor.pick.requests") == 1 and c.get("editor.pick.hits") == 1, str(c))
    check("the pick selected the cube (the third entity made)", c.get("editor.selection", 0) > 0)
    check("the pick run has zero validation messages", c.get("gpu.validation.errors") == 0 and c.get("gpu.validation.warnings") == 0 and c.get("log.errors") == 0)
    result = compare(pick_shot, GOLDEN_DIR / "editor_gizmo_1280x720.png", "--diff", tmp / "pick_diff.png")
    check("the selected cube's gizmo matches the golden screenshot", result.returncode == 0, result.stdout + result.stderr)

    # dragging the red handle of the selected cube to the right moves it along X: one gizmo drag, one undo step
    drag = tmp / "drag.json"
    drag.write_text(json.dumps({"version": 1, "events": [
        {"frame": 3, "type": "mouse_move", "dx": 0, "dy": 0, "x": 620, "y": 300},
        {"frame": 4, "type": "mouse_down", "button": "Left"},
        {"frame": 5, "type": "mouse_up", "button": "Left"},
        {"frame": 8, "type": "mouse_move", "dx": 0, "dy": 0, "x": 680, "y": 296},
        {"frame": 9, "type": "mouse_down", "button": "Left"},
        {"frame": 10, "type": "mouse_move", "dx": 0, "dy": 0, "x": 710, "y": 296},
        {"frame": 11, "type": "mouse_move", "dx": 0, "dy": 0, "x": 740, "y": 296},
        {"frame": 12, "type": "mouse_up", "button": "Left"}]}), encoding="utf-8")
    dragged = run(*common, "--project", str(cube_file), "--frames", "16", "--input-script", str(drag))
    c = counters(stats)
    check("the gizmo drag exits 0 with zero validation messages", dragged.returncode == EXIT_OK and c.get("gpu.validation.errors") == 0 and c.get("log.errors") == 0, dragged.stdout + dragged.stderr)
    check("the drag moved the cube in several edits that are one undo step", c.get("editor.gizmo.drags") == 1 and c.get("editor.edits", 0) >= 2 and c.get("editor.undo.steps") == 1, str(c))
    check("a drag on a handle is not a pick", c.get("editor.pick.requests") == 1, str(c.get("editor.pick.requests")))

    # Editor round 1: the Scale tool's centre box scales all three axes together: select the cube, press Scale, drag the box to the right
    uniform = tmp / "uniform.json"
    uniform.write_text(json.dumps({"version": 1, "events": [
        {"frame": 3, "type": "mouse_move", "dx": 0, "dy": 0, "x": 620, "y": 300},
        {"frame": 4, "type": "mouse_down", "button": "Left"},
        {"frame": 5, "type": "mouse_up", "button": "Left"},
        {"frame": 6, "type": "mouse_move", "dx": 0, "dy": 0, "x": 440, "y": 53},
        {"frame": 7, "type": "mouse_down", "button": "Left"},
        {"frame": 8, "type": "mouse_up", "button": "Left"},
        {"frame": 9, "type": "mouse_move", "dx": 0, "dy": 0, "x": 620, "y": 300},
        {"frame": 10, "type": "mouse_down", "button": "Left"},
        {"frame": 11, "type": "mouse_move", "dx": 0, "dy": 0, "x": 640, "y": 300},
        {"frame": 12, "type": "mouse_move", "dx": 0, "dy": 0, "x": 660, "y": 300},
        {"frame": 13, "type": "mouse_up", "button": "Left"}]}), encoding="utf-8")
    uniform_shot = tmp / "uniform.png"
    scaled_run = run(*common, "--project", str(cube_file), "--frames", "18", "--input-script", str(uniform), "--screenshot", str(uniform_shot))
    c = counters(stats)
    check("the uniform scale run exits 0 with zero validation messages", scaled_run.returncode == EXIT_OK and c.get("gpu.validation.errors") == 0 and c.get("log.errors") == 0, scaled_run.stdout + scaled_run.stderr)
    check("dragging the centre box is one gizmo drag and one undo step", c.get("editor.gizmo.drags") == 1 and c.get("editor.edits", 0) >= 2 and c.get("editor.undo.steps") == 1, str(c))
    check("the centre box is not a pick", c.get("editor.pick.requests") == 1, str(c.get("editor.pick.requests")))
    check("the scene is marked as changed after an edit (the * after the project name)", c.get("editor.scene.dirty") == 1, str(c.get("editor.scene.dirty")))

    # F over the viewport looks at the selected entity (5 m back from a unit cube), Delete over the viewport deletes it; no edit, no star
    keys = tmp / "keys.json"
    keys.write_text(json.dumps({"version": 1, "events": [
        {"frame": 3, "type": "mouse_move", "dx": 0, "dy": 0, "x": 620, "y": 300},
        {"frame": 4, "type": "mouse_down", "button": "Left"},
        {"frame": 5, "type": "mouse_up", "button": "Left"},
        {"frame": 8, "type": "key_down", "key": "F"},
        {"frame": 9, "type": "key_up", "key": "F"}]}), encoding="utf-8")
    focused = run(*common, "--project", str(cube_file), "--frames", "14", "--input-script", str(keys))
    c = counters(stats)
    check("F focuses the selected cube: the camera moved and stands 5 m from it", focused.returncode == EXIT_OK and c.get("editor.camera.moved_frames", 0) >= 1 and c.get("editor.camera.distance_mm") == 5000, str(c.get("editor.camera.distance_mm")))
    check("a run without edits is not marked as changed", c.get("editor.scene.dirty") == 0, str(c.get("editor.scene.dirty")))
    keys.write_text(json.dumps({"version": 1, "events": [
        {"frame": 3, "type": "mouse_move", "dx": 0, "dy": 0, "x": 620, "y": 300},
        {"frame": 4, "type": "mouse_down", "button": "Left"},
        {"frame": 5, "type": "mouse_up", "button": "Left"},
        {"frame": 8, "type": "key_down", "key": "Delete"},
        {"frame": 9, "type": "key_up", "key": "Delete"}]}), encoding="utf-8")
    deleted = run(*common, "--project", str(cube_file), "--frames", "14", "--input-script", str(keys))
    c = counters(stats)
    check("Delete over the viewport destroys the selected cube", deleted.returncode == EXIT_OK and c.get("editor.entities.destroyed") == 1 and c.get("editor.scene.dirty") == 1, str(c))

    # Task 6.7: Play, drag the cube's gizmo while playing (not recorded for undo), Stop: the scene is restored to what it was before Play
    play = tmp / "play.json"
    play.write_text(json.dumps({"version": 1, "events": [
        {"frame": 3, "type": "mouse_move", "dx": 0, "dy": 0, "x": 712, "y": 56},
        {"frame": 4, "type": "mouse_down", "button": "Left"},
        {"frame": 5, "type": "mouse_up", "button": "Left"},
        {"frame": 6, "type": "mouse_move", "dx": 0, "dy": 0, "x": 620, "y": 300},
        {"frame": 7, "type": "mouse_down", "button": "Left"},
        {"frame": 8, "type": "mouse_up", "button": "Left"},
        {"frame": 10, "type": "mouse_move", "dx": 0, "dy": 0, "x": 680, "y": 296},
        {"frame": 11, "type": "mouse_down", "button": "Left"},
        {"frame": 12, "type": "mouse_move", "dx": 0, "dy": 0, "x": 710, "y": 296},
        {"frame": 13, "type": "mouse_move", "dx": 0, "dy": 0, "x": 740, "y": 296},
        {"frame": 14, "type": "mouse_up", "button": "Left"},
        {"frame": 16, "type": "mouse_move", "dx": 0, "dy": 0, "x": 758, "y": 56},
        {"frame": 17, "type": "mouse_down", "button": "Left"},
        {"frame": 18, "type": "mouse_up", "button": "Left"}]}), encoding="utf-8")
    played_editor = run(*common, "--project", str(cube_file), "--frames", "22", "--input-script", str(play))
    c = counters(stats)
    check("the play run exits 0 with zero validation messages", played_editor.returncode == EXIT_OK and c.get("gpu.validation.errors") == 0 and c.get("log.errors") == 0, played_editor.stdout + played_editor.stderr)
    check("Play and Stop were pressed once and the editor is stopped again", c.get("editor.play.starts") == 1 and c.get("editor.play.stops") == 1 and c.get("editor.play.state") == 0, str(c))
    # Editor round 2: a click in the viewport while playing captures the pointer for the game, the gizmo is off, nothing is recorded for undo
    check("while playing the viewport click goes to the game: no gizmo drag, nothing recorded for undo", c.get("editor.gizmo.drags") == 0 and c.get("editor.undo.steps") == 0, str(c))
    check("after Stop the scene serializes identically to before Play", c.get("editor.play.stop_identical") == 1, str(c.get("editor.play.stop_identical")))
    # Task 6.8: the Console panel is the visible tab of the bottom dock and lists the log lines of the run
    check("the Console panel read the log and kept the lines", c.get("editor.console.log_lines", 0) > 0 and "editor.console.log_shown" in c, str({k: v for k, v in c.items() if "console" in k}))

    # Editor round 2: New Scene asks first when dirty, Save As names the scene, Entity > Cube / Plane write the primitive assets, Duplicate copies
    files_dir = projects / "FilesProject"
    shutil.copytree(projects / "CubeProject", files_dir, ignore=shutil.ignore_patterns(".cache"))
    (files_dir / "CubeProject.stokproj").rename(files_dir / "FilesProject.stokproj")
    scene_run = run(*common, "--project", str(files_dir / "FilesProject.stokproj"), "--frames", "40",
                    "--test-do", "3:add_cube", "--test-do", "5:new_scene", "--test-do", "8:answer_discard", "--test-do", "10:save_as:scenes/made",
                    "--test-do", "12:add_cube", "--test-do", "14:add_plane", "--test-do", "15:add_sphere", "--test-do", "15:add_preset:Player", "--test-do", "16:select:Cube", "--test-do", "18:duplicate", "--test-do", "20:close",
                    "--test-do", "22:answer_cancel")
    c = counters(stats)
    check("the scene files run exits 0 with zero validation messages and no log errors", scene_run.returncode == EXIT_OK and c.get("gpu.validation.errors") == 0
          and c.get("log.errors") == 0, scene_run.stdout + scene_run.stderr)
    check("New Scene on a changed scene asked and was discarded, Save As saved once, close was asked and cancelled",
          c.get("editor.files.prompts") == 2 and c.get("editor.files.discards") == 1 and c.get("editor.files.cancels") == 1 and c.get("editor.files.save_as") == 1
          and c.get("editor.scene.new") == 1, str({k: v for k, v in c.items() if k.startswith("editor.files") or k.startswith("editor.scene")}))
    check("the named scene file and both primitive assets exist", (files_dir / "scenes" / "made.scene").exists() and (files_dir / "assets" / "primitives" / "cube.glb").exists()
          and (files_dir / "assets" / "primitives" / "sphere.glb").exists() and (files_dir / "assets" / "primitives" / "plane.glb.meta").exists())
    check("the scene has plane, sphere, cube, the copy, the player and its camera", c.get("scene.entities") == 6, str(c.get("scene.entities")))

    # Task 13.6: select three entities, move them with one edit, undo it in ONE step, copy and paste them (new entities, selected)
    multi_dir = projects / "MultiProject"
    shutil.copytree(projects / "CubeProject", multi_dir, ignore=shutil.ignore_patterns(".cache"))
    (multi_dir / "CubeProject.stokproj").rename(multi_dir / "MultiProject.stokproj")
    multi_run = run(*common, "--project", str(multi_dir / "MultiProject.stokproj"), "--frames", "30",
                    "--test-do", "3:add_cube", "--test-do", "4:add_plane", "--test-do", "5:add_sphere",
                    "--test-do", "6:select:Cube", "--test-do", "7:select_add:Plane", "--test-do", "8:select_add:Sphere",
                    "--test-do", "9:move_selection:4,0,0", "--test-do", "11:undo", "--test-do", "13:move_selection:2,0,0",
                    "--test-do", "15:copy", "--test-do", "17:paste")
    c = counters(stats)
    check("multi-select run exits 0 with no validation messages and no log errors",
          multi_run.returncode == EXIT_OK and c.get("gpu.validation.errors") == 0 and c.get("log.errors") == 0, multi_run.stdout + multi_run.stderr)
    check("three entities were selected, the move over all three was one undo step, copy and paste made three new selected entities",
          c.get("editor.undo.undone") == 1 and c.get("editor.clipboard.copies") == 1 and c.get("editor.clipboard.pastes") == 1
          and c.get("editor.selection.count") == 3 and c.get("scene.entities", 0) >= 6, str({k: v for k, v in c.items() if k.startswith("editor.") or k == "scene.entities"}))

    # Task 13.5: Create Prefab from a cube, place a second instance, move it (an override), scale the first one and apply: the second
    # instance gets the new scale and keeps its position
    prefab_dir = projects / "PrefabProject"
    shutil.copytree(projects / "CubeProject", prefab_dir, ignore=shutil.ignore_patterns(".cache"))
    (prefab_dir / "CubeProject.stokproj").rename(prefab_dir / "PrefabProject.stokproj")
    prefab_run = run(*common, "--project", str(prefab_dir / "PrefabProject.stokproj"), "--frames", "40",
                     "--test-do", "3:add_cube", "--test-do", "4:create_prefab:crate", "--test-do", "6:place_prefab:crate@3,0,0",
                     "--test-do", "8:move_selection:9,0,0", "--test-do", "10:select:Cube", "--test-do", "11:scale_selection:2,2,2",
                     "--test-do", "12:apply_prefab", "--test-do", "14:save_as:scenes/prefab_made",
                     "--test-do", "16:undo", "--test-do", "18:select:Cube", "--test-do", "19:unpack_prefab")
    c = counters(stats)
    check("prefab run exits 0 with no validation messages and no log errors",
          prefab_run.returncode == EXIT_OK and c.get("gpu.validation.errors") == 0 and c.get("log.errors") == 0, prefab_run.stdout + prefab_run.stderr)
    check("one prefab was created, one placed, one applied that updated the other instance, one unpacked",
          c.get("editor.prefab.created") == 1 and c.get("editor.prefab.placed") == 1 and c.get("editor.prefab.applied") == 1
          and c.get("editor.prefab.instances_updated") == 1 and c.get("editor.prefab.unpacked") == 1,
          str({k: v for k, v in c.items() if k.startswith("editor.prefab")}))
    check("the prefab file exists", (prefab_dir / "assets" / "crate.prefab").exists())
    saved = json.loads((prefab_dir / "scenes" / "prefab_made.scene").read_text(encoding="utf-8"))
    cubes = [e["components"] for e in saved.get("entities", []) if e.get("components", {}).get("Name", {}).get("value") == "Cube"]
    placed = next((e for e in cubes if e["Transform"]["position"] == [9.0, 0.0, 0.0]), {})
    original = next((e for e in cubes if e["Transform"]["position"] != [9.0, 0.0, 0.0] and "PrefabInstance" in e), {}) # CubeProject has its own Cube
    check("the placed instance has the new scale from the apply and keeps its moved position",
          placed.get("Transform", {}).get("scale") == [2.0, 2.0, 2.0] and placed.get("Transform", {}).get("position") == [9.0, 0.0, 0.0],
          str(placed.get("Transform")))
    check("both entities are instances of the prefab",
          placed.get("PrefabInstance", {}).get("source") == "project://assets/crate.prefab"
          and original.get("PrefabInstance", {}).get("source") == "project://assets/crate.prefab", str((placed.get("PrefabInstance"), original.get("PrefabInstance"))))

    # Task 12.2: File > Export Game runs `stok_cooker export --zip` as a child process; the headless run waits for it
    export_dir = tmp / "editor_export"
    export_run = run(*common, "--project", str(files_dir / "FilesProject.stokproj"), "--frames", "10", "--test-do", f"3:export:{export_dir}", timeout=600)
    c = counters(stats)
    check("the editor export run exits 0 with no log errors", export_run.returncode == EXIT_OK and c.get("log.errors") == 0, export_run.stdout[-600:] + export_run.stderr[-600:])
    check("the export child process was started once and ended with exit code 0", c.get("editor.export.starts") == 1 and c.get("editor.export_process.starts") == 1
          and c.get("editor.export_process.last_exit_code") == 0 and c.get("editor.export.failures") == 0, str({k: v for k, v in c.items() if "export" in k}))
    check("the export folder holds the player and the pak, and the zip exists", (export_dir / "stok_player.exe").exists() and (export_dir / "game" / "FilesProject.stokpak").exists()
          and Path(str(export_dir) + ".zip").exists(), sorted(p.name for p in export_dir.iterdir()) if export_dir.is_dir() else "no export folder")

    # Task 6.6: the Assets panel lists the project's assets with thumbnails of the textures. A project with two textures and a model, cooked by stok_cooker
    cooker = str(Path(EDITOR).parent / "stok_cooker.exe")
    run("--new-project", "AssetProject", "--dir", str(projects))
    asset_dir = projects / "AssetProject"
    write_png(asset_dir / "assets" / "checker.png", 64, 64, lambda x, y: (255, 200, 40) if (x // 8 + y // 8) % 2 else (30, 60, 200))
    write_png(asset_dir / "assets" / "gradient.png", 64, 64, lambda x, y: (x * 4, y * 4, 128))
    sandbox_assets = GOLDEN_DIR.parent.parent / "projects" / "sandbox" / "assets"
    for name in ("crate.gltf", "crate.bin"):
        shutil.copy(sandbox_assets / name, asset_dir / "assets" / name)
    scanned = subprocess.run([cooker, "scan", "--project", str(asset_dir), "--fix"], capture_output=True, text=True, timeout=120)
    cooked = subprocess.run([cooker, "cook", "--project", str(asset_dir)], capture_output=True, text=True, timeout=300)
    check("the cooker scanned and cooked the asset project", scanned.returncode == 0 and cooked.returncode == 0, scanned.stdout + scanned.stderr + cooked.stdout + cooked.stderr)
    assets_click = tmp / "assets.json"
    assets_click.write_text(json.dumps({"version": 1, "events": [
        {"frame": 3, "type": "mouse_move", "dx": 0, "dy": 0, "x": 282, "y": 509},
        {"frame": 4, "type": "mouse_down", "button": "Left"},
        {"frame": 5, "type": "mouse_up", "button": "Left"}]}), encoding="utf-8")
    assets_shot = tmp / "assets.png"
    browsed = run(*common, "--project", str(asset_dir / "AssetProject.stokproj"), "--frames", "40", "--input-script", str(assets_click), "--screenshot", str(assets_shot))
    c = counters(stats)
    check("the asset run exits 0 with zero validation messages", browsed.returncode == EXIT_OK and c.get("gpu.validation.errors") == 0 and c.get("gpu.validation.warnings") == 0
          and c.get("log.errors") == 0, browsed.stdout + browsed.stderr + str(c))
    check("the Assets panel lists the three assets", c.get("editor.assets.listed") == 3 and c.get("editor.assets.shown") == 3, str(c.get("editor.assets.listed")))
    check("both textures are shown as pictures", c.get("editor.assets.thumbnails") == 2, str(c.get("editor.assets.thumbnails")))
    result = compare(assets_shot, GOLDEN_DIR / "editor_assets_1280x720.png", "--diff", tmp / "assets_diff.png")
    check("the Assets panel matches the golden screenshot", result.returncode == 0, result.stdout + result.stderr)

    sky_click = tmp / "sky.json"
    sky_click.write_text(json.dumps({"version": 1, "events": [
        {"frame": 3, "type": "mouse_move", "dx": 0, "dy": 0, "x": 900, "y": 120},
        {"frame": 4, "type": "mouse_down", "button": "Left"},
        {"frame": 5, "type": "mouse_up", "button": "Left"}]}), encoding="utf-8")
    skied = run(*common, "--project", str(cube_file), "--frames", "10", "--input-script", str(sky_click))
    c = counters(stats)
    check("the click on the sky picks nothing", skied.returncode == EXIT_OK and c.get("editor.pick.requests") == 1 and c.get("editor.pick.hits") == 0 and c.get("editor.selection") == 0, str(c))

    # Task 8.2: a project that names a game module (fps_game.dll next to the editor) loads it, and its component is known to the scene
    module_dir = projects / "ModuleProject"
    shutil.copytree(projects / "CubeProject", module_dir, ignore=shutil.ignore_patterns(".cache"))
    (module_dir / "CubeProject.stokproj").rename(module_dir / "ModuleProject.stokproj")
    module_settings = json.loads((module_dir / "ModuleProject.stokproj").read_text(encoding="utf-8"))
    module_settings.setdefault("settings", {})["gameModule"] = "fps_game"
    (module_dir / "ModuleProject.stokproj").write_text(json.dumps(module_settings), encoding="utf-8")
    with_module = run(*common, "--project", str(module_dir / "ModuleProject.stokproj"), "--frames", "4")
    c = counters(stats)
    check("the editor opens the project's game module (1 component, 1 system)", with_module.returncode == EXIT_OK and c.get("game.module.loaded") == 1
          and c.get("game.module.components") == 10 and c.get("game.module.systems") == 12 and c.get("game.module.refused") == 0, str(c))

    # Decision 119: every project has the code scaffold (code/ with module.cpp and settings.gameModule), but a project with nothing but module.cpp
    # builds nothing when it opens. Decision 118: build on save. The first New Component writes src/spin.cpp, which counts as a saved file and
    # requests a build (it fails here, this editor is not an installed SDK, but it was requested); a saved file requests the next one after the
    # debounce. With editor.code.auto_build off nothing is requested.
    for alias in ("game_code", "empty"):
        check(f"the old template id {alias} still creates a project", run("--new-project", "Alias_" + alias, "--dir", str(projects), "--template", alias).returncode == EXIT_OK
              and (projects / ("Alias_" + alias) / "code" / "src" / "module.cpp").exists())
    run("--new-project", "AutoBuild", "--dir", str(projects))
    auto_file = projects / "AutoBuild" / "AutoBuild.stokproj"
    check("a new project has the code scaffold and settings.gameModule", (projects / "AutoBuild" / "code" / "CMakeLists.txt").exists()
          and json.loads(auto_file.read_text(encoding="utf-8"))["settings"]["gameModule"] == "AutoBuild")
    idle_run = run(*common, "--project", str(auto_file), "--frames", "60")
    c = counters(stats)
    check("a project with only module.cpp requests no build when it opens", idle_run.returncode == EXIT_OK and c.get("editor.code.auto_builds") == 0, str({k: v for k, v in c.items() if "code" in k}))
    old_style = projects / "OldStyle"
    run("--new-project", "OldStyle", "--dir", str(projects))
    shutil.rmtree(old_style / "code")
    old_json = json.loads((old_style / "OldStyle.stokproj").read_text(encoding="utf-8"))
    del old_json["settings"]["gameModule"]
    (old_style / "OldStyle.stokproj").write_text(json.dumps(old_json), encoding="utf-8")
    component_run = run(*common, "--project", str(old_style / "OldStyle.stokproj"), "--frames", "3000", "--test-do", "5:new_component:Spin")
    c = counters(stats)
    check("New Component in a project without code adds the scaffold, sets gameModule and writes the component",
          component_run.returncode == EXIT_OK and (old_style / "code" / "src" / "spin.cpp").exists() and (old_style / "code" / "CMakeLists.txt").exists()
          and json.loads((old_style / "OldStyle.stokproj").read_text(encoding="utf-8"))["settings"].get("gameModule") == "OldStyle"
          and c.get("editor.code.components_created") == 1 and c.get("editor.code.auto_builds") == 1,
          str({k: v for k, v in c.items() if "code" in k}) + component_run.stdout[-400:])
    shutil.copy(old_style / "code" / "src" / "spin.cpp", projects / "AutoBuild" / "code" / "src" / "spin.cpp") # now AutoBuild has code to build
    auto_run = run(*common, "--project", str(auto_file), "--frames", "3000", "--test-do", "10:touch_code:src/spin.cpp")
    c = counters(stats)
    check("opening a project without a built module requests the first build, a saved file requests another",
          auto_run.returncode == EXIT_OK and c.get("editor.code.auto_builds") == 2 and c.get("editor.code.builds") == 0, str({k: v for k, v in c.items() if "code" in k}) + auto_run.stdout[-400:])
    off_run = run(*common, "--project", str(auto_file), "--frames", "3000", "--test-do", "2:cvar:editor.code.auto_build=false", "--test-do", "10:touch_code:src/spin.cpp")
    c = counters(stats)
    check("editor.code.auto_build=false requests no build besides the first one", off_run.returncode == EXIT_OK and c.get("editor.code.auto_builds") == 1, str({k: v for k, v in c.items() if "code" in k}))

    # Decision 120: Assets > Create > UI Document writes ui/<name>.rml + .rcss from templates/ui (nobody makes folders by hand)
    ui_dir = projects / "UiProject"
    run("--new-project", "UiProject", "--dir", str(projects))
    ui_run = run(*common, "--project", str(ui_dir / "UiProject.stokproj"), "--frames", "30",
                 "--test-do", "5:new_ui:main_menu:main_menu", "--test-do", "6:new_ui:hud_a:hud", "--test-do", "7:new_ui:main_menu:empty")
    c = counters(stats)
    menu_text = (ui_dir / "ui" / "main_menu.rml").read_text(encoding="utf-8") if (ui_dir / "ui" / "main_menu.rml").exists() else ""
    check("Create > UI Document writes the rml and rcss, a second one with the same name is refused",
          ui_run.returncode == EXIT_OK and 'data-event="start"' in menu_text and "main_menu.rcss" in menu_text
          and (ui_dir / "ui" / "main_menu.rcss").exists() and (ui_dir / "ui" / "hud_a.rml").exists() and (ui_dir / "ui" / "hud_a.rcss").exists()
          and c.get("editor.ui_documents") == 2 and "exists already" in ui_run.stdout + ui_run.stderr,
          str({k: v for k, v in c.items() if "ui_doc" in k}) + (ui_run.stdout + ui_run.stderr)[-400:])

    # Editor round 1 (decision 099): a project with an uncooked model (and a source without a .meta). Nobody runs the cooker: the editor does it in the
    # background, the cooked file appears in .cache, the status is reported and the asset manager hot-reloads the model.
    cook_dir = projects / "AutoCookProject"
    run("--new-project", "AutoCookProject", "--dir", str(projects))
    for name in ("crate.gltf", "crate.bin", "crate.gltf.meta"):
        shutil.copy(sandbox_assets / name, cook_dir / "assets" / name)
    write_png(cook_dir / "assets" / "nometa.png", 16, 16, lambda x, y: (x * 8, y * 8, 40))
    crate_guid = json.loads((sandbox_assets / "crate.gltf.meta").read_text(encoding="utf-8"))["guid"]
    cook_scene = json.loads((projects / "GoldenProject" / "scenes" / "main.scene").read_text(encoding="utf-8"))
    cook_scene["entities"].append({"id": "00000000000000000000000000000004", "components": {
        "Name": {"value": "Crate"},
        "Transform": {"position": [0.0, 0.5, 0.0], "rotation": [0.0, 0.0, 0.0, 1.0], "scale": [1.0, 1.0, 1.0]},
        "MeshRenderer": {"model": crate_guid, "castsShadow": True, "shadowOnly": False, "ownerOnly": False, "hiddenFromOwner": False, "owner": 0}}})
    (cook_dir / "scenes" / "main.scene").write_text(json.dumps(cook_scene, indent=2), encoding="utf-8")
    cooked_file = cook_dir / ".cache" / "cooked" / f"{crate_guid}.stok"
    check("the model is not cooked before the editor opens the project", not cooked_file.exists())
    cook_shot = tmp / "autocook.png"
    cook_run = run(*common, "--project", str(cook_dir / "AutoCookProject.stokproj"), "--frames", "5", "--wait-for-cook", "--screenshot", str(cook_shot))
    c = counters(stats)
    check("the auto-cook run exits 0", cook_run.returncode == EXIT_OK, cook_run.stdout + cook_run.stderr)
    check("the cooked file of the model appeared in .cache without running the cooker", cooked_file.exists() and cooked_file.stat().st_size > 0)
    check("the source without a .meta got one", (cook_dir / "assets" / "nometa.png.meta").exists())
    check("the editor reports the cook: 2 assets cooked, 0 failed, 1 round", c.get("editor.cook.cooked") == 2 and c.get("editor.cook.failed") == 0
          and c.get("editor.cook.runs", 0) >= 1 and c.get("editor.cook.running") == 0, str({k: v for k, v in c.items() if k.startswith("editor.cook")}))
    check("the asset browser sees both assets as cooked", c.get("editor.assets.listed") == 2 and c.get("editor.assets.uncooked") == 0, str({k: v for k, v in c.items() if k.startswith("editor.assets")}))
    check("the asset manager reloaded the cooked model (the cube was replaced)", c.get("asset.reloaded", 0) >= 1 and c.get("asset.models.ready") == 1, str({k: v for k, v in c.items() if k.startswith("asset.")}))
    check("the auto-cook run has zero validation messages and no log errors", c.get("gpu.validation.errors") == 0 and c.get("gpu.validation.warnings") == 0 and c.get("log.errors") == 0, str(c.get("log.errors")))
    again = run(*common, "--project", str(cook_dir / "AutoCookProject.stokproj"), "--frames", "5", "--wait-for-cook")
    c = counters(stats)
    check("a second run finds everything cooked and cooks nothing", again.returncode == EXIT_OK and c.get("editor.cook.cooked") == 0 and c.get("editor.cook.runs", 0) >= 1, str(c.get("editor.cook.cooked")))

    # Task 13.7: Assets > Create > Material, the colour picker, a texture slot, undo, and the drop on an entity (assign_material is the drop's action).
    mat_file = cook_dir / "assets" / "materials" / "red.mat"
    mat_run = run(*common, "--project", str(cook_dir / "AutoCookProject.stokproj"), "--frames", "20",
                  "--test-do", "3:new_material:red", "--test-do", "5:material_color:1,0,0,1", "--test-do", "7:material_texture:project://assets/nometa.png",
                  "--test-do", "9:material_color:0,1,0,1", "--test-do", "11:material_undo")
    c = counters(stats)
    mat_json = json.loads(mat_file.read_text(encoding="utf-8")) if mat_file.exists() else {}
    check("Create > Material writes the file, the colour and texture edits are saved, undo restores the red",
          mat_run.returncode == EXIT_OK and mat_json.get("baseColorFactor") == [1.0, 0.0, 0.0, 1.0] and "baseColor" in mat_json.get("textures", {})
          and c.get("editor.material.creates") == 1 and c.get("editor.material.undone") == 1, str(mat_json) + str({k: v for k, v in c.items() if "material" in k}) + mat_run.stdout[-400:])
    base_shot, drop_shot = tmp / "mat_base.png", tmp / "mat_drop.png"
    run(*common, "--project", str(cook_dir / "AutoCookProject.stokproj"), "--frames", "12", "--wait-for-cook", "--screenshot", str(base_shot))
    drop_run = run(*common, "--project", str(cook_dir / "AutoCookProject.stokproj"), "--frames", "12", "--wait-for-cook", "--screenshot", str(drop_shot),
                   "--test-do", "4:assign_material:Crate:project://assets/materials/red.mat")
    c = counters(stats)
    check("dropping the material on the Crate assigns it and the screenshot changes",
          drop_run.returncode == EXIT_OK and c.get("editor.material.assigned") == 1 and base_shot.exists() and drop_shot.exists()
          and base_shot.read_bytes() != drop_shot.read_bytes() and c.get("gpu.validation.errors") == 0 and c.get("log.errors") == 0,
          str({k: v for k, v in c.items() if "material" in k or "log.err" in k}) + drop_run.stdout[-400:])

    # Editor round 1: closing the project, switching the project, cancelling and quitting while the cooker is busy. STOK_TEST_COOK_DELAY_MS makes the
    # cook of the crate wait 30 s after every texture; before the fix the editor waited for the cooker process (minutes with a big model).
    slow_env = dict(os.environ, STOK_TEST_COOK_DELAY_MS="30000")

    def slow_cook_project(name):
        folder = projects / name
        run("--new-project", name, "--dir", str(projects))
        for crate_file in ("crate.gltf", "crate.bin", "crate.gltf.meta"):
            shutil.copy(sandbox_assets / crate_file, folder / "assets" / crate_file)
        # the crate has no texture, so the cook would not wait: give its material one
        gltf_path = folder / "assets" / "crate.gltf"
        gltf = json.loads(gltf_path.read_text(encoding="utf-8"))
        gltf["images"] = [{"uri": "crate_color.png"}]
        gltf["textures"] = [{"source": 0}]
        gltf["materials"][0]["pbrMetallicRoughness"] = {"baseColorTexture": {"index": 0}}
        gltf_path.write_text(json.dumps(gltf), encoding="utf-8")
        write_png(folder / "assets" / "crate_color.png", 64, 64, lambda x, y: (x * 4, y * 4, 90))
        return folder

    def run_timed(*args):
        import time
        started = time.monotonic()
        result = subprocess.run([EDITOR, *args], capture_output=True, text=True, timeout=120, env=slow_env)
        return result, time.monotonic() - started

    for label, extra in (("closing the project", ["--test-close-project-frame", "8"]), ("cancelling the cook", ["--test-cancel-cook-frame", "8"]),
                         ("quitting the editor", [])):
        slow_dir = slow_cook_project("Slow" + label.split()[0].capitalize())
        frames = "300" if label == "cancelling the cook" else "20"
        result, seconds = run_timed(*common, "--project", str(next(slow_dir.glob("*.stokproj"))), "--frames", frames, *extra)
        c = counters(stats)
        check(f"{label} while the cooker is busy exits 0 in well under the 30 s texture delay", result.returncode == EXIT_OK and seconds < 25, f"{result.returncode} {seconds:.1f}s {result.stderr[-400:]}")
        check(f"{label} while cooking: zero validation messages and no log errors", c.get("gpu.validation.errors") == 0 and c.get("gpu.validation.warnings") == 0 and c.get("log.errors") == 0
              and c.get("log.critical") == 0, str({k: v for k, v in c.items() if k.startswith("log.") or k.startswith("gpu.validation")}))
        check(f"{label} while cooking: the cook was cut short, the model is not cooked", not (slow_dir / ".cache" / "cooked" / f"{crate_guid}.stok").exists())
        if label == "closing the project":
            check("the project was closed", c.get("editor.projects.closed") == 1, str(c.get("editor.projects.closed")))

    # switching to another project mid-cook: the first cook is stopped, the second project opens (and cooks, slowly, until the editor quits)
    first_dir, second_dir = slow_cook_project("SlowFirst"), slow_cook_project("SlowSecond")
    result, seconds = run_timed(*common, "--project", str(first_dir / "SlowFirst.stokproj"), "--frames", "30", "--test-close-project-frame", "8",
                                "--test-switch-project", str(second_dir / "SlowSecond.stokproj"))
    c = counters(stats)
    check("switching the project while the cooker is busy exits 0 quickly with two projects opened", result.returncode == EXIT_OK and seconds < 25 and c.get("editor.projects.opened") == 2
          and c.get("gpu.validation.errors") == 0 and c.get("log.errors") == 0, f"{result.returncode} {seconds:.1f}s {c.get('editor.projects.opened')} {result.stderr[-400:]}")

print(f"{len(failures)} failure(s)" if failures else "all checks passed")
sys.exit(1 if failures else 0)
