# 106 Volumetric fog

Status: accepted (Task 11.10)

- A 160x90x64 froxel volume (RGBA16F 2D arrays, because the GPU layer has no 3D images; manual z-lerp in the shaders) with exponential depth slices from the cluster near plane to `min(render.fog.max_distance, far)`. Two compute passes (`fog_scatter`, `fog_integrate`) fill the density and in-scattering (sun with the cascaded shadow maps and Henyey-Greenstein phase, unshadowed cluster lights, ambient from the irradiance map), reproject a jittered history (clamped, weight 0 on the first frame, after a gap or on `resetHistory`) and integrate front to back into a second volume that the lit shader, the sky and Blend materials read. Particles and the view model are not fogged.
- Density = global height fog (`render.fog.density`, `.height`, `.height_falloff`, `.color`, `.anisotropy`) plus up to 32 `FogVolume` boxes (ECS component, extracted into `RenderList::fogVolumes` like decals and probes, softened by `blendDistance`).
- Everything is lazy: with `render.fog` off nothing is created and the picture is bit-identical; with it on but density 0 and no volumes no pass runs. `render.fog` stays off in every preset: a default density would change every scene, so it is an opt-in look. The cost is small (`level`, 1080p, release: +0.15 ms GPU p50, 0.10 ms scatter and 0.04 ms integrate), so this is a look decision, not a budget one.
