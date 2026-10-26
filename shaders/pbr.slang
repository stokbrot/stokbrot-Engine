// The lit mesh shader (Task 5.2): the glTF metallic-roughness material (base colour, normal map, metallic-roughness, occlusion, emissive)
// lit by every light of the light buffer (directional, point, spot) plus the light from the environment (image-based, Task 5.7) or a constant ambient term, in linear light. The result is
// multiplied by the scene's exposure and written into the RGBA16F scene target (values above 1.0 survive until the blit).
// Blend materials use the same shader with colour blending on (the pipeline decides); `alpha` is baseColor.a * texture.a.
// The BRDF is lib/brdf.slang; lights are in physical units (lux for a directional light, candela for point and spot).

#include "lib/mesh_common.slang"
#include "lib/brdf.slang"

// Task 5.5: the cascades of the shadowed directional light, a D32 2D array (one layer per cascade) read with a comparison sampler (set 2).
[[vk::binding(0, 2)]] Texture2DArray<float> shadowMap;
[[vk::binding(1, 2)]] SamplerComparisonState shadowSampler;
// Task 5.6: the atlas of spot and point lights (one D32 image, tiles in a grid), read with the same comparison sampler.
[[vk::binding(2, 2)]] Texture2D<float> shadowAtlas;
// Task 5.7: the environment lighting maps (set 2, bindings 3 to 6; binding 7 is the environment cube of the sky background)
[[vk::binding(3, 2)]] TextureCube<float4> irradianceMap; // E / pi around the direction
[[vk::binding(4, 2)]] TextureCube<float4> specularMap;   // mip m: GGX-prefiltered radiance at roughness m / last mip
[[vk::binding(5, 2)]] Texture2D<float4> brdfLut;         // x: N.V, y: roughness; r: scale of F0, g: bias
[[vk::binding(6, 2)]] SamplerState iblSampler;
// Task 11.7 (decision 098): the ground-truth ambient occlusion of the frame (R16F, the scene's size, 1 = open), read at the fragment's own pixel
[[vk::binding(8, 2)]] Texture2D<float> aoMap;
// Task 11.8a (decision 100): the baked reflection probes, one cube per probe slot (6 layers each), the same prefiltered layout as specularMap (the
// binding is partially bound: nothing is behind it while SceneGpu::probeInfo.x is 0)
[[vk::binding(9, 2)]] TextureCubeArray<float4> probeMap;
// Task 11.8b (decision 102): the depth pyramid with the maximum of 2x2 per level (nearest surface, reversed-Z) and the previous frame's scene colour
// (scene-referred radiance, mip chain), both partially bound: nothing is behind them while SceneGpu::ssrInfo.x is 0
[[vk::binding(10, 2)]] Texture2D<float> ssrPyramid;
[[vk::binding(11, 2)]] Texture2D<float4> ssrHistory;
// Task 11.10 (decision 106): the integrated froxel volume of the fog (rgb: light scattered towards the camera, premultiplied by the exposure, a: transmittance),
// partially bound: nothing is behind it while SceneGpu::fogInfo.x is 0
[[vk::binding(12, 2)]] Texture2DArray<float4> fogVolume;
#include "lib/fog_volume.slang"

// The light from all around (split sum with the multiple-scattering compensation of Fdez-Aguera 2019): the energy the single-scattering
// specular term loses is added back as a diffuse-like lobe, so a white surface in a white environment is white at every roughness. Without
// environment maps the constant ambient stands in.
// `gtao` is the screen-space occlusion (Task 11.7): 1 or more = none, and the code below is exactly the one without it. Below 1 the diffuse term
// is darkened with the multi-bounce fit of Jimenez 2016 (a bright surface gets some of the light back) and the specular term with the
// specular occlusion of Lagarde 2014 (it depends on the roughness and the angle to the view).
float multiBounceAo(float ao, float3 albedo) {
    const float3 a = 2.0404 * albedo - 0.3324;
    const float3 b = -4.7951 * albedo + 0.6417;
    const float3 c = 2.7552 * albedo + 0.6903;
    const float3 bounced = max(float3(ao, ao, ao), ((ao * a + b) * ao + c) * ao);
    return dot(bounced, float3(0.3333333, 0.3333334, 0.3333333)); // one factor for all channels keeps the hue
}

float specularOcclusion(float nDotV, float ao, float roughness) {
    return saturate(pow(nDotV + ao, exp2(-16.0 * roughness - 1.0)) - 1.0 + ao);
}

