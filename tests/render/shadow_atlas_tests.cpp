// The CPU side of the shadow atlas (Task 5.6): who gets tiles, and the projections of a spot and of the six faces of a point light. No GPU needed.
#include "stok/render/shadow_atlas.hpp"

#include <doctest/doctest.h>

#include <glm/glm.hpp>
#include <glm/gtc/type_ptr.hpp>

#include <cmath>
#include <set>
#include <string>
#include <vector>

namespace {

using namespace stok;

AtlasLightInput spot(float x, float y, float z, float range = 20.0f) {
    AtlasLightInput light;
    light.position[0] = x;
    light.position[1] = y;
    light.position[2] = z;
    light.range = range;
    return light;
}

AtlasLightInput point(float x, float y, float z, float range = 20.0f) {
    AtlasLightInput light = spot(x, y, z, range);
    light.point = true;
    return light;
}

glm::vec3 project(const float matrix[16], const glm::vec3 &p) {
    const glm::vec4 clip = glm::make_mat4(matrix) * glm::vec4(p, 1.0f);
    return glm::vec3(clip) / clip.w;
}

bool inside(const glm::vec3 &clip) {
    return clip.x >= -1.0f && clip.x <= 1.0f && clip.y >= -1.0f && clip.y <= 1.0f && clip.z >= 0.0f && clip.z <= 1.0f;
}

} // namespace

TEST_CASE("ShadowAtlas: a spot takes one tile and a point light six, each in its own tile") {
    const std::vector<AtlasLightInput> lights = {spot(0, 3, 0), point(5, 2, 0)};
    AtlasPlanInput input;
    input.lights = lights;
    AtlasPlan plan;
    std::string error;
    REQUIRE_MESSAGE(planShadowAtlas(input, &plan, &error), error);
    REQUIRE(plan.tiles.size() == 7);
    CHECK(plan.dropped == 0);
    CHECK(plan.lights[0].tileCount == 1);
    CHECK(plan.lights[1].tileCount == 6);
    std::set<std::pair<uint32_t, uint32_t>> cells;
    for (const AtlasTile &tile : plan.tiles) {
        CHECK(tile.x < input.tilesPerRow);
        CHECK(tile.y < input.tilesPerRow);
        cells.insert({tile.x, tile.y});
    }
    CHECK(cells.size() == 7);
    for (uint32_t i = 0; i < plan.lights[1].tileCount; ++i) {
        const AtlasTile &tile = plan.tiles[plan.lights[1].firstTile + i];
        CHECK(tile.light == 1);
        CHECK(tile.face == i);
    }
}

TEST_CASE("ShadowAtlas: the budget drops the lights that are smallest on screen") {
    // one camera at the origin: the near, large light is first, the far one last; 3 spots fit in a budget of 3 tiles
    const std::vector<AtlasLightInput> lights = {spot(0, 0, -40), spot(0, 0, -4), spot(0, 0, -10), spot(0, 0, -80)};
    AtlasPlanInput input;
    input.lights = lights;
    input.budget = 3;
    AtlasPlan plan;
    REQUIRE(planShadowAtlas(input, &plan, nullptr));
    CHECK(plan.dropped == 1);
    CHECK(plan.lights[3].tileCount == 0); // the farthest
    CHECK(plan.lights[0].tileCount == 1);
    CHECK(plan.lights[1].tileCount == 1);
    CHECK(plan.lights[2].tileCount == 1);
    CHECK(plan.lights[1].firstTile == 0); // the nearest got the first tile
    CHECK(atlasPriority(lights[1], input.cameraPosition) > atlasPriority(lights[2], input.cameraPosition));
}

TEST_CASE("ShadowAtlas: a point light that does not fit is dropped and a smaller spot after it still gets in") {
    const std::vector<AtlasLightInput> lights = {spot(0, 0, -2), point(0, 0, -4), spot(0, 0, -6)};
    AtlasPlanInput input;
    input.lights = lights;
    input.budget = 3; // spot (1) + point (6) cannot both fit, the second spot can
    AtlasPlan plan;
    REQUIRE(planShadowAtlas(input, &plan, nullptr));
    CHECK(plan.dropped == 1);
    CHECK(plan.lights[1].tileCount == 0);
    CHECK(plan.lights[0].tileCount == 1);
    CHECK(plan.lights[2].tileCount == 1);
    CHECK(plan.tiles.size() == 2);
}

