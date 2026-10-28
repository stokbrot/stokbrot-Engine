# 125 - Color grading in the post chain

Decision: grading (white balance, lift/gamma/gain, contrast, saturation, optional `.cube` LUT) runs in the tonemap pass after the tonemapper, driven by `render.grading.*` cvars and blended with `PostVolume` boxes at the camera.
Why: it changes the look of a game without shaders; one extra pass would cost bandwidth, the tonemap draw already has the pixel in a register.
Consequence: LUTs are 2D 1024x32 strips (no 3D image support in `GpuImageDesc`), every .cube is resampled to 32^3; volumes blend numbers only, the LUT is global (cvar); disabled grading is pixel identical.
