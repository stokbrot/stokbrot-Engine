# 123 Phase 13: engine features

Status: accepted (Phase 13 plan)

- Phase 13 builds what every game made with the engine needs, whatever its genre: color grading, depth of field, motion blur, physics and custom movement
  in game code, blend
  spaces, root motion, IK, ragdolls, editor prefabs, multi-selection and copy/paste, a material editor, localization, audio spaces,
  and a complete engine manual as a PDF (docs/TASKS.md, Phase 13).
- Game dependent, built only when a game asks for it: terrain, foliage, water, vehicles, AI perception, behaviour trees, morph targets,
  sequencer, editor plugins, networking.
- Not planned: deferred rendering (clustered forward already handles many lights and works with TAA), virtualized geometry and
  textures (meshlets + LOD are enough at this scale), 2D sprites and tilemaps (a 3D engine), cloth and destruction (heavy, rarely
  central), HRTF (small gain over panning), platform services, asset store and analytics (no store or backend), version control
  inside the editor (git does it).
