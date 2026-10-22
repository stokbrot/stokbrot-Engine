// The CPU side of the cascaded shadow maps (Task 5.5): splits, fit, and the texel snap that stops the shimmer. No GPU needed.
#include "stok/render/camera.hpp"
#include "stok/render/shadow_cascades.hpp"

#include <doctest/doctest.h>

#include <glm/glm.hpp>
#include <glm/gtc/type_ptr.hpp>

#include <cmath>
#include <string>

namespace {

using namespace stok;

ShadowCascadeInput makeInput(const glm::vec3 &position, const glm::vec3 &target, float far = 200.0f) {
    Camera camera;
    camera.position = position;
    camera.target = target;
    camera.fovY = glm::radians(60.0f);
    camera.nearPlane = 0.1f;
    camera.farPlane = far;
    ShadowCascadeInput input;
    const glm::mat4 viewProjection = cameraViewProjection(camera, 16.0f / 9.0f);
    std::copy(glm::value_ptr(viewProjection), glm::value_ptr(viewProjection) + 16, input.viewProjection);
    input.cameraPosition[0] = position.x;
    input.cameraPosition[1] = position.y;
    input.cameraPosition[2] = position.z;
    input.lightDirection[0] = 0.4f;
    input.lightDirection[1] = -0.8f;
    input.lightDirection[2] = -0.3f;
    return input;
}

glm::vec3 project(const float matrix[16], const glm::vec3 &p) {
    const glm::vec4 clip = glm::make_mat4(matrix) * glm::vec4(p, 1.0f);
    return glm::vec3(clip) / clip.w;
}

} // namespace

TEST_CASE("ShadowCascades: the splits grow, the last one ends at the shadow distance") {
    ShadowCascadeInput input = makeInput({0, 2, 8}, {0, 1, 0});
    input.distance = 80.0f;
    ShadowCascades cascades;
    std::string error;
    REQUIRE_MESSAGE(computeShadowCascades(input, &cascades, &error), error);
    REQUIRE(cascades.count == 4);
    CHECK(cascades.splitFar[0] > cascades.nearDepth);
    for (uint32_t i = 1; i < cascades.count; ++i) {
        CHECK(cascades.splitFar[i] > cascades.splitFar[i - 1]);
    }
    CHECK(cascades.splitFar[3] == doctest::Approx(80.0f).epsilon(1e-4));
    CHECK(cascades.cameraForward[2] < -0.9f);
}

TEST_CASE("ShadowCascades: the shadow distance is clamped to the camera's far plane") {
    ShadowCascadeInput input = makeInput({0, 2, 8}, {0, 1, 0}, 50.0f);
    input.distance = 1000.0f;
    ShadowCascades cascades;
    REQUIRE(computeShadowCascades(input, &cascades, nullptr));
    CHECK(cascades.splitFar[3] == doctest::Approx(50.0f).epsilon(1e-3));
}

TEST_CASE("ShadowCascades: every corner of a slice lands inside its own shadow map") {
    ShadowCascadeInput input = makeInput({3, 4, 9}, {0, 0, 0});
    input.distance = 120.0f;
    ShadowCascades cascades;
    REQUIRE(computeShadowCascades(input, &cascades, nullptr));
    const glm::mat4 inverse = glm::inverse(glm::make_mat4(input.viewProjection));
    const glm::vec3 camera(input.cameraPosition[0], input.cameraPosition[1], input.cameraPosition[2]);
    const glm::vec3 forward = glm::make_vec3(cascades.cameraForward);
    float start = cascades.nearDepth;
    for (uint32_t cascade = 0; cascade < cascades.count; ++cascade) {
        for (int k = 0; k < 4; ++k) {
            const float x = (k & 1) != 0 ? 1.0f : -1.0f;
            const float y = (k & 2) != 0 ? 1.0f : -1.0f;
            const glm::vec4 nearPoint = inverse * glm::vec4(x, y, 1.0f, 1.0f);
            const glm::vec4 farPoint = inverse * glm::vec4(x, y, 0.0f, 1.0f);
            const glm::vec3 a = glm::vec3(nearPoint) / nearPoint.w;
            const glm::vec3 b = glm::vec3(farPoint) / farPoint.w;
            for (const float depth : {start, cascades.splitFar[cascade]}) {
                const float t = (depth - glm::dot(a - camera, forward)) / (glm::dot(b - camera, forward) - glm::dot(a - camera, forward));
                const glm::vec3 clip = project(cascades.viewProjection[cascade], glm::mix(a, b, t));
                CHECK(clip.x >= -1.0f);
                CHECK(clip.x <= 1.0f);
                CHECK(clip.y >= -1.0f);
                CHECK(clip.y <= 1.0f);
                CHECK(clip.z >= 0.0f);
                CHECK(clip.z <= 1.0f);
            }
        }
        start = cascades.splitFar[cascade];
    }
}

