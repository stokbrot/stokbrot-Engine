// The procedural sky of Task 5.7 (RenderView::environment.mode = Sky): radiance in linear light for a world direction `d` (unit length, +Y up)
// and the unit direction to the sun. A horizon-to-zenith gradient, a darker ground, and a soft sun lobe (not a disc: a sun disc is thousands
// of times brighter than the rest and would make the prefiltered maps noisy). tests/render/environment_tests.cpp repeats this function on the CPU
// and compares the sky background and the irradiance map with it, so a change here needs the same change there.

float3 skyRadiance(float3 d, float3 sun) {
    const float3 zenith = float3(0.18, 0.35, 0.75);
    const float3 horizon = float3(0.75, 0.82, 0.90);
    const float3 ground = float3(0.25, 0.22, 0.20);
    const float h = d.y;
    float3 color = h >= 0.0 ? lerp(horizon, zenith, pow(saturate(h), 0.5)) : lerp(horizon, ground, pow(saturate(-h), 0.4));
    color += float3(1.0, 0.85, 0.6) * 8.0 * pow(saturate(dot(d, sun)), 200.0);
    return color;
}
