# 105 Lightmaps at runtime

Status: accepted (Task 11.9c)

- uv1 is a separate per-mesh device-address buffer (8 bytes per vertex, uploaded only for scenes with a lightmap sidecar), the atlas is a bindless slot per draw in `DrawGpu` (224 bytes now); the geometry arena, meshlet path and models without lightmaps do not change, and with `render.lightmaps` off or no sidecar nothing is created.
- A lightmapped draw's diffuse ambient is `V * albedo * (1 - metallic) * material AO` instead of the IBL diffuse (V = E / pi from the baker); specular IBL, probes and SSR stay. GTAO is not multiplied into the baked diffuse (the bake holds the static occlusion; applying both would darken twice) but still shapes its specular term; dynamic draws keep IBL and GTAO as before.
- `runtime::SceneLightmaps` reads `<scene>.lightmaps.json` and loads the BC6H atlases through the asset manager (streaming and hot reload for free); a not-Ready atlas is a null handle and its draws fall back to IBL.
- Decision 107 changed two things here: atlases carry a mip chain and the shader samples with `SampleGrad` (was mip 0 only), and `MeshRenderer::lightmap`/`lightmapScaleOffset` are visible read-only in the inspector.
