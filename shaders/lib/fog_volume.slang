// Reading the integrated froxel volume of the volumetric fog (Task 11.10, decision 106). The volume is a 2D array of 64 slices (160 x 90 texels); slice k
// holds, for rays from the camera, what the fog does between the camera and the FAR edge of slice k: rgb = light scattered towards the camera, premultiplied
// by the exposure; a = transmittance. The boundaries of the slices are exponential in view depth (fogRange). The continuous slice coordinate s runs from 0
// (the near distance: nothing in the way, T = 1) to 64; between two boundaries the values are interpolated linearly, which is exact for fog whose
// density is constant inside a slice. The caller includes lib/gpu_records.slang.

float4 fogLookup(Texture2DArray<float4> volume, SamplerState volumeSampler, float2 uv, float s) {
    const float clamped = clamp(s, 0.0, 64.0);
    const float lower = floor(clamped);
    const float t = clamped - lower;
    float4 a = float4(0.0, 0.0, 0.0, 1.0);
    if (lower > 0.5) {
        a = volume.SampleLevel(volumeSampler, float3(uv, lower - 1.0), 0);
    }
    const float4 b = volume.SampleLevel(volumeSampler, float3(uv, min(lower, 63.0)), 0);
    return lerp(a, b, t);
}

// rgb: the in-scattered light to add, a: the transmittance to multiply the surface colour with
float4 fogAtPosition(SceneGpu *scene, Texture2DArray<float4> volume, SamplerState volumeSampler, float3 worldPosition) {
    const float4 clip = mul(scene->viewProjNoJitter, float4(worldPosition, 1.0));
    const float w = max(clip.w, 1e-6);
    const float2 uv = clip.xy / w * 0.5 + 0.5;
    const float s = log(max(w / scene->fogRange.x, 1.0)) * scene->fogRange.z;
    return fogLookup(volume, volumeSampler, uv, s);
}
