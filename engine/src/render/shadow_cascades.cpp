#include "stok/render/shadow_cascades.hpp"

#include <glm/glm.hpp>
#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <cmath>
#include <format>

namespace stok {

namespace {

bool fail(std::string *error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
    return false;
}

} // namespace

bool computeShadowCascades(const ShadowCascadeInput &input, ShadowCascades *out, std::string *error) {
    if (input.cascadeCount == 0 || input.cascadeCount > MAX_SHADOW_CASCADES) {
        return fail(error, std::format("shadow cascades: {} cascades requested, 1..{} are supported", input.cascadeCount, MAX_SHADOW_CASCADES));
    }
    if (input.mapSize < 64 || input.mapSize > 16384) {
        return fail(error, std::format("shadow cascades: a map size of {} texels is outside 64..16384", input.mapSize));
    }
    glm::vec3 light(input.lightDirection[0], input.lightDirection[1], input.lightDirection[2]);
    if (!(glm::dot(light, light) > 1e-12f)) {
        return fail(error, "shadow cascades: the light direction is zero or not finite");
    }
    light = glm::normalize(light);

    const glm::mat4 viewProjection = glm::make_mat4(input.viewProjection);
    const float determinant = glm::determinant(viewProjection);
    if (!std::isfinite(determinant) || std::abs(determinant) < 1e-30f) {
        return fail(error, "shadow cascades: the camera matrix cannot be inverted");
    }
    const glm::mat4 inverse = glm::inverse(viewProjection);
    const glm::vec3 camera(input.cameraPosition[0], input.cameraPosition[1], input.cameraPosition[2]);

    // the eight corners of the camera frustum: reversed-Z, so the near plane is NDC depth 1 and the far plane 0
    glm::vec3 nearCorner[4];
    glm::vec3 farCorner[4];
    for (int k = 0; k < 4; ++k) {
        const float x = (k & 1) != 0 ? 1.0f : -1.0f;
        const float y = (k & 2) != 0 ? 1.0f : -1.0f;
        const glm::vec4 nearPoint = inverse * glm::vec4(x, y, 1.0f, 1.0f);
        const glm::vec4 farPoint = inverse * glm::vec4(x, y, 0.0f, 1.0f);
        if (!(std::abs(nearPoint.w) > 1e-20f) || !(std::abs(farPoint.w) > 1e-20f)) {
            return fail(error, "shadow cascades: the camera matrix is not a perspective projection");
        }
        nearCorner[k] = glm::vec3(nearPoint) / nearPoint.w;
        farCorner[k] = glm::vec3(farPoint) / farPoint.w;
    }
    const glm::vec3 nearCenter = (nearCorner[0] + nearCorner[1] + nearCorner[2] + nearCorner[3]) * 0.25f;
    const glm::vec3 farCenter = (farCorner[0] + farCorner[1] + farCorner[2] + farCorner[3]) * 0.25f;
    glm::vec3 forward = farCenter - nearCenter;
    if (!(glm::dot(forward, forward) > 1e-20f)) {
        return fail(error, "shadow cascades: the camera frustum has no depth");
    }
    forward = glm::normalize(forward);
    const auto depthOf = [&](const glm::vec3 &p) { return glm::dot(p - camera, forward); };
    const float nearDepth = depthOf(nearCenter);
    const float farDepth = depthOf(farCenter);
    const float shadowFar = std::min(farDepth, input.distance);
    if (!(shadowFar > nearDepth)) {
        return fail(error, std::format("shadow cascades: the shadow distance {} is not beyond the camera's near plane ({})", input.distance, nearDepth));
    }

    // the light's frame: it looks down its own -Z, which is the way the light travels
    const glm::vec3 viewZ = -light;
    const glm::vec3 up = std::abs(light.y) > 0.99f ? glm::vec3(0.0f, 0.0f, 1.0f) : glm::vec3(0.0f, 1.0f, 0.0f);
    const glm::vec3 viewX = glm::normalize(glm::cross(up, viewZ));
    const glm::vec3 viewY = glm::cross(viewZ, viewX);

    *out = {};
    out->count = input.cascadeCount;
    out->nearDepth = nearDepth;
    std::copy(&forward[0], &forward[0] + 3, out->cameraForward);

    const float lambda = std::clamp(input.splitLambda, 0.0f, 1.0f);
    const float ratio = shadowFar / std::max(nearDepth, 1e-4f);
    float sliceStart = nearDepth;
    for (uint32_t cascade = 0; cascade < input.cascadeCount; ++cascade) {
        const float fraction = static_cast<float>(cascade + 1) / static_cast<float>(input.cascadeCount);
        const float logarithmic = std::max(nearDepth, 1e-4f) * std::pow(ratio, fraction);
        const float linear = nearDepth + (shadowFar - nearDepth) * fraction;
        const float sliceEnd = cascade + 1 == input.cascadeCount ? shadowFar : lambda * logarithmic + (1.0f - lambda) * linear;
        out->splitFar[cascade] = sliceEnd;

        // the slice: the part of the four frustum edges between the two depths
        glm::vec3 corners[8];
        glm::vec3 centre(0.0f);
        for (int k = 0; k < 4; ++k) {
            const float depthNear = depthOf(nearCorner[k]);
            const float depthFar = depthOf(farCorner[k]);
            const float span = depthFar - depthNear;
            const float t0 = (sliceStart - depthNear) / span;
            const float t1 = (sliceEnd - depthNear) / span;
            corners[k] = glm::mix(nearCorner[k], farCorner[k], t0);
            corners[4 + k] = glm::mix(nearCorner[k], farCorner[k], t1);
        }
        for (const glm::vec3 &corner : corners) {
            centre += corner * 0.125f;
        }
        float radius = 0.0f;
        for (const glm::vec3 &corner : corners) {
            radius = std::max(radius, glm::length(corner - centre));
        }
        radius = std::ceil(radius * 16.0f) / 16.0f; // a constant size while the camera turns (a sphere), without the noise of the last bits
        // two texels of room on each side: the snap moves the box by up to half a texel, and the filter reads a few texels past an edge
        const float size = static_cast<float>(input.mapSize);
        const float half = radius * size / (size - 4.0f);
        const float texel = 2.0f * half / size;

        float centreX = glm::dot(viewX, centre);
        float centreY = glm::dot(viewY, centre);
        if (input.stabilize) {
            centreX = std::round(centreX / texel) * texel;
            centreY = std::round(centreY / texel) * texel;
        }
        const float centreZ = glm::dot(viewZ, centre);
        const float front = centreZ + radius + input.casterMargin; // towards the light
        const float back = centreZ - radius;
        const float range = front - back;

        // clip.xy = (light-space xy - centre) / half, clip.z = (front - light-space z) / range, column-major
        glm::mat4 matrix(0.0f);
        matrix[0][0] = viewX.x / half;
        matrix[1][0] = viewX.y / half;
        matrix[2][0] = viewX.z / half;
        matrix[3][0] = -centreX / half;
        matrix[0][1] = viewY.x / half;
        matrix[1][1] = viewY.y / half;
        matrix[2][1] = viewY.z / half;
        matrix[3][1] = -centreY / half;
        matrix[0][2] = -viewZ.x / range;
        matrix[1][2] = -viewZ.y / range;
        matrix[2][2] = -viewZ.z / range;
        matrix[3][2] = front / range;
        matrix[3][3] = 1.0f;
        std::copy(glm::value_ptr(matrix), glm::value_ptr(matrix) + 16, out->viewProjection[cascade]);
        out->texelWorld[cascade] = texel;
        out->depthRange[cascade] = range;
        sliceStart = sliceEnd;
    }
    return true;
}

} // namespace stok