// Task 11.8a: the reflection probes at a world position. Returns the probes' radiance for the direction `dir` at `roughness`, already multiplied by
// each probe's weight, and the total weight (0 = no probe applies, 1 = the probes cover the fragment entirely) in `weight`: the global environment
// gets the rest. A probe's weight is the distance from the box's nearest face over its blend distance, clamped to 1. Of the probes whose box holds the
// position the two with the highest importance (then the highest weight) are used: a probe of higher importance takes its weight first and the other
// fills what is left; of equal importance both weights are scaled down together when they add up to more than 1. The direction is parallax-corrected:
// the probe is sampled towards the point where the ray from the position along `dir` leaves the box, seen from the capture point.
float3 probeRadiance(SceneGpu *scene, float3 p, float3 dir, float roughness, out float weight) {
    weight = 0.0;
    const uint count = min(scene->probeInfo.x, 8u);
    int i0 = -1;
    int i1 = -1;
    float w0 = 0.0;
    float w1 = 0.0;
    float im0 = 0.0;
    float im1 = 0.0;
    for (uint i = 0; i < count; ++i) {
        ProbeGpu *probe = &scene->probes[i];
        const float3 inside = probe->extentsImportance.xyz - abs(p - probe->centerBlend.xyz);
        const float edge = min(inside.x, min(inside.y, inside.z));
        if (edge <= 0.0) {
            continue;
        }
        const float w = saturate(edge / max(probe->centerBlend.w, 1e-4));
        const float im = probe->extentsImportance.w;
        if (i0 < 0 || im > im0 || (im == im0 && w > w0)) {
            i1 = i0;
            w1 = w0;
            im1 = im0;
            i0 = int(i);
            w0 = w;
            im0 = im;
        } else if (i1 < 0 || im > im1 || (im == im1 && w > w1)) {
            i1 = int(i);
            w1 = w;
            im1 = im;
        }
    }
    if (i0 < 0) {
        return float3(0.0, 0.0, 0.0);
    }
    float a = w0;
    float b = 0.0;
    if (i1 >= 0) {
        if (im0 > im1) {
            b = w1 * (1.0 - a);
        } else {
            b = w1;
            const float sum = a + b;
            if (sum > 1.0) {
                a /= sum;
                b /= sum;
            }
        }
    }
    weight = a + b;
    const float lod = roughness * scene->iblParams.z;
    float3 result = float3(0.0, 0.0, 0.0);
    for (int k = 0; k < 2; ++k) {
        const int index = k == 0 ? i0 : i1;
        const float w = k == 0 ? a : b;
        if (index < 0 || w <= 0.0) {
            continue;
        }
        ProbeGpu *probe = &scene->probes[index];
        const float3 center = probe->centerBlend.xyz;
        const float3 extents = probe->extentsImportance.xyz;
        // the ray leaves the box at the nearest of the three far faces (a direction component near 0 never leaves through its axis)
        const float3 safeDir = float3(abs(dir.x) < 1e-5 ? 1e-5 : dir.x, abs(dir.y) < 1e-5 ? 1e-5 : dir.y, abs(dir.z) < 1e-5 ? 1e-5 : dir.z);
        const float3 inv = float3(1.0, 1.0, 1.0) / safeDir;
        const float3 t1 = (center + extents - p) * inv;
        const float3 t2 = (center - extents - p) * inv;
        const float3 tFar = max(t1, t2);
        const float t = max(min(tFar.x, min(tFar.y, tFar.z)), 0.0);
        const float3 sampleDir = p + dir * t - center;
        result += probeMap.SampleLevel(iblSampler, float4(sampleDir, float(probe->info.x)), lod).rgb * w;
    }
    return result;
}

// Task 11.8b (decision 102): screen-space reflections. Marches the reflection ray through the max depth pyramid in pixel space (the depth is affine in
// screen space along a line, so z interpolates linearly; a cell whose nearest surface the ray stays in front of is skipped at a coarser level, a cell the
// ray may dip behind is refined), then reads the previous frame's colour where the ray hit, reprojected by the camera motion. Returns the radiance in
// the units of specularMap (before the final multiplication by iblParams.x) and the confidence in alpha: 0 = missed or left the screen (the caller
// keeps the probe/IBL light), -1 = not traced at all (rough surface, history empty).
static const float SSR_MAX_ROUGHNESS = 0.8;
static const float SSR_RAY_LENGTH = 100.0;

