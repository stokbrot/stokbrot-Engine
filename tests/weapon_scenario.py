#!/usr/bin/env python3
"""Scenario test of the weapon (Task 9.8): the real player with the fps_game module, deterministic with --fixed-dt, headless, no GPU.

A player with a Weapon looks down -z from eye height 1.6. A dummy (Health 100, surface "metal") stands 10 m ahead, a stone wall 20 m ahead.
Scripted mouse clicks fire and R reloads; the numbers of the gun come from a weapon.json written per run. State is read from the saved scene
(Weapon, Health, camera rotation, view model) and the stats ("game.sound_log").

Usage: weapon_scenario.py <stok_player.exe> <fps_game module (.dll)> <fps_game project folder>
"""
import json
import math
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

PLAYER, MODULE, GAME_PROJECT = (Path(a) for a in sys.argv[1:4])
failures = []
TICK = 1.0 / 60.0
GUN = {"$type": "fps_game.WeaponData", "damage": 25.0, "fireRate": 6.0, "magazine": 12, "reserve": 36, "reloadTime": 1.5, "range": 100.0,
       "spread": 0.0, "recoilPitch": 0.012, "recoilYaw": 0.004, "recoilRecovery": 0.15}
VIEW_BASE = [0.3, -0.3, -0.5]


def check(name, ok, detail=""):
    print(("PASS " if ok else "FAIL ") + name + ("" if ok else "\n     " + str(detail)))
    if not ok:
        failures.append(name)


def entity(n, name, position, **components):
    comps = {"Name": {"value": name}, "Transform": {"position": position, "rotation": [0, 0, 0, 1], "scale": [1, 1, 1]}}
    comps.update(components)
    return {"id": f"{n:032x}", "components": comps}


SCENE = {"format": "stok.scene", "version": 1, "entities": [
    entity(1, "ground", [0, -0.5, 0], Collider={"shape": "Box", "halfExtents": [30, 0.5, 40]}),
    entity(2, "player", [0, 0, 0], CharacterController={"playerControlled": True}, **{"fps_game.Weapon": {}}),
    entity(3, "eye", [0, 1.6, 0], Camera={"fovY": 1.0, "viewModelFovY": 0.7}, PlayerCamera={}),
    entity(4, "dummy", [0, 1.6, -10], Collider={"shape": "Box", "halfExtents": [0.5, 1.0, 0.5], "surface": "metal"},
           **{"fps_game.Health": {"current": 100.0, "max": 100.0}}),
    entity(5, "wall", [0, 5, -20], Collider={"shape": "Box", "halfExtents": [30, 10, 0.5], "surface": "stone"}),
    entity(6, "view_model", VIEW_BASE),
]}


def components(saved, name):
    for e in json.loads(saved.read_text())["entities"]:
        if e["components"].get("Name", {}).get("value") == name:
            return e["components"]
    return {}


def pitch_yaw(q):
    x, y, z, w = q
    fx, fy, fz = -2 * (x * z + w * y), -2 * (y * z - w * x), -(1 - 2 * (x * x + y * y))
    return math.asin(max(-1.0, min(1.0, fy))), math.atan2(-fx, -fz)


def eye_angles(saved):
    return pitch_yaw(components(saved, "eye").get("Transform", {}).get("rotation", [0, 0, 0, 1]))


def clicks(*spans):
    events = []
    for first, last in spans:
        events.append({"frame": first, "type": "mouse_down", "button": "Left"})
        events.append({"frame": last, "type": "mouse_up", "button": "Left"})
    return events


def key(k, frame):
    return [{"frame": frame, "type": "key_down", "key": k}, {"frame": frame + 1, "type": "key_up", "key": k}]


