# 107 Lightmap fixes

Status: accepted (fixes to Tasks 11.9b and 11.9c)

- Baker noise: direct light (exact shadow rays) is accumulated apart from the noisy indirect light, only the indirect part is denoised (looser luminance stop), and sample positions are pulled 0.2 texel inside their triangle so seam texels do not shoot rays from a neighbouring plane. Cost: accumulation buffer 32 bytes per texel. Same seed stays bit-identical.
- Mips: atlases are cooked with a box-filtered mip chain (`mips: true`), `pbr.slang` uses `SampleGrad` with derivatives taken outside the divergent branch; other goldens unchanged.
- Editor: `MeshRenderer::lightmap` and `lightmapScaleOffset` are read-only in the inspector (a read-only vec4 is drawn as four numbers, not a colour picker).