float4 traceSsr(SceneGpu *scene, float4 fragCoord, float3 worldPosition, float3 n, float3 v, float roughness) {
    if (roughness > SSR_MAX_ROUGHNESS || scene->ssrInfo.y == 0) {
        return float4(0.0, 0.0, 0.0, -1.0);
    }
    const float2 size = float2(float(scene->ssrInfo.z), float(scene->ssrInfo.w));
    const int pyramidTop = int(scene->ssrDepth.z) - 1;
    float3 dir = reflect(-v, n);
    if (roughness > 0.04) {
        // a per-pixel, per-frame jitter inside the lobe (interleaved gradient noise rotated by the frame seed); TAA averages it, the history mip blurs the rest
        const float seed = scene->ssrParams.w;
        const float a = frac(52.9829189 * frac(dot(fragCoord.xy, float2(0.06711056, 0.00583715)) + seed * 0.61803399));
        const float b = frac(52.9829189 * frac(dot(fragCoord.xy, float2(0.00583715, 0.06711056)) + seed * 0.75487766 + 0.37));
        const float phi = 6.2831853 * a;
        const float cosTheta = 1.0 - 2.0 * b;
        const float sinTheta = sqrt(max(1.0 - cosTheta * cosTheta, 0.0));
        const float3 jittered = normalize(dir + float3(sinTheta * cos(phi), cosTheta, sinTheta * sin(phi)) * (roughness * roughness * 0.6));
        if (dot(jittered, n) > 0.02) {
            dir = jittered;
        }
    }
    const float viewDepth = dot(worldPosition - scene->cameraExposure.xyz, scene->cameraForward.xyz);
    const float3 origin = worldPosition + n * (0.01 + 0.004 * max(viewDepth, 0.0)); // off the surface, so the ray does not hit the pixel it starts in
    float rayLength = SSR_RAY_LENGTH;
    const float towards = dot(dir, scene->cameraForward.xyz);
    if (towards < -1e-4) {
        rayLength = min(rayLength, max(dot(origin - scene->cameraExposure.xyz, scene->cameraForward.xyz) - 0.1, 0.0) / (-towards)); // stop at the near plane
    }
    const float4 h0 = mul(scene->viewProj, float4(origin, 1.0));
    const float4 h1 = mul(scene->viewProj, float4(origin + dir * rayLength, 1.0));
    if (h0.w <= 1e-4 || h1.w <= 1e-4) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    const float2 s0 = (h0.xy / h0.w * 0.5 + 0.5) * size;
    const float2 s1 = (h1.xy / h1.w * 0.5 + 0.5) * size;
    const float z0 = h0.z / h0.w;
    const float2 d = s1 - s0;
    const float dz = h1.z / h1.w - z0;
    const float2 invD = float2(1.0, 1.0) / float2(abs(d.x) < 1e-6 ? 1e-6 : d.x, abs(d.y) < 1e-6 ? 1e-6 : d.y);
    const float2 positive = float2(d.x >= 0.0 ? 1.0 : 0.0, d.y >= 0.0 ? 1.0 : 0.0);
    // the part of the ray that is on the screen
    float tMax = 1.0;
    if (d.x > 0.0) { tMax = min(tMax, (size.x - s0.x) * invD.x); }
    if (d.x < 0.0) { tMax = min(tMax, (0.0 - s0.x) * invD.x); }
    if (d.y > 0.0) { tMax = min(tMax, (size.y - s0.y) * invD.y); }
    if (d.y < 0.0) { tMax = min(tMax, (0.0 - s0.y) * invD.y); }
    const float pixelLength = length(d);
    const float eps = 0.001 / max(pixelLength, 1e-3);
    // leave the pixel the ray starts in
    float t;
    {
        const float2 cell = floor(s0);
        const float2 tb = ((cell + positive) - s0) * invD;
        t = min(tb.x, tb.y) + eps;
    }
    const float thickness = scene->ssrParams.y;
    const uint steps = uint(scene->ssrParams.x);
    int level = 0;
    bool hit = false;
    int2 hitCell = int2(0, 0);
    float hitZ = 0.0;
    for (uint i = 0; i < steps && t < tMax; ++i) {
        const float2 position = s0 + d * t;
        const float cellSize = float(1 << level);
        const float2 cell = floor(position / cellSize);
        const float2 tb = ((cell + positive) * cellSize - s0) * invD;
        const float tExit = min(min(tb.x, tb.y), tMax);
        const float zEnter = z0 + dz * t;
        const float zExit = z0 + dz * tExit;
        if (min(zEnter, zExit) <= 0.0) {
            break; // beyond the far plane
        }
        const int2 levelSize = int2(max(int(size.x) >> level, 1), max(int(size.y) >> level, 1));
        const int2 index = min(int2(cell), levelSize - 1);
        const float surface = ssrPyramid.Load(int3(index, level));
        const float zMin = min(zEnter, zExit);
        if (zMin >= surface || surface <= 1e-7) { // in front of everything in the cell (or only sky): on to the next cell, a coarser level
            t = tExit + eps;
            level = min(level + 1, pyramidTop);
        } else if (level > 0) {
            level -= 1; // the ray may dip behind a surface in this cell: look at its quarters
        } else {
            const float rayZ = clamp(surface, zMin, max(zEnter, zExit));
            const float behind = 1.0 / (scene->ssrDepth.x + scene->ssrDepth.y * rayZ) - 1.0 / (scene->ssrDepth.x + scene->ssrDepth.y * surface);
            if (behind < thickness) {
                hit = true;
                hitCell = index;
                hitZ = surface;
                break;
            }
            t = tExit + eps; // behind a thin thing: the ray passes
        }
    }
    if (!hit) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    const float2 hitUv = (float2(hitCell) + 0.5) / size;
    const float w = 1.0 / (scene->ssrDepth.x + scene->ssrDepth.y * hitZ);
    const float4 previous = mul(scene->ssrReproject, float4((hitUv * 2.0 - 1.0) * w, hitZ * w, w));
    if (previous.w <= 1e-4) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    const float2 previousUv = previous.xy / previous.w * 0.5 + 0.5;
    const float2 inside = min(min(previousUv, 1.0 - previousUv), min(hitUv, 1.0 - hitUv));
    float confidence = saturate(min(inside.x, inside.y) / 0.08); // fades towards the border of the screen
    confidence *= saturate((SSR_MAX_ROUGHNESS - roughness) / 0.25);
    const float hitPixels = t * pixelLength;
    const float lod = clamp(log2(max(1.0, roughness * hitPixels * 0.35)) + roughness * 2.0, 0.0, scene->ssrDepth.w - 1.0);
    const float3 colour = ssrHistory.SampleLevel(iblSampler, previousUv, lod).rgb;
    return float4(colour * (scene->ssrParams.z / max(scene->iblParams.x, 1e-4)), confidence);
}

