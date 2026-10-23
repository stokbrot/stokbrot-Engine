#!/usr/bin/env python3
"""Scenario test of save games (Task 9.7): the real player with the fps_game module, deterministic with --fixed-dt.

Run 1: a mover named "player" (Health 73, tag Saved) walks at 2 m/s from x = -6. At x = -2 the alarm trigger fires and opens the door (Saved,
too); at x = 1 the checkpoint trigger (radius 1 around x = 2) emits "checkpoint" and the module saves the game. The run goes on for a while.
Run 2 is a new process with game.load_slot=checkpoint in the same user dir and one frame: the entities are what the save held (position, health,
door open and partly risen, triggers already fired). More runs: a version 0 file migrates, a corrupt file and a file from a newer version are
refused, the player keeps running and starts fresh.

Usage: save_scenario.py <stok_player.exe> <fps_game module (.dll)> <fps_game project folder>
"""
import json
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

PLAYER, MODULE, GAME_PROJECT = (Path(a) for a in sys.argv[1:4])
failures = []
TICK = 1.0 / 60.0


def check(name, ok, detail=""):
    print(("PASS " if ok else "FAIL ") + name + ("" if ok else "\n     " + str(detail)))
    if not ok:
        failures.append(name)


def entity(n, name, position, **components):
    comps = {"Name": {"value": name}, "Transform": {"position": position, "rotation": [0, 0, 0, 1], "scale": [1, 1, 1]}}
    comps.update(components)
    return {"id": f"{n:032x}", "components": comps}


SCENE = {"format": "stok.scene", "version": 1, "entities": [
    entity(1, "player", [-6, 1, 0], **{"fps_game.Mover": {"velocity": [2, 0, 0]}, "fps_game.Health": {"current": 73.0, "max": 100.0}, "Saved": {}}),
    entity(2, "alarm_trigger", [0, 1, 0], **{"fps_game.Trigger": {"watch": "player", "radius": 2.0, "event": "alarm.start"}, "Saved": {}}),
    entity(3, "alarm_panel", [0, 2, 0]),
    entity(4, "door", [0, 0, 3], **{"fps_game.Door": {"closedY": 0.0, "openHeight": 3.0, "speed": 2.0}, "Saved": {}}),
    entity(5, "checkpoint_trigger", [2, 1, 0], **{"fps_game.Trigger": {"watch": "player", "radius": 1.0, "event": "checkpoint"}, "Saved": {}}),
    entity(6, "rock", [5, 0, 5]),
]}


def by_name(entities, name):
    for e in entities:
        if e["components"].get("Name", {}).get("value") == name:
            return e["components"]
    return {}


def scene_entities(path):
    return json.loads(Path(path).read_text())["entities"]


def run(tmp, tag, user, frames, extra=()):
    project = tmp / f"project_{tag}"
    shutil.copytree(GAME_PROJECT, project, ignore=shutil.ignore_patterns("code", ".cache"))
    (project / "scenes").mkdir(exist_ok=True)
    (project / "scenes" / "level.scene").write_text(json.dumps(SCENE))
    saved, stats = tmp / f"{tag}.scene", tmp / f"{tag}.json"
    r = subprocess.run([str(tmp / "bin" / PLAYER.name), "--headless", "--project", str(project), "--user-dir", str(user),
                        "--scene", str(project / "scenes" / "level.scene"), "--frames", str(frames), "--fixed-dt", repr(TICK),
                        "--save-scene", str(saved), "--stats", str(stats), *extra], capture_output=True, text=True, timeout=120)
    return r, saved, json.loads(stats.read_text()) if stats.exists() else {}


def near(a, b, eps=1e-4):
    return all(abs(x - y) < eps for x, y in zip(a, b))