with tempfile.TemporaryDirectory(prefix="stok_weapon_") as tmp:
    tmp = Path(tmp)
    (tmp / "bin").mkdir()
    for f in PLAYER.parent.glob("*.dll"):
        if f.name != MODULE.name:
            shutil.copy2(f, tmp / "bin" / f.name)
    shutil.copy2(PLAYER, tmp / "bin" / PLAYER.name)
    shutil.copy2(MODULE, tmp / "bin" / MODULE.name)
    counter = [0]

    def run(events, frames, gun=None, extra=()):
        counter[0] += 1
        tag = f"r{counter[0]}"
        project = tmp / f"project_{tag}"
        shutil.copytree(GAME_PROJECT, project, ignore=shutil.ignore_patterns("code", ".cache"))
        (project / "scenes").mkdir(exist_ok=True)
        (project / "scenes" / "level.scene").write_text(json.dumps(SCENE))
        (project / "data" / "weapon.json").write_text(json.dumps({**GUN, **(gun or {})}))
        script = tmp / f"{tag}_input.json"
        script.write_text(json.dumps({"version": 1, "events": events}))
        saved, stats = tmp / f"{tag}.scene", tmp / f"{tag}.json"
        r = subprocess.run([str(tmp / "bin" / PLAYER.name), "--headless", "--project", str(project), "--user-dir", str(tmp / f"user_{tag}"),
                            "--scene", str(project / "scenes" / "level.scene"), "--frames", str(frames), "--fixed-dt", repr(TICK),
                            "--input-script", str(script), "--save-scene", str(saved), "--stats", str(stats), *extra],
                           capture_output=True, text=True, timeout=120)
        st = json.loads(stats.read_text()) if stats.exists() else {}
        weapon = components(saved, "player").get("fps_game.Weapon", {}) if saved.exists() else {}
        return r, saved, st, weapon

    def log_of(st):
        return [e.split("@")[0] for e in st.get("run", {}).get("game.sound_log", "").split(",") if e]

    def view_pos(saved):
        return components(saved, "view_model").get("Transform", {}).get("position", VIEW_BASE)

    # 1. hold the button for 35 frames at 6 shots/s: shots at ticks 1, 11, 21, 31 -> 4 shots, 4 hits on the metal dummy
    r, saved, st, w = run(clicks((5, 40)), 150)
    out = r.stdout + r.stderr
    check("the player runs the weapon scene", r.returncode == 0 and w, out[-600:])
    check("fire rate: 4 shots in 35 ticks at 6 per second", w.get("shots") == 4, w)
    check("hitscan: every shot hits the dummy", w.get("hits") == 4, w)
    check("ammo: 12 - 4 left in the magazine, reserve untouched", w.get("magazine") == 8 and w.get("reserve") == 36, w)
    dummy = components(saved, "dummy").get("fps_game.Health", {})
    check("damage: 4 x 25 takes the 100 health to 0, one kill", dummy.get("current") == 0.0 and w.get("kills") == 1, [dummy, w])
    log = log_of(st)
    check("sounds: 4 shots and 4 impacts by the surface of the body that was hit",
          log.count("weapon.fire") == 4 and log.count("impact.metal") == 4 and "impact.stone" not in log, log)
    pitch, yaw = eye_angles(saved)
    check("recoil recovery: the view is back at rest long after the last shot",
          abs(pitch) < 1e-4 and abs(yaw) < 1e-4 and abs(w.get("kickPitch", 1)) < 1e-6, [pitch, yaw, w])
    check("view model: back at its resting place", all(abs(a - b) < 1e-4 for a, b in zip(view_pos(saved), VIEW_BASE)), view_pos(saved))
    c = st.get("counters", {})
    check("no errors in the log", c.get("log.errors") == 0 and c.get("log.critical") == 0, c)
    check("decals: a living target keeps no bullet hole", c.get("game.decals") == 0 and c.get("game.decals.live") == 0, c)
    # Task 11.6 (decision 097): a muzzle flash per shot and sparks per impact, both gone again (0.1 s) long after the last shot; the effects come from
    # project://particles
    check("effects: 4 muzzle flashes and 4 impact sparks, none left alive", c.get("game.effects") == 8 and c.get("game.effects.live") == 0, c)
    check("effects: the project's two particle effects are loaded", c.get("particles.effects") == 2 and c.get("particles.library.errors") == 0, c)
    r2, saved2, st2, w2 = run(clicks((5, 40)), 150)
    check("deterministic: a second run gives the same sound log", log_of(st2) == log and w2 == w, [log_of(st2), log])

    # 2. recoil kicks the camera up per shot while it is not recovering (recoilRecovery 0); scale 0 means no kick at all
    r, saved, st, w = run(clicks((5, 40)), 60, {"recoilRecovery": 0.0})
    pitch, yaw = eye_angles(saved)
    check("recoil: 4 shots lift the view by 4 x 0.012 rad", abs(pitch - 0.048) < 1e-3 and 0 < abs(yaw) <= 0.016 + 1e-3, [pitch, yaw])
    r, saved, st, w = run(clicks((5, 40)), 60, {"recoilRecovery": 0.0}, ["--set", "game.recoil_scale=0"])
    pitch, yaw = eye_angles(saved)
    check("game.recoil_scale = 0: no camera kick", abs(pitch) < 1e-5 and abs(yaw) < 1e-5 and w.get("shots") == 4, [pitch, yaw, w])

    # 3. recoil recovery takes time: right after a shot the view is still above rest; hit marker and view model jump with the shot
    r, saved, st, w = run(clicks((5, 8)), 8)
    pitch, _ = eye_angles(saved)
    check("recoil recovers gradually, not at once", 0.002 < pitch < 0.012 and w.get("kickPitch", 0) > 0, [pitch, w])
    check("hit marker is up right after a hit", w.get("hitMarker", 0) > 0 and w.get("hits") == 1, w)
    check("view model kicks back with the shot", view_pos(saved)[2] > VIEW_BASE[2] + 0.005, view_pos(saved))

    # 4. reload: R after 4 shots; busy for 1.5 s, then the magazine is full from the reserve
    events = clicks((5, 40)) + key("R", 60)
    r, saved, st, w = run(events, 120)
    check("reload takes time: still reloading 1 s in, no ammo change yet", w.get("reloading") is True and w.get("magazine") == 8, w)
    check("view model sinks during the reload", view_pos(saved)[1] < VIEW_BASE[1] - 0.05, view_pos(saved))
    r, saved, st, w = run(events, 160)
    check("reload done after 1.5 s: magazine 12, reserve 32", w.get("reloading") is False and w.get("magazine") == 12 and w.get("reserve") == 32, w)
    check("the reload sound played once", log_of(st).count("weapon.reload") == 1, log_of(st))
    r, saved, st, w = run(clicks((5, 40)) + clicks((70, 80)) + key("R", 60), 120)
    check("no shot leaves the gun while reloading", w.get("shots") == 4, w)

    # 5. a short range misses; spread scatters the shots
    r, saved, st, w = run(clicks((5, 40)), 100, {"range": 5.0})
    check("range: out of reach nothing is hit", w.get("shots") == 4 and w.get("hits") == 0
          and components(saved, "dummy").get("fps_game.Health", {}).get("current") == 100.0, w)
    r, saved, st, w = run(clicks((5, 135)), 200, {"spread": 0.3, "magazine": 30, "reserve": 0})
    check("spread: shots scatter, some miss the dummy", w.get("shots", 0) >= 12 and w.get("hits", 99) < w.get("shots", 0), w)
    check("spread: shots that miss the dummy hit the wall or the ground", any(s.startswith("impact.") and s != "impact.metal" for s in log_of(st)), log_of(st))

    # 5b. Task 11.5 (decision 096): every shot that does not hit the dummy leaves a decal on the wall or the ground, up to render.decals.max, the oldest reused
    c = st.get("counters", {})
    check("decals: one per shot that missed the dummy", c.get("game.decals") == w.get("shots", 0) - w.get("hits", 0) > 0
          and c.get("game.decals.live") == c.get("game.decals"), c)
    r, saved, st, w = run(clicks((5, 135)), 200, {"spread": 0.3, "magazine": 30, "reserve": 0}, ["--set", "render.decals.max=3"])
    c = st.get("counters", {})
    check("decals: the pool holds render.decals.max = 3, the oldest are reused", c.get("game.decals", 0) > 3 and c.get("game.decals.live") == 3
          and c.get("game.decals.reused") == c.get("game.decals", 0) - 3, c)
    decal_entities = [e for e in json.loads(saved.read_text())["entities"] if "Decal" in e["components"]]
    check("decals: three Decal entities in the saved scene, the newest serials", len(decal_entities) == 3
          and sorted(e["components"]["Decal"]["serial"] for e in decal_entities) == list(range(c.get("game.decals", 0) - 2, c.get("game.decals", 0) + 1)), decal_entities)

    # 6. empty gun: dry fire clicks, nothing else changes
    r, saved, st, w = run(clicks((5, 40)), 80, {"magazine": 2, "reserve": 0})
    check("empty magazine and no reserve: 2 shots, then dry fire", w.get("shots") == 2 and w.get("magazine") == 0 and "weapon.empty" in log_of(st), [w, log_of(st)])

if failures:
    print(f"{len(failures)} check(s) failed")
    sys.exit(1)
print("all weapon scenario checks passed")