// Task 11.9c (decision 105): `lightmap` is the baked value V = E / pi of a static draw (lightmapOn = 1), the lightmap's indirect light: it replaces the
// diffuse part of the environment light (and the constant ambient) with V * albedo * (1 - metallic) * the material's occlusion, which is what the baker
// computed (the bake already holds the occlusion by all static geometry, so the screen-space occlusion is not applied to it; it still shapes the
// specular term, where it stands for what the probes and the environment cannot know). The specular light stays as it is. lightmapOn = 0: the code below
// is exactly the one without lightmaps.
float3 ambientLight(SceneGpu *scene, float3 worldPosition, float3 n, float3 v, float3 baseColor, float metallic, float roughness, float occlusion, float gtao,
                    float4 ssr, float3 lightmap, bool lightmapOn) {
    if (scene->iblParams.y < 0.5) {
        if (lightmapOn) {
            return lightmap * baseColor * ((1.0 - metallic) * occlusion);
        }
        const float diffuseAo = gtao >= 1.0 ? 1.0 : multiBounceAo(gtao, baseColor);
        return scene->ambient.xyz * baseColor * (1.0 - metallic) * (occlusion * diffuseAo);
    }
    const float nDotV = max(dot(n, v), 1e-4);
    const float3 f0 = lerp(float3(0.04, 0.04, 0.04), baseColor, metallic);
    const float2 ab = brdfLut.SampleLevel(iblSampler, float2(nDotV, roughness), 0).rg;
    float3 radiance = specularMap.SampleLevel(iblSampler, reflect(-v, n), roughness * scene->iblParams.z).rgb;
    if (scene->probeInfo.x != 0) {
        // the probes carry the environment's intensity already (baked in), the final multiplication below must not scale them again
        float probeWeight;
        const float3 probes = probeRadiance(scene, worldPosition, reflect(-v, n), roughness, probeWeight);
        radiance = radiance * (1.0 - probeWeight) + probes / max(scene->iblParams.x, 1e-4);
    }
    if (ssr.a > 0.0) {
        radiance = lerp(radiance, ssr.rgb, ssr.a); // the traced reflection where the ray hit, the probes and the environment elsewhere
    }
    const float3 irradiance = irradianceMap.SampleLevel(iblSampler, n, 0).rgb;
    const float3 singleScatter = f0 * ab.x + ab.y;
    const float missing = max(1.0 - (ab.x + ab.y), 0.0);
    const float3 averageFresnel = f0 + (float3(1.0, 1.0, 1.0) - f0) / 21.0;
    const float3 multiScatter = missing * singleScatter * averageFresnel / (float3(1.0, 1.0, 1.0) - averageFresnel * missing);
    const float3 diffuse = baseColor * (1.0 - metallic) * (float3(1.0, 1.0, 1.0) - singleScatter - multiScatter);
    if (lightmapOn) {
        const float3 baked = lightmap * baseColor * ((1.0 - metallic) * occlusion);
        const float specularAo = gtao < 1.0 ? specularOcclusion(nDotV, gtao, roughness) * occlusion : occlusion;
        return singleScatter * radiance * (scene->iblParams.x * specularAo) + baked;
    }
    if (gtao < 1.0) {
        const float diffuseAo = multiBounceAo(gtao, baseColor) * occlusion;
        const float specularAo = specularOcclusion(nDotV, gtao, roughness) * occlusion;
        return (singleScatter * radiance * specularAo + (multiScatter + diffuse) * irradiance * diffuseAo) * scene->iblParams.x;
    }
    return (singleScatter * radiance + (multiScatter + diffuse) * irradiance) * (scene->iblParams.x * occlusion);
}

// 1 = lit, 0 = in shadow, filtered over (2 * pcfRadius + 1)^2 taps of the hardware's own 2x2 comparison filter. The cascade is picked by the
// camera depth; the position is pushed along the normal by a few texels (more at grazing angles) and the reference depth pulled towards the light.
float cascadeShadow(SceneGpu *scene, float3 worldPosition, float3 n, float3 l) {
    const float viewDepth = dot(worldPosition - scene->cameraExposure.xyz, scene->cameraForward.xyz);
    if (scene->cameraForward.w <= 0.0 || viewDepth >= scene->cameraForward.w) {
        return 1.0;
    }
    uint cascade = 0;
    for (uint i = 0; i < 3; ++i) {
        if (viewDepth > scene->cascadeSplits[i]) {
            cascade = i + 1;
        }
    }
    const float nDotL = saturate(dot(n, l));
    const float sinTheta = sqrt(max(1.0 - nDotL * nDotL, 0.0));
    const float3 offsetPosition = worldPosition + n * (scene->shadowParams.x * scene->cascadeTexel[cascade] * sinTheta);
    const float4 clip = mul(scene->cascadeViewProj[cascade], float4(offsetPosition, 1.0));
    const float2 uv = clip.xy * 0.5 + 0.5;
    // On a tilted receiver the stored depth changes by texel * tan(angle between the normal and the light) per texel across the map, and the filter
    // reads (radius + 1) texels away: that much slope-scaled bias keeps the surface from shadowing itself (acne) without lifting near shadows.
    const int radius = int(scene->shadowParams.z);
    const float tanTheta = min(sinTheta / max(nDotL, 0.1), 6.0);
    const float biasMeters = scene->shadowParams.y + float(radius + 1) * scene->cascadeTexel[cascade] * tanTheta;
    const float reference = clip.z - biasMeters / scene->cascadeDepthRange[cascade];
    float sum = 0.0;
    for (int y = -radius; y <= radius; ++y) {
        for (int x = -radius; x <= radius; ++x) {
            sum += shadowMap.SampleCmpLevelZero(shadowSampler, float3(uv + float2(x, y) * scene->shadowParams.w, float(cascade)), reference);
        }
    }
    const float taps = float((2 * radius + 1) * (2 * radius + 1));
    return sum / taps;
}

