// The glTF metallic-roughness BRDF (Cook-Torrance with GGX, Task 5.2). tests/render/pbr_tests.cpp repeats these formulas on the CPU and
// compares them with what the GPU drew, so a change here needs the same change there.
//
//   alpha = roughness^2 (clamped to MIN_ALPHA so a perfectly smooth surface still has a highlight of finite size)
//   D = alpha^2 / (pi * (NdotH^2 * (alpha^2 - 1) + 1)^2)                           GGX / Trowbridge-Reitz
//   V = 0.5 / (NdotL * sqrt(NdotV^2 * (1 - alpha^2) + alpha^2) + NdotV * sqrt(NdotL^2 * (1 - alpha^2) + alpha^2))
//                                                                                    height-correlated Smith visibility, = G / (4 NdotL NdotV)
//   F = F0 + (1 - F0) * (1 - VdotH)^5                                              Schlick; F0 = mix(0.04, baseColor, metallic)
//   brdf = (1 - F) * (1 - metallic) * baseColor / pi + F * D * V                  Lambert diffuse + specular

static const float PI = 3.14159265358979;
static const float MIN_ALPHA = 0.002;

float3 fresnelSchlick(float3 f0, float vDotH) {
    return f0 + (float3(1.0, 1.0, 1.0) - f0) * pow(1.0 - saturate(vDotH), 5.0);
}

float distributionGgx(float nDotH, float alpha) {
    const float a2 = alpha * alpha;
    const float d = nDotH * nDotH * (a2 - 1.0) + 1.0;
    return a2 / (PI * d * d);
}

float visibilitySmithGgx(float nDotL, float nDotV, float alpha) {
    const float a2 = alpha * alpha;
    const float gv = nDotL * sqrt(nDotV * nDotV * (1.0 - a2) + a2);
    const float gl = nDotV * sqrt(nDotL * nDotL * (1.0 - a2) + a2);
    return 0.5 / max(gv + gl, 1e-5);
}

// The reflected radiance factor of one light direction: multiply by the light's radiance and NdotL.
float3 evaluateBrdf(float3 n, float3 v, float3 l, float3 baseColor, float metallic, float roughness) {
    const float3 h = normalize(v + l);
    const float nDotL = saturate(dot(n, l));
    const float nDotV = max(dot(n, v), 1e-4);
    const float nDotH = saturate(dot(n, h));
    const float vDotH = saturate(dot(v, h));
    const float alpha = max(roughness * roughness, MIN_ALPHA);
    const float3 f0 = lerp(float3(0.04, 0.04, 0.04), baseColor, metallic);
    const float3 f = fresnelSchlick(f0, vDotH);
    const float3 diffuse = (float3(1.0, 1.0, 1.0) - f) * (1.0 - metallic) * baseColor / PI;
    const float3 specular = f * (distributionGgx(nDotH, alpha) * visibilitySmithGgx(nDotL, nDotV, alpha));
    return diffuse + specular;
}

// Distance and cone falloff of a punctual light (glTF KHR_lights_punctual): the inverse square law with a smooth window at `range`.
float rangeWindow(float distanceSquared, float range) {
    if (range <= 0.0) {
        return 1.0;
    }
    const float ratio = distanceSquared / (range * range);
    const float window = saturate(1.0 - ratio * ratio);
    return window * window;
}