TEST_CASE("ShadowCascades: a caster between the light and a slice has a depth below the slice's") {
    ShadowCascadeInput input = makeInput({0, 2, 8}, {0, 1, 0});
    ShadowCascades cascades;
    REQUIRE(computeShadowCascades(input, &cascades, nullptr));
    const glm::vec3 point(0.0f, 0.0f, 0.0f);
    const glm::vec3 towardsLight = -glm::normalize(glm::make_vec3(input.lightDirection));
    const float here = project(cascades.viewProjection[0], point).z;
    const float above = project(cascades.viewProjection[0], point + towardsLight * 10.0f).z;
    CHECK(above < here);
    CHECK(here - above == doctest::Approx(10.0f / cascades.depthRange[0]).epsilon(1e-3));
}

TEST_CASE("ShadowCascades: with the snap a camera move shifts the shadow map by whole texels only") {
    ShadowCascadeInput base = makeInput({0, 2, 8}, {0, 1, 0});
    ShadowCascades first;
    REQUIRE(computeShadowCascades(base, &first, nullptr));
    const glm::vec3 point(1.3f, 0.2f, -2.1f);
    // move the camera by amounts that are far below a texel and by ones that are not: the fraction of the texel position must not change
    for (const float shift : {0.001f, 0.0137f, 0.31f, 1.7f}) {
        ShadowCascadeInput moved = makeInput({shift * 0.6f, 2, 8 - shift}, {shift * 0.6f, 1, -shift}, 200.0f);
        ShadowCascades second;
        REQUIRE(computeShadowCascades(moved, &second, nullptr));
        for (uint32_t cascade = 0; cascade < 4; ++cascade) {
            CHECK(second.texelWorld[cascade] == doctest::Approx(first.texelWorld[cascade]));
            const glm::vec3 a = project(first.viewProjection[cascade], point);
            const glm::vec3 b = project(second.viewProjection[cascade], point);
            const float size = static_cast<float>(base.mapSize);
            const float ux = (a.x * 0.5f + 0.5f) * size;
            const float vx = (b.x * 0.5f + 0.5f) * size;
            const float uy = (a.y * 0.5f + 0.5f) * size;
            const float vy = (b.y * 0.5f + 0.5f) * size;
            const float dx = vx - ux;
            const float dy = vy - uy;
            // the moved camera looks slightly differently, which changes the radius only if it crosses a 1/16 m step; same size means whole texels
            CHECK(std::abs(dx - std::round(dx)) < 0.02f);
            CHECK(std::abs(dy - std::round(dy)) < 0.02f);
        }
    }
}

TEST_CASE("ShadowCascades: without the snap the same move shifts the map by fractions of a texel") {
    ShadowCascadeInput base = makeInput({0, 2, 8}, {0, 1, 0});
    base.stabilize = false;
    ShadowCascadeInput moved = makeInput({0.0137f * 0.6f, 2, 8 - 0.0137f}, {0.0137f * 0.6f, 1, -0.0137f});
    moved.stabilize = false;
    ShadowCascades first, second;
    REQUIRE(computeShadowCascades(base, &first, nullptr));
    REQUIRE(computeShadowCascades(moved, &second, nullptr));
    const glm::vec3 point(1.3f, 0.2f, -2.1f);
    float worst = 0.0f;
    for (uint32_t cascade = 0; cascade < 4; ++cascade) {
        const float dx = (project(second.viewProjection[cascade], point).x - project(first.viewProjection[cascade], point).x) * 0.5f * static_cast<float>(base.mapSize);
        worst = std::max(worst, std::abs(dx - std::round(dx)));
    }
    CHECK(worst > 0.05f);
}

TEST_CASE("ShadowCascades: a bad input is refused with a message") {
    ShadowCascades cascades;
    std::string error;
    ShadowCascadeInput input = makeInput({0, 2, 8}, {0, 1, 0});
    input.lightDirection[0] = input.lightDirection[1] = input.lightDirection[2] = 0.0f;
    CHECK_FALSE(computeShadowCascades(input, &cascades, &error));
    CHECK(error.find("light direction") != std::string::npos);

    input = makeInput({0, 2, 8}, {0, 1, 0});
    input.cascadeCount = 5;
    CHECK_FALSE(computeShadowCascades(input, &cascades, &error));
    CHECK(error.find("cascades") != std::string::npos);

    input = makeInput({0, 2, 8}, {0, 1, 0});
    input.mapSize = 8;
    CHECK_FALSE(computeShadowCascades(input, &cascades, &error));
    CHECK(error.find("map size") != std::string::npos);

    input = makeInput({0, 2, 8}, {0, 1, 0});
    input.distance = 0.01f;
    CHECK_FALSE(computeShadowCascades(input, &cascades, &error));
    CHECK(error.find("distance") != std::string::npos);

    input = makeInput({0, 2, 8}, {0, 1, 0});
    for (float &value : input.viewProjection) {
        value = 0.0f;
    }
    CHECK_FALSE(computeShadowCascades(input, &cascades, &error));
    CHECK(error.find("inverted") != std::string::npos);
}