// Task 5.6: 1 = lit, 0 = in shadow, for a spot (one tile) or a point light (the tile of the face the surface lies in). The projection is a
// perspective one, so the biases are applied to the world position: pushed along the normal by a few texels of the tile at that distance, and
// pulled towards the light by the depth bias plus a slope term. The filter taps stay inside the tile (the neighbours belong to other lights).
float atlasShadow(SceneGpu *scene, LightGpu *light, float3 worldPosition, float3 n, float3 l) {
    uint tile = light->info.z;
    if (light->info.x == LIGHT_POINT) {
        const float3 d = worldPosition - light->positionRange.xyz;
        const float3 a = abs(d);
        uint face;
        if (a.x >= a.y && a.x >= a.z) {
            face = d.x >= 0.0 ? 0 : 1;
        } else if (a.y >= a.z) {
            face = d.y >= 0.0 ? 2 : 3;
        } else {
            face = d.z >= 0.0 ? 4 : 5;
        }
        tile += face;
    }
    const float tilesPerRow = scene->atlasParams.x;
    const float tileSize = scene->atlasParams.w;
    const float distanceToLight = length(light->positionRange.xyz - worldPosition);
    // the first row of the matrix is the tile's x axis scaled by the projection (cot of half the fov): its length, not element [0][0], which is zero for some faces
    const float texelWorld = 2.0 * distanceToLight / (length(scene->atlasViewProj[tile][0].xyz) * tileSize);
    const float nDotL = saturate(dot(n, l));
    const float sinTheta = sqrt(max(1.0 - nDotL * nDotL, 0.0));
    const int radius = int(scene->shadowParams.z);
    const float tanTheta = min(sinTheta / max(nDotL, 0.1), 6.0);
    const float3 biased = worldPosition + n * (scene->shadowParams.x * texelWorld * sinTheta)
                        + l * (scene->shadowParams.y + float(radius + 1) * texelWorld * tanTheta);
    const float4 clip = mul(scene->atlasViewProj[tile], float4(biased, 1.0));
    if (clip.w <= 0.0) {
        return 1.0;
    }
    const float3 ndc = clip.xyz / clip.w;
    const float2 inTile = ndc.xy * 0.5 + 0.5;
    if (ndc.z > 1.0 || any(inTile < 0.0) || any(inTile > 1.0)) {
        return 1.0; // outside the light's frustum: nothing stored there
    }
    const float guard = float(radius + 1) / tileSize;
    const float2 clamped = clamp(inTile, float2(guard, guard), float2(1.0 - guard, 1.0 - guard));
    const float2 cell = float2(fmod(float(tile), tilesPerRow), floor(float(tile) / tilesPerRow));
    const float2 uv = (cell + clamped) * scene->atlasParams.y;
    float sum = 0.0;
    for (int y = -radius; y <= radius; ++y) {
        for (int x = -radius; x <= radius; ++x) {
            sum += shadowAtlas.SampleCmpLevelZero(shadowSampler, uv + float2(x, y) * scene->atlasParams.z, ndc.z);
        }
    }
    const float taps = float((2 * radius + 1) * (2 * radius + 1));
    return sum / taps;
}

// Task 5.10: the debug views of the lit shader, selected by bits 4..7 of the push constant viewFlags (0 = the normal picture). They return the
// raw value (no exposure; the post chain does not run on them) and the renderer draws them like a lit frame otherwise.
static const uint DEBUG_ROUGHNESS = 1;
static const uint DEBUG_METALLIC = 2;
static const uint DEBUG_AO = 3;
static const uint DEBUG_EMISSIVE = 4;
static const uint DEBUG_CASCADES = 5;
static const uint DEBUG_LIGHT_COUNT = 6;
static const uint DEBUG_LIGHTING_ONLY = 7;
static const uint DEBUG_IBL_ONLY = 8;
static const uint DEBUG_DEPTH = 9;
static const uint DEBUG_OVERDRAW = 10;
static const uint DEBUG_CLUSTERS = 11;
static const uint DEBUG_DECALS = 12;
static const uint DEBUG_GTAO = 13;
static const uint DEBUG_REFLECTIONS = 14;
static const uint DEBUG_SSR = 15;
static const uint VIEW_FLAG_LIGHTMAP_DEBUG = 0x800u; // Task 11.9c: the Lightmap debug view (the mode field above only has 4 bits)
static const uint VIEW_FLAG_FOG_DEBUG = 0x1000u;      // Task 11.10: the Fog debug view

float3 heatColor(float t) { // blue (0) - cyan - green - yellow - red (1)
    const float x = saturate(t);
    return saturate(float3(4.0 * x - 2.0, min(4.0 * x, 4.0 - 4.0 * x), 2.0 - 4.0 * x));
}

// Task 11.4: the cluster of a world position (the grid of SceneGpu::clusterGrid, slice-major): the tile from the position projected by the camera
// without jitter, the slice from its view depth (exponential between clusterParams.x and .y; the first slice reaches to 0, the last to infinity).
uint clusterOf(SceneGpu *scene, float3 worldPosition) {
    const float4 clip = mul(scene->viewProjNoJitter, float4(worldPosition, 1.0));
    const float w = max(clip.w, 1e-6);
    const int tilesX = int(scene->clusterGrid.x);
    const int tilesY = int(scene->clusterGrid.y);
    const int slices = int(scene->clusterGrid.z);
    const int tx = clamp(int(floor((clip.x / w * 0.5 + 0.5) * float(tilesX))), 0, tilesX - 1);
    const int ty = clamp(int(floor((clip.y / w * 0.5 + 0.5) * float(tilesY))), 0, tilesY - 1);
    const int slice = clamp(int(floor(log(max(w / scene->clusterParams.x, 1.0)) * scene->clusterParams.z)), 0, slices - 1);
    return uint((slice * tilesY + ty) * tilesX + tx);
}