with tempfile.TemporaryDirectory(prefix="stok_save_") as tmp:
    tmp = Path(tmp)
    (tmp / "bin").mkdir()
    for f in PLAYER.parent.glob("*.dll"):
        if f.name != MODULE.name:
            shutil.copy2(f, tmp / "bin" / f.name)
    shutil.copy2(PLAYER, tmp / "bin" / PLAYER.name)
    shutil.copy2(MODULE, tmp / "bin" / MODULE.name)
    user = tmp / "user"
    slot = user / "saves" / "checkpoint.save"

    # 1. play to the checkpoint; the run goes on 1.5 s after it
    r, final1, stats = run(tmp, "play", user, 300)
    out = r.stdout + r.stderr
    c = stats.get("counters", {})
    check("run 1: the player exits 0 and the checkpoint saved once", r.returncode == 0 and c.get("save.saves") == 1 and slot.exists(), out[-600:])
    save = json.loads(slot.read_text()) if slot.exists() else {}
    check("the save has the versioned header", save.get("format") == "stok.save" and save.get("version") == 1 and save.get("slot") == "checkpoint"
          and save.get("time", 0) > 0 and "level" in save, {k: v for k, v in save.items() if k != "scene"})
    check("the save holds the progress counter", save.get("progress", {}).get("checkpoints") == "1", save.get("progress"))
    saved_entities = save.get("scene", {}).get("entities", [])
    names = sorted(e["components"].get("Name", {}).get("value") for e in saved_entities)
    check("only the entities with the Saved tag are in the file", names == ["alarm_trigger", "checkpoint_trigger", "door", "player"], names)
    p_save = by_name(saved_entities, "player")
    d_save = by_name(saved_entities, "door")
    px = p_save.get("Transform", {}).get("position", [0, 0, 0])[0]
    check("saved at the checkpoint: the player stands near x = 1", 0.9 < px < 1.1, px)
    check("saved: health 73", p_save.get("fps_game.Health", {}).get("current") == 73.0, p_save)
    check("saved: the door is open and on its way up", d_save.get("fps_game.Door", {}).get("open") is True
          and 0.2 < d_save["fps_game.Door"]["progress"] < 2.9, d_save)
    check("saved: both triggers had fired", by_name(saved_entities, "alarm_trigger").get("fps_game.Trigger", {}).get("fired") is True
          and by_name(saved_entities, "checkpoint_trigger").get("fps_game.Trigger", {}).get("fired") is True)
    px_end = by_name(scene_entities(final1), "player").get("Transform", {}).get("position", [0, 0, 0])[0]
    check("run 1 went on after the save (so the save is not just the final state)", px_end > px + 1.0, (px, px_end))

    # 2. a new process loads the checkpoint (one frame, so nothing moves after the load)
    r, final2, stats = run(tmp, "load", user, 1, ["--set", "game.load_slot=checkpoint"])
    c = stats.get("counters", {})
    check("run 2: loads without trouble", r.returncode == 0 and c.get("save.loads") == 1 and c.get("save.refused") == 0, (r.stdout + r.stderr)[-600:])
    check("run 2: the game module saw 'game.loaded'", c.get("game.events_emitted", 0) >= 1, c)
    e2 = scene_entities(final2)
    p2, d2 = by_name(e2, "player"), by_name(e2, "door")
    check("run 2: the player is where the save had it", near(p2.get("Transform", {}).get("position", [9, 9, 9]), p_save["Transform"]["position"]), p2)
    check("run 2: health is 73", p2.get("fps_game.Health", {}).get("current") == 73.0, p2)
    check("run 2: the door is open, at the saved height", d2.get("fps_game.Door", {}).get("open") is True
          and abs(d2["fps_game.Door"]["progress"] - d_save["fps_game.Door"]["progress"]) < 1e-4, d2)
    check("run 2: the triggers stay fired", by_name(e2, "checkpoint_trigger").get("fps_game.Trigger", {}).get("fired") is True)
    check("run 2: the unsaved entity is as the scene file made it", near(by_name(e2, "rock").get("Transform", {}).get("position", [0, 0, 0]), [5, 0, 5]))
    check("run 2: the saved entities were replaced, not duplicated", sorted(e["components"].get("Name", {}).get("value") for e in e2 if "Saved" in e["components"])
          == ["alarm_trigger", "checkpoint_trigger", "door", "player"], [e["components"].get("Name") for e in e2])

    # 3. a version 0 file (entities at the top level, progress under "state") migrates
    v0 = {"format": "stok.save", "version": 0, "level": "old", "state": {"checkpoints": "7"}, "entities": saved_entities}
    user0 = tmp / "user_v0"
    (user0 / "saves").mkdir(parents=True)
    (user0 / "saves" / "checkpoint.save").write_text(json.dumps(v0))
    r, final3, stats = run(tmp, "v0", user0, 1, ["--set", "game.load_slot=checkpoint"])
    c = stats.get("counters", {})
    p3 = by_name(scene_entities(final3), "player")
    check("version 0: migrated and loaded", r.returncode == 0 and c.get("save.migrations") == 1 and c.get("save.loads") == 1
          and near(p3.get("Transform", {}).get("position", [9, 9, 9]), p_save["Transform"]["position"]), ((r.stdout + r.stderr)[-500:], c))

    # 4. refused files: the player keeps running and the world is the fresh scene
    bad = {"corrupt": "this is {not json at all", "newer": json.dumps({"format": "stok.save", "version": 99, "scene": {}}),
           "truncated": slot.read_text()[:200], "foreign": json.dumps({"format": "other", "version": 1})}
    for tag, text in bad.items():
        u = tmp / f"user_{tag}"
        (u / "saves").mkdir(parents=True)
        (u / "saves" / "checkpoint.save").write_text(text)
        r, final, stats = run(tmp, tag, u, 30, ["--set", "game.load_slot=checkpoint"])
        c = stats.get("counters", {})
        px_fresh = by_name(scene_entities(final), "player").get("Transform", {}).get("position", [0, 0, 0])[0] if final.exists() else None
        check(f"{tag} file: refused, exit 0, the game runs on from the fresh scene",
              r.returncode == 0 and c.get("save.refused") == 1 and c.get("save.loads") == 0 and px_fresh is not None and -6.0 < px_fresh < -5.0,
              ((r.stdout + r.stderr)[-500:], c, px_fresh))
        check(f"{tag} file: the refusal names the file", "checkpoint.save" in (r.stdout + r.stderr), (r.stdout + r.stderr)[-500:])

if failures:
    print(f"{len(failures)} check(s) failed")
    sys.exit(1)
print("all save scenario checks passed")
