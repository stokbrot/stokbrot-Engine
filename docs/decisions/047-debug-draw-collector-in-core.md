# 047 Debug drawing: a CPU collector in core, drawn by the renderer from spans

- `DebugDraw` (core) only collects line vertices (two depth buckets: tested, overlay) and ages them; physics, nav and gameplay can use it without seeing the GPU. The renderer takes `RenderView::debugLines` / `debugLinesOverlay` spans and draws them as a line list at the end of the scene pass.
- Lines are drawn before post-processing (so they are tone mapped) and not in the EntityId view. Colours are 8-bit sRGB, decoded in the shader.
- Rejected: a renderer-owned global debug API (hidden state, the renderer would be needed in core); text and filled shapes (not in 7.2's scope).