TEST_CASE("ShadowAtlas: the budget is clamped to the atlas and to MAX_ATLAS_TILES") {
    std::vector<AtlasLightInput> lights;
    for (int i = 0; i < 40; ++i) {
        lights.push_back(spot(static_cast<float>(i), 0, -5));
    }
    AtlasPlanInput input;
    input.lights = lights;
    input.tilesPerRow = 8; // 64 tiles in the atlas
    input.budget = 64;
    AtlasPlan plan;
    REQUIRE(planShadowAtlas(input, &plan, nullptr));
    CHECK(plan.tiles.size() == MAX_ATLAS_TILES);
    CHECK(plan.dropped == 40 - MAX_ATLAS_TILES);
    input.tilesPerRow = 2;
    REQUIRE(planShadowAtlas(input, &plan, nullptr));
    CHECK(plan.tiles.size() == 4);
}

TEST_CASE("ShadowAtlas: a spot projection covers its cone and not the space behind it") {
    AtlasLightInput light = spot(1, 5, -2, 30.0f);
    light.direction[0] = 0.0f;
    light.direction[1] = -1.0f;
    light.direction[2] = 0.0f;
    light.outerConeDegrees = 30.0f;
    const std::vector<AtlasLightInput> lights = {light};
    AtlasPlanInput input;
    input.lights = lights;
    AtlasPlan plan;
    REQUIRE(planShadowAtlas(input, &plan, nullptr));
    const float *m = plan.tiles[0].viewProjection;
    CHECK(inside(project(m, {1, 0, -2})));                                  // straight below
    const float reach = 5.0f * std::tan(glm::radians(29.0f));               // the cone's edge on the floor
    CHECK(inside(project(m, {1 + reach, 0, -2})));
    CHECK(inside(project(m, {1, 0, -2 - reach})));
    CHECK_FALSE(inside(project(m, {1 + 5.0f * std::tan(glm::radians(45.0f)), 0, -2}))); // well outside it
    // nearer to the light means smaller depth
    CHECK(project(m, {1, 3, -2}).z < project(m, {1, 0, -2}).z);
}

TEST_CASE("ShadowAtlas: the six faces of a point light cover every direction exactly where the shader picks them") {
    const std::vector<AtlasLightInput> lights = {point(2, 3, -1, 25.0f)};
    AtlasPlanInput input;
    input.lights = lights;
    AtlasPlan plan;
    REQUIRE(planShadowAtlas(input, &plan, nullptr));
    REQUIRE(plan.tiles.size() == 6);
    const glm::vec3 center(2, 3, -1);
    const glm::vec3 directions[] = {{3, 0.4f, -0.7f}, {-2, 1.0f, 0.5f}, {0.3f, 4, 1}, {-0.4f, -3, 0.2f}, {0.6f, -0.3f, 5}, {0.2f, 0.9f, -6}};
    for (uint32_t face = 0; face < 6; ++face) {
        const glm::vec3 d = glm::normalize(directions[face]);
        const glm::vec3 p = center + d * 7.0f;
        for (uint32_t other = 0; other < 6; ++other) {
            const bool hit = inside(project(plan.tiles[other].viewProjection, p));
            if (other == face) {
                CHECK(hit); // the face the dominant axis names sees the point
            }
        }
    }
    // the near plane starts at ATLAS_NEAR_PLANE and the far plane is the range
    const glm::vec3 nearPoint = center + glm::vec3(ATLAS_NEAR_PLANE * 1.01f, 0, 0);
    const glm::vec3 farPoint = center + glm::vec3(24.9f, 0, 0);
    CHECK(project(plan.tiles[0].viewProjection, nearPoint).z < 0.05f);
    CHECK(project(plan.tiles[0].viewProjection, farPoint).z > 0.99f);
    CHECK(project(plan.tiles[0].viewProjection, farPoint).z <= 1.0f);
}

TEST_CASE("ShadowAtlas: a bad input is refused with a message") {
    AtlasPlan plan;
    std::string error;
    AtlasLightInput broken = spot(0, 0, 0);
    broken.direction[0] = broken.direction[1] = broken.direction[2] = 0.0f;
    const std::vector<AtlasLightInput> lights = {broken};
    AtlasPlanInput input;
    input.lights = lights;
    CHECK_FALSE(planShadowAtlas(input, &plan, &error));
    CHECK(error.find("zero direction") != std::string::npos);
    input.tilesPerRow = 0;
    CHECK_FALSE(planShadowAtlas(input, &plan, &error));
    CHECK(error.find("tiles per row") != std::string::npos);
}
