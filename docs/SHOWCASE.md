# Phase 11 showcase

A compact courtyard (`projects/showcase`) that shows every Phase 11 visual: sun with cascades, 36 coloured clustered point lights, decals, GPU particles
(braziers), a reflection probe over a glossy floor with chrome/gold/copper objects, fog volumes plus height fog, a small baked-lightmap Cornell corner,
PBR sample spheres on a plinth and five bouncing physics balls (motion for TAA).

## Look at it yourself

The player only loads cooked assets (`cache://cooked`). Cook once, otherwise every model and texture falls back to the checker/cube and the scene looks untextured:

```
build\dev\bin\stok_cooker.exe cook --project projects/showcase
build\dev\bin\stok_player.exe --project projects/showcase
```

Fly camera: WASD, hold the right mouse button to look, `camera.fly_speed` (4 m/s here). The settings menu exists only in fps_game, so toggle features with `--set`
(any cvar; the project uses preset `high`, SSR and fog are off by default in every preset):

```
--set render.quality=ultra          low | medium | high | ultra
--set render.ssr=true               screen-space reflections
--set render.fog=true               volumetric fog (fog volumes + height fog)
--set render.taa=false              TAA
--set render.scale=0.67             FSR 1 render scale
--set render.gtao=false             ambient occlusion
--set render.reflection_probes=false
--set render.lightmaps=false        the Cornell corner falls back to the dynamic lighting
--set render.decals=false           --set render.particles=false      --set render.clustered=false
--set render.debug_view=clusters    also: fog, gtao, lightmap, ...
```

There is no live toggle UI in the player beyond the `render.ui` debug-view dropdown; restart with other `--set` values to compare.

## Regenerate

```
python tools/make_showcase_project.py        # writes projects/showcase (scene, glTF shapes, particles, cameras.json)
python tools/showcase.py --bake              # cooks, bakes the lightmaps (GPU ray queries), renders docs/showcase/*.png
python tools/showcase.py                     # renders only (headless, --fixed-dt, 150 frames per shot; never opens a window)
```

The generator overwrites the baked scene, so run it before `--bake`. Needs a built `stok_player.exe` / `stok_cooker.exe` (`--player PATH` to point elsewhere).
Gallery as a web page: [showcase/index.html](showcase/index.html).

## Gallery (OFF left, ON right; 1280x720, preset high, SSR and fog off unless the pair is about them)

Cost column: the Phase 11 table (docs/TASKS.md, 1080p `level` benchmark), then the GPU time of these shots from `showcase/results.json` (OFF vs ON; single runs on a
busy machine, noise 5 to 30 percent, indicative only).

| Feature | What it does | cvar | Cost | OFF | ON |
|---|---|---|---|---|---|
| TAA | temporal anti-aliasing with motion vectors; see the zoom crops | `render.taa` | +0.28 ms; here 2.45 vs 2.45 ms | [off](showcase/taa_off.jpg) [zoom](showcase/taa_off_zoom.png) | [on](showcase/taa_on.jpg) [zoom](showcase/taa_on_zoom.png) |
| Render scale | renders at 0.67 and upscales (FSR 1) | `render.scale` | cheaper, 1.56 to 1.35 ms; here 2.36 vs 2.03 ms | [1.0](showcase/fsr_off.jpg) [zoom](showcase/fsr_off_zoom.png) | [0.67](showcase/fsr_on.jpg) [zoom](showcase/fsr_on_zoom.png) |
| GTAO | ground-truth ambient occlusion (ON shot: intensity 3, radius 1.5) | `render.gtao` | +0.41 ms; here 2.31 vs 2.48 ms | [off](showcase/gtao_off.jpg) [zoom](showcase/gtao_off_zoom.png) | [on](showcase/gtao_on.jpg) [zoom](showcase/gtao_on_zoom.png) |
| SSR | screen-space reflections on the glossy floor | `render.ssr` | +1.7 ms (`level`) to +3.9 ms (`ssr` scene); here 2.38 vs 2.80 ms | [off](showcase/ssr_off.jpg) | [on](showcase/ssr_on.jpg) |
| Reflection probes | box-projected cube capture for the chrome objects | `render.reflection_probes` | +0.05 ms; here 2.36 vs 2.38 ms | [off](showcase/probes_off.jpg) | [on](showcase/probes_on.jpg) |
| Lightmaps | baked indirect light and colour bleed in the Cornell corner | `render.lightmaps` | free at runtime; here 2.35 vs 2.35 ms | [off](showcase/lightmaps_off.jpg) | [on](showcase/lightmaps_on.jpg) |
| Volumetric fog | froxel fog with sun shafts, fog volumes and height fog | `render.fog` | +0.15 ms; here 2.58 vs 2.62 ms | [off](showcase/fog_off.jpg) | [on](showcase/fog_on.jpg) |
| Decals | bullet holes and scorch marks projected on walls and floor | `render.decals` | free unused, +1.0 ms for 960; here 2.29 vs 2.32 ms | [off](showcase/decals_off.jpg) | [on](showcase/decals_on.jpg) |
| Particles | GPU particles: fire, smoke, sparks on the braziers | `render.particles` | free unused; here 2.30 vs 2.36 ms | [off](showcase/particles_off.jpg) | [on](showcase/particles_on.jpg) |
| Clustered lights | 480 extra small lights; the debug view shows the clusters | `render.clustered` | `many_lights` 10.3 to 1.9 ms; here 7.6 vs 3.2 ms | [off](showcase/clustered_off.jpg) | [on](showcase/clustered_on.jpg) [clusters](showcase/clustered_debug.png) |

Quality presets at 1920x1080 with SSR and fog on (Phase 11 table without SSR/fog: low 1.18, medium 1.68, high 2.11, ultra 2.01 ms; this scene with them:
3.5 / 4.3 / 5.2 / 5.5 ms): [low](showcase/preset_low_1080p.jpg), [medium](showcase/preset_medium_1080p.jpg), [high](showcase/preset_high_1080p.jpg),
[ultra](showcase/preset_ultra_1080p.jpg). Everything on: [hero](showcase/hero_1080p.jpg).

## Honest notes

- Clearly visible: SSR, probes, decals, particles, fog (haze), TAA (edge crops), lightmaps (soft bounce, red and green bleed on the boxes).
- GTAO is subtle here: the strong sun leaves little ambient light to occlude. The ON shot uses a raised intensity; the effect shows only in contact creases.
- Lightmaps ON looks brighter and a bit washed out in the corner: the baked value includes the direct light of the Cornell point light (decision 104), which
  also still shades dynamically. Only the light intensity was lowered.
- Clustered OFF: with 480 lights the unclustered path only shades the first 256, and the picture is visibly darker with weaker sun shading. That is what the
  screenshot shows; it was not investigated further.
- Not checked: a windowed run, how it feels by eye, FSR upscale quality on a real display (headless only). GPU times are single runs on a busy machine.