// Two entry points share the shading (Task 5.3):
//   fsMain       the normal one: alpha-masked materials discard, so the hardware tests depth after the shader (fragments are counted as they come);
//   fsMainEqual  the lit pass after the depth pre-pass: the pre-pass already cut the holes of masked materials, the depth test is EQUAL, and
//                the early depth test is declared, so only the visible fragment of each pixel is shaded (and counted). Without the discard the
//                declaration is exact: nothing is written before a discard that could still follow.
float4 shade(VsOut input, bool isFront, bool maskTest) {
    if ((pc.viewFlags & 2u) != 0) {
        pc.overdraw->add(1);
    }
    DrawGpu *draw = &pc.draws[input.drawId];
    MaterialGpu *material = &pc.materials[draw->material];
    SceneGpu *scene = pc.scene;

    const float4 baseTexel = textures[NonUniformResourceIndex(material->textures0.x)].Sample(colorSampler, input.uv);
    float4 base = material->baseColor * baseTexel;
    if (maskTest && (material->info.x & 1u) != 0 && base.a < float(material->info.y) / 255.0) {
        discard;
    }
    const float4 mrTexel = textures[NonUniformResourceIndex(material->textures0.z)].Sample(colorSampler, input.uv);
    float roughness = clamp(material->surface.y * mrTexel.g, 0.0, 1.0);
    float metallic = clamp(material->surface.x * mrTexel.b, 0.0, 1.0);
    const float occlusion = textures[NonUniformResourceIndex(material->textures0.w)].Sample(colorSampler, input.uv).r;
    const float3 emissive = material->emissive.xyz * textures[NonUniformResourceIndex(material->textures1.x)].Sample(colorSampler, input.uv).rgb;
    const uint mode = (pc.viewFlags >> 4) & 0xfu;
    if (mode == DEBUG_ROUGHNESS) {
        return float4(roughness, roughness, roughness, 1.0);
    }
    if (mode == DEBUG_METALLIC) {
        return float4(metallic, metallic, metallic, 1.0);
    }
    if (mode == DEBUG_AO) {
        return float4(occlusion, occlusion, occlusion, 1.0);
    }
    if (mode == DEBUG_EMISSIVE) {
        return float4(emissive, 1.0);
    }
    if (mode == DEBUG_OVERDRAW) {
        return float4(1.0, 0.55, 0.15, 0.25); // blended without depth writes: every fragment adds, so the brightness counts the layers
    }
    // Task 11.9c: the baked value of this draw (V = E / pi), read with the hardware filter and the mip level of the uv's screen derivatives (decision 107); a draw that has none stays dark
    const bool hasLightmap = draw->lightmap >= 0 && (draw->flags & 2u) == 0;
    float3 lightmapValue = float3(0.0, 0.0, 0.0);
    const float2 lightmapDx = ddx(input.lightmapUv); // outside the branch: derivatives need uniform control flow
    const float2 lightmapDy = ddy(input.lightmapUv);
    if (hasLightmap) {
        lightmapValue = textures[NonUniformResourceIndex(uint(draw->lightmap))].SampleGrad(colorSampler, input.lightmapUv, lightmapDx, lightmapDy).rgb;
    }
    if ((pc.viewFlags & VIEW_FLAG_LIGHTMAP_DEBUG) != 0) {
        return float4(hasLightmap ? lightmapValue : float3(0.1, 0.1, 0.1), 1.0);
    }

    // the shading normal: the interpolated normal, bent by the normal map in the tangent frame (glTF: +Y of the map points up, OpenGL style)
    float3 n = normalize(input.worldNormal);
    if (!isFront) {
        n = -n; // a double-sided material is lit from the side that is seen
    }
    const float3 geometricNormal = n;
    const float3 tangent = input.worldTangent.xyz - n * dot(n, input.worldTangent.xyz);
    if (dot(tangent, tangent) > 1e-10) {
        const float3 t = normalize(tangent);
        const float3 b = cross(n, t) * input.worldTangent.w;
        // byte 128 is exactly 0 (the renderer's flat-normal fallback texel is 128, 128, 255, which must not tilt the surface); the scale
        // is 255/127 instead of 2, and the result is normalised below
        const float3 mapped = (textures[NonUniformResourceIndex(material->textures0.y)].Sample(colorSampler, input.uv).xyz * 255.0 - 128.0) / 127.0;
        n = normalize(t * mapped.x + b * mapped.y + n * mapped.z);
    }

    // Task 11.5 (decision 096): the box decals of this fragment's cluster paint over the base colour, the roughness, the metal and the normal. The
    // derivatives are taken here, in uniform control flow, for the texture gradients inside the loop. Blend materials and the view-model pass get none.
    const uint clusterBits = scene->clusterGrid.w;
    uint cluster = 0;
    if (clusterBits != 0) {
        cluster = clusterOf(scene, input.worldPosition);
    }
    uint decalsHit = 0;
    const bool decalsOn = (clusterBits & 2u) != 0 && (draw->flags & 2u) == 0 && (material->info.x & 2u) == 0;
    const float3 positionDx = ddx(input.worldPosition);
    const float3 positionDy = ddy(input.worldPosition);
    if (decalsOn) {
        const uint decalCount = scene->decalCounts[cluster];
        uint *decalList = scene->decalIndices + cluster * scene->decalInfo.y;
        for (uint k = 0; k < decalCount; ++k) {
            DecalGpu *decal = &scene->decals[decalList[k]];
            const float3 local = mul(decal->worldToDecal, float4(input.worldPosition, 1.0)).xyz;
            if (any(abs(local) > float3(0.5, 0.5, 0.5))) {
                continue;
            }
            const float cosAngle = dot(geometricNormal, decal->axisZ.xyz);
            const float angleWeight = smoothstep(decal->params.x, lerp(decal->params.x, 1.0, 0.5), cosAngle);
            const float depthWeight = 1.0 - smoothstep(0.35, 0.5, abs(local.z));
            const float cameraDistance = length(scene->cameraExposure.xyz - input.worldPosition);
            const float distanceWeight = 1.0 - smoothstep(0.7 * decal->params.y, decal->params.y, cameraDistance);
            const float weight = angleWeight * depthWeight * distanceWeight;
            if (weight <= 0.0) {
                continue;
            }
            MaterialGpu *decalMaterial = &pc.materials[decal->info.x];
            const float2 uv = float2(local.x + 0.5, 0.5 - local.y);
            const float3 localDx = float3(dot(decal->worldToDecal[0].xyz, positionDx), dot(decal->worldToDecal[1].xyz, positionDx), 0.0);
            const float3 localDy = float3(dot(decal->worldToDecal[0].xyz, positionDy), dot(decal->worldToDecal[1].xyz, positionDy), 0.0);
            const float2 uvDx = float2(localDx.x, -localDx.y);
            const float2 uvDy = float2(localDy.x, -localDy.y);
            const float4 decalTexel = textures[NonUniformResourceIndex(decalMaterial->textures0.x)].SampleGrad(colorSampler, uv, uvDx, uvDy);
            const float coverage = saturate(decalTexel.a * decalMaterial->baseColor.a * decal->color.a * weight);
            if (coverage <= 0.0) {
                continue;
            }
            ++decalsHit;
            base.rgb = lerp(base.rgb, decalTexel.rgb * decalMaterial->baseColor.rgb * decal->color.rgb, coverage);
            const float4 decalMr = textures[NonUniformResourceIndex(decalMaterial->textures0.z)].SampleGrad(colorSampler, uv, uvDx, uvDy);
            roughness = lerp(roughness, clamp(decalMaterial->surface.y * decalMr.g, 0.0, 1.0), coverage);
            metallic = lerp(metallic, clamp(decalMaterial->surface.x * decalMr.b, 0.0, 1.0), coverage);
            const float3 mapped = (textures[NonUniformResourceIndex(decalMaterial->textures0.y)].SampleGrad(colorSampler, uv, uvDx, uvDy).xyz * 255.0 - 128.0) / 127.0;
            const float3 decalNormal = decal->axisX.xyz * mapped.x + decal->axisY.xyz * mapped.y + decal->axisZ.xyz * mapped.z;
            n = normalize(n + (decalNormal - decal->axisZ.xyz) * (coverage * decal->params.z));
        }
    }
    if (mode == DEBUG_DECALS) {
        return float4(decalsHit == 0 ? float3(0.05, 0.05, 0.05) : heatColor(float(decalsHit) / 4.0), 1.0);
    }

    const float3 v = normalize(scene->cameraExposure.xyz - input.worldPosition);
    // Task 11.7: the screen-space occlusion (not for the view model, which the depth the image came from does not hold the same way, nor for blended materials)
    float gtao = 1.0;
    if (scene->gtaoInfo.x != 0 && (draw->flags & 2u) == 0 && (material->info.x & 2u) == 0) {
        gtao = aoMap.Load(int3(int2(input.position.xy), 0));
    }
    if (mode == DEBUG_GTAO) {
        return float4(gtao, gtao, gtao, 1.0);
    }
    // Task 11.8b: the traced reflection (not for the view model, blended materials, nor a frame without environment lighting)
    float4 ssr = float4(0.0, 0.0, 0.0, -1.0);
    if (scene->ssrInfo.x != 0 && scene->iblParams.y >= 0.5 && (draw->flags & 2u) == 0 && (material->info.x & 2u) == 0) {
        ssr = traceSsr(scene, input.position, input.worldPosition, n, v, roughness);
    }
    if (mode == DEBUG_SSR) {
        // grey: not traced, dark red: the ray missed or left the screen, else green by the confidence of the hit
        if (ssr.a < 0.0) {
            return float4(0.1, 0.1, 0.1, 1.0);
        }
        return float4(ssr.a > 0.0 ? float3(0.0, ssr.a, 0.0) : float3(0.35, 0.0, 0.0), 1.0);
    }
    if (mode == DEBUG_DEPTH) {
        const float viewDepth = length(input.worldPosition - scene->cameraExposure.xyz);
        const float grey = 1.0 / (1.0 + max(viewDepth, 0.0) * 0.15); // 1 at the camera, 0.4 at 10 m, 0.12 at 50 m
        return float4(grey, grey, grey, 1.0);
    }
    if (mode == DEBUG_CASCADES) {
        const float viewDepth = dot(input.worldPosition - scene->cameraExposure.xyz, scene->cameraForward.xyz);
        uint cascade = 0;
        for (uint c = 0; c < 3; ++c) {
            if (viewDepth > scene->cascadeSplits[c]) {
                cascade = c + 1;
            }
        }
        const float3 tints[4] = {float3(1.0, 0.2, 0.2), float3(0.2, 1.0, 0.2), float3(0.25, 0.4, 1.0), float3(1.0, 0.9, 0.2)};
        const float3 tint = (scene->cameraForward.w > 0.0 && viewDepth < scene->cameraForward.w) ? tints[cascade] : float3(0.5, 0.5, 0.5);
        return float4(tint * (0.35 + 0.65 * saturate(n.y * 0.5 + 0.5)), 1.0);
    }
    if (mode == DEBUG_REFLECTIONS) {
        // the specular light of the reflection vector at the pixel's roughness; outside every probe the global environment at a quarter of the brightness
        const float3 r = reflect(-v, n);
        const float3 environment = specularMap.SampleLevel(iblSampler, r, roughness * scene->iblParams.z).rgb * scene->iblParams.x;
        float probeWeight = 0.0;
        float3 probes = float3(0.0, 0.0, 0.0);
        if (scene->probeInfo.x != 0) {
            probes = probeRadiance(scene, input.worldPosition, r, roughness, probeWeight);
        }
        return float4((environment * (1.0 - probeWeight) + probes) * lerp(0.25, 1.0, probeWeight), 1.0);
    }
    if (mode == DEBUG_IBL_ONLY) {
        return float4(ambientLight(scene, input.worldPosition, n, v, base.rgb, metallic, roughness, occlusion, gtao, ssr, lightmapValue, hasLightmap), 1.0);
    }
    const float3 albedo = mode == DEBUG_LIGHTING_ONLY ? float3(1.0, 1.0, 1.0) : base.rgb;
    uint litLights = 0;
    float3 color = float3(0.0, 0.0, 0.0);
    // the lights to visit: all of them, or (clustered, Task 11.4) the list of this fragment's cluster
    const bool clustered = (clusterBits & 1u) != 0;
    uint lightCount = scene->counts.x;
    uint *clusterList = scene->clusterIndices;
    if (clustered) {
        lightCount = scene->clusterCounts[cluster];
        clusterList = scene->clusterIndices + cluster * uint(scene->clusterParams.w);
    }
    if (mode == DEBUG_CLUSTERS) {
        return float4(lightCount == 0 ? float3(0.05, 0.05, 0.05) : heatColor(float(lightCount) / 32.0), 1.0);
    }
    for (uint j = 0; j < lightCount; ++j) {
        const uint i = clustered ? clusterList[j] : j;
        LightGpu *light = &pc.lights[i];
        float3 l;
        float attenuation = 1.0;
        if (light->info.x == LIGHT_DIRECTIONAL) {
            l = -normalize(light->direction.xyz);
        } else {
            const float3 toLight = light->positionRange.xyz - input.worldPosition;
            const float distanceSquared = max(dot(toLight, toLight), 1e-8);
            l = toLight * rsqrt(distanceSquared);
            attenuation = rangeWindow(distanceSquared, light->positionRange.w) / distanceSquared;
            if (light->info.x == LIGHT_SPOT) {
                const float cone = saturate(dot(normalize(light->direction.xyz), -l) * light->spot.x + light->spot.y);
                attenuation *= cone * cone;
            }
        }
        if (mode == DEBUG_LIGHT_COUNT) {
            litLights += attenuation > 0.0 ? 1 : 0;
            continue;
        }
        if (light->info.y == 1) {
            attenuation *= cascadeShadow(scene, input.worldPosition, n, l);
        } else if (light->info.y == 2 && attenuation > 0.0) {
            attenuation *= atlasShadow(scene, light, input.worldPosition, n, l);
        }
        const float nDotL = saturate(dot(n, l));
        if (nDotL > 0.0) {
            color += evaluateBrdf(n, v, l, albedo, metallic, roughness) * light->radiance.xyz * (attenuation * nDotL);
        }
    }
    if (mode == DEBUG_LIGHT_COUNT) {
        return float4(litLights == 0 ? float3(0.05, 0.05, 0.05) : heatColor(float(litLights) / 8.0), 1.0);
    }
    color += ambientLight(scene, input.worldPosition, n, v, albedo, metallic, roughness, mode == DEBUG_LIGHTING_ONLY ? 1.0 : occlusion, gtao, ssr, lightmapValue, hasLightmap);
    color += mode == DEBUG_LIGHTING_ONLY ? float3(0.0, 0.0, 0.0) : emissive;
    const float alpha = (material->info.x & 2u) != 0 ? base.a : 1.0;
    float3 lit = color * scene->cameraExposure.w;
    // Task 11.10: the fog between the camera and the surface (not on the view model); blended materials get the same, which the blend weights by alpha
    if (scene->fogInfo.x != 0 && (draw->flags & 2u) == 0) {
        const float4 fog = fogAtPosition(scene, fogVolume, iblSampler, input.worldPosition);
        if ((pc.viewFlags & VIEW_FLAG_FOG_DEBUG) != 0) {
            return float4(heatColor(1.0 - fog.a), 1.0);
        }
        lit = lit * fog.a + fog.rgb;
    } else if ((pc.viewFlags & VIEW_FLAG_FOG_DEBUG) != 0) {
        return float4(0.05, 0.05, 0.05, 1.0);
    }
    return float4(lit, alpha);
}

[shader("fragment")]
float4 fsMain(VsOut input, bool isFront : SV_IsFrontFace) : SV_Target {
    return shade(input, isFront, true);
}

[earlydepthstencil]
[shader("fragment")]
float4 fsMainEqual(VsOut input, bool isFront : SV_IsFrontFace) : SV_Target {
    return shade(input, isFront, false);
}
