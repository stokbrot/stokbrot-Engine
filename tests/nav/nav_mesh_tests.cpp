// The navigation mesh (Task 7.10): paths exist or do not in small test levels. No GPU, no window.
#include "stok/core/frame_stats.hpp"
#include "stok/nav/nav_mesh.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

using namespace stok;
using glm::vec3;

constexpr float TOP = 0.0f; // the floors of the test levels have their walking surface at y = 0

std::unique_ptr<NavMesh> build(const NavGeometry &geometry, NavMeshConfig config = {}) {
    std::string error;
    auto mesh = NavMesh::build(geometry, config, &error);
    REQUIRE_MESSAGE(mesh != nullptr, error);
    return mesh;
}

// A 20 x 20 m floor (top at y = 0)
void floor(NavGeometry &g, float half = 10.0f) {
    g.addBox({-half, -0.5f, -half}, {half, TOP, half});
}

// A wall (3 m high) from (x0, z0) to (x1, z1), axis aligned and 0.3 m thick
void wall(NavGeometry &g, float x0, float z0, float x1, float z1, float height = 3.0f) {
    g.addBox({std::min(x0, x1) - 0.15f, TOP, std::min(z0, z1) - 0.15f}, {std::max(x0, x1) + 0.15f, height, std::max(z0, z1) + 0.15f});
}

float planarLength(const std::vector<vec3> &points) {
    float length = 0.0f;
    for (size_t i = 1; i < points.size(); ++i) {
        const vec3 d = points[i] - points[i - 1];
        length += std::sqrt(d.x * d.x + d.z * d.z);
    }
    return length;
}

} // namespace

TEST_CASE("Nav: an open floor gives a straight path of the right length") {
    NavGeometry g;
    floor(g);
    auto mesh = build(g);
    const NavPath path = mesh->findPath({-8.0f, 0.0f, -7.0f}, {7.0f, 0.0f, 6.0f});
    REQUIRE(path.found());
    CHECK(path.status == NavPathStatus::Found);
    CHECK(path.points.size() == 2);
    CHECK(path.points.front().x == doctest::Approx(-8.0f).epsilon(0.01));
    CHECK(path.points.back().x == doctest::Approx(7.0f).epsilon(0.01));
    CHECK(path.length == doctest::Approx(std::sqrt(15.0f * 15.0f + 13.0f * 13.0f)).epsilon(0.01));
    for (const vec3 &p : path.points) {
        CHECK(std::fabs(p.y - TOP) < 0.25f);
    }
    CHECK(mesh->stats().polygons > 0);
    CHECK(mesh->boundsMin().x < -9.0f);
}

TEST_CASE("Nav: a wall with a gap sends the path through the gap") {
    NavGeometry g;
    floor(g);
    wall(g, -10.0f, 0.0f, -1.5f, 0.0f);
    wall(g, 1.5f, 0.0f, 10.0f, 0.0f);
    auto mesh = build(g);

    const NavPath straightThrough = mesh->findPath({0.0f, 0.0f, -8.0f}, {0.0f, 0.0f, 8.0f});
    REQUIRE(straightThrough.found());
    CHECK(straightThrough.length == doctest::Approx(16.0f).epsilon(0.02));

    const NavPath around = mesh->findPath({-8.0f, 0.0f, -8.0f}, {-8.0f, 0.0f, 8.0f});
    REQUIRE(around.found());
    // the straight line is 16 m and runs through the wall; through the gap (edges at x = -1.5 and 1.5, shrunk by the 0.4 m radius) it is about 21 m
    CHECK(around.length > 20.0f);
    CHECK(around.length < 23.0f);
    // some corner of the path lies in the gap, none inside the wall
    bool inGap = false;
    for (const vec3 &p : around.points) {
        if (std::fabs(p.z) < 0.6f) {
            inGap = inGap || std::fabs(p.x) < 1.5f;
            CHECK(std::fabs(p.x) < 1.5f);
        }
    }
    CHECK(inGap);
}

TEST_CASE("Nav: a sealed room is not reachable and the partial path leads to its wall") {
    NavGeometry g;
    floor(g);
    // a 6 x 6 m cage in the middle without a door
    wall(g, -3.0f, -3.0f, 3.0f, -3.0f);
    wall(g, -3.0f, 3.0f, 3.0f, 3.0f);
    wall(g, -3.0f, -3.0f, -3.0f, 3.0f);
    wall(g, 3.0f, -3.0f, 3.0f, 3.0f);
    auto mesh = build(g);

    const NavPath inside = mesh->findPath({-8.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f});
    CHECK_FALSE(inside.found());
    CHECK(inside.status == NavPathStatus::Partial);
    REQUIRE(inside.points.size() >= 2);
    CHECK(inside.points.back().x < -3.0f); // it stops at the wall on the start's side
    CHECK(inside.points.back().x > -4.5f);

    // inside to inside is fine, and outside to outside goes around
    CHECK(mesh->findPath({-1.0f, 0.0f, -1.0f}, {2.0f, 0.0f, 2.0f}).found());
    const NavPath around = mesh->findPath({-8.0f, 0.0f, 0.0f}, {8.0f, 0.0f, 0.0f});
    REQUIRE(around.found());
    CHECK(around.length > 16.5f);
    CHECK(mesh->stats().pathsPartial == 1);
}

TEST_CASE("Nav: a chasm blocks the path until a bridge crosses it") {
    auto level = [](bool bridge, float bridgeWidth) {
        NavGeometry g;
        g.addBox({-10.0f, -0.5f, -10.0f}, {10.0f, TOP, -3.0f}); // south bank
        g.addBox({-10.0f, -0.5f, 3.0f}, {10.0f, TOP, 10.0f});   // north bank
        if (bridge) {
            g.addBox({-bridgeWidth / 2.0f, -0.5f, -3.0f}, {bridgeWidth / 2.0f, TOP, 3.0f});
        }
        return g;
    };
    {
        auto mesh = build(level(false, 0.0f));
        const NavPath path = mesh->findPath({0.0f, 0.0f, -8.0f}, {0.0f, 0.0f, 8.0f});
        CHECK_FALSE(path.found());
        CHECK(path.status == NavPathStatus::Partial);
        CHECK(path.points.back().z < -2.5f); // stops at the edge (a radius short of it)
    }
    {
        auto mesh = build(level(true, 2.0f));
        const NavPath path = mesh->findPath({-6.0f, 0.0f, -8.0f}, {6.0f, 0.0f, 8.0f});
        REQUIRE(path.found());
        for (const vec3 &p : path.points) {
            if (std::fabs(p.z) < 2.0f) {
                CHECK(std::fabs(p.x) < 1.0f); // on the bridge
            }
        }
    }
    {
        auto mesh = build(level(true, 0.6f)); // narrower than the agent (0.8 m wide)
        CHECK_FALSE(mesh->findPath({0.0f, 0.0f, -8.0f}, {0.0f, 0.0f, 8.0f}).found());
    }
}

TEST_CASE("Nav: steps up to the climb height are walked, a higher ledge is not") {
    auto level = [](float ledgeHeight) {
        NavGeometry g;
        floor(g);
        g.addBox({-3.0f, TOP, 2.0f}, {3.0f, ledgeHeight, 8.0f}); // a platform with a vertical face towards -Z
        return g;
    };
    {
        auto mesh = build(level(0.3f)); // climb 0.4
        const NavPath path = mesh->findPath({0.0f, 0.0f, -5.0f}, {0.0f, 0.3f, 6.0f});
        REQUIRE(path.found());
        CHECK(path.points.back().y == doctest::Approx(0.3f).epsilon(0.2));
    }
    {
        auto mesh = build(level(0.9f));
        const NavPath path = mesh->findPath({0.0f, 0.0f, -5.0f}, {0.0f, 0.9f, 6.0f});
        CHECK_FALSE(path.found());
        CHECK(path.status == NavPathStatus::Partial);
        CHECK(path.points.back().y < 0.3f); // it stays on the floor
        // the platform is reachable from its own top, and by walking around it
        CHECK(mesh->findPath({-8.0f, 0.0f, 0.0f}, {8.0f, 0.0f, 9.0f}).found());
        CHECK(mesh->findPath({-1.0f, 0.9f, 4.0f}, {1.0f, 0.9f, 7.0f}).found());
    }
}

TEST_CASE("Nav: stairs and a gentle ramp lead up, a steep ramp does not") {
    {
        NavGeometry g;
        floor(g);
        for (int i = 0; i < 6; ++i) { // 6 steps of 0.3 m rise and 0.6 m run
            g.addBox({-1.5f, TOP, 2.0f + 0.6f * static_cast<float>(i)}, {1.5f, 0.3f * static_cast<float>(i + 1), 2.6f + 0.6f * static_cast<float>(i)});
        }
        g.addBox({-3.0f, TOP, 5.6f}, {3.0f, 1.8f, 9.0f}); // landing
        auto mesh = build(g);
        const NavPath path = mesh->findPath({0.0f, 0.0f, -6.0f}, {0.0f, 1.8f, 8.0f});
        REQUIRE(path.found());
        float highest = -1.0f;
        for (const vec3 &p : path.points) {
            highest = std::max(highest, p.y);
        }
        CHECK(highest == doctest::Approx(1.8f).epsilon(0.1));
        CHECK(path.points.back().y == doctest::Approx(1.8f).epsilon(0.1));
    }
    auto rampLevel = [](float degrees) {
        NavGeometry g;
        floor(g, 20.0f);
        const float run = 8.0f;
        const float rise = run * std::tan(glm::radians(degrees));
        // a 4 m wide ramp from (z = 2, y = 0) up to (z = 2 + run, y = rise), then a landing
        g.addQuad({-2.0f, TOP, 2.0f}, {-2.0f, rise, 2.0f + run}, {2.0f, rise, 2.0f + run}, {2.0f, TOP, 2.0f}); // counter-clockwise seen from above: the normal points up
        g.addBox({-4.0f, TOP, 2.0f + run}, {4.0f, rise, 2.0f + run + 4.0f});
        return std::pair{g, rise};
    };
    {
        auto [g, rise] = rampLevel(25.0f);
        auto mesh = build(g);
        const NavPath path = mesh->findPath({0.0f, 0.0f, -4.0f}, {0.0f, rise, 11.0f});
        CHECK_MESSAGE(path.found(), navPathStatusName(path.status));
    }
    {
        auto [g, rise] = rampLevel(60.0f);
        auto mesh = build(g);
        const NavPath path = mesh->findPath({0.0f, 0.0f, -4.0f}, {0.0f, rise, 11.0f});
        CHECK_FALSE(path.found());
    }
}

TEST_CASE("Nav: low ceilings block the way and high ones do not") {
    auto level = [](float ceilingBottom) {
        NavGeometry g;
        floor(g);
        // a slab over a corridor, spanning the whole floor width so there is no way around it
        g.addBox({-10.0f, ceilingBottom, -1.0f}, {10.0f, ceilingBottom + 0.3f, 1.0f});
        return g;
    };
    {
        auto mesh = build(level(1.2f)); // agent is 1.8 m tall
        CHECK_FALSE(mesh->findPath({0.0f, 0.0f, -6.0f}, {0.0f, 0.0f, 6.0f}).found());
    }
    {
        auto mesh = build(level(2.4f));
        CHECK(mesh->findPath({0.0f, 0.0f, -6.0f}, {0.0f, 0.0f, 6.0f}).found());
    }
}

TEST_CASE("Nav: a narrow doorway lets a thin agent through and stops a wide one") {
    auto level = [](float gap) {
        NavGeometry g;
        floor(g);
        wall(g, -10.0f, 0.0f, -gap / 2.0f, 0.0f);
        wall(g, gap / 2.0f, 0.0f, 10.0f, 0.0f);
        return g;
    };
    // the walls are 0.3 m thick, so the clear gap is `gap` minus nothing (the boxes start at the ends); the agent needs 2 * radius
    NavMeshConfig thin;
    thin.agentRadius = 0.2f;
    thin.cellSize = 0.1f;
    NavMeshConfig wide;
    wide.agentRadius = 0.8f;
    wide.cellSize = 0.2f;
    CHECK(build(level(1.3f), thin)->findPath({0.0f, 0.0f, -6.0f}, {0.0f, 0.0f, 6.0f}).found());
    CHECK_FALSE(build(level(1.3f), wide)->findPath({0.0f, 0.0f, -6.0f}, {0.0f, 0.0f, 6.0f}).found());
    CHECK(build(level(3.0f), wide)->findPath({0.0f, 0.0f, -6.0f}, {0.0f, 0.0f, 6.0f}).found());
}

TEST_CASE("Nav: points off the mesh are reported as such and snapping uses the search extents") {
    NavGeometry g;
    floor(g);
    wall(g, -10.0f, 0.0f, 10.0f, 0.0f); // a full wall: two separate halves
    auto mesh = build(g);

    CHECK(mesh->findPath({0.0f, 20.0f, -5.0f}, {0.0f, 0.0f, 5.0f}).status == NavPathStatus::StartOffMesh); // 20 m in the air
    CHECK(mesh->findPath({0.0f, 0.0f, -5.0f}, {50.0f, 0.0f, 5.0f}).status == NavPathStatus::EndOffMesh);   // outside the level
    CHECK(mesh->findPath({0.0f, 0.0f, -5.0f}, {0.0f, 0.0f, 5.0f}).status == NavPathStatus::Partial);        // the other half
    // a point a little above the floor snaps down within the default extents; with tiny extents it does not
    const std::optional<vec3> snapped = mesh->nearestPoint({2.0f, 1.2f, -4.0f});
    REQUIRE(snapped.has_value());
    CHECK(std::fabs(snapped->y) < 0.25f);
    CHECK(std::fabs(snapped->x - 2.0f) < 0.01f);
    CHECK_FALSE(mesh->nearestPoint({2.0f, 1.2f, -4.0f}, {0.5f, 0.2f, 0.5f}).has_value());
    NavQuery tiny;
    tiny.searchExtents = {0.5f, 0.2f, 0.5f};
    CHECK(mesh->findPath({0.0f, 1.2f, -5.0f}, {0.0f, 0.0f, -2.0f}, tiny).status == NavPathStatus::StartOffMesh);
    const NavStats s = mesh->stats();
    CHECK(s.pathQueries == 4);
    CHECK(s.pathsFailed == 3);
    CHECK(s.pathsPartial == 1);
    CHECK(s.pointQueries == 2);
}

TEST_CASE("Nav: a ray along the mesh stops at a wall and passes in the open") {
    NavGeometry g;
    floor(g);
    wall(g, -3.0f, 0.0f, 3.0f, 0.0f);
    auto mesh = build(g);
    const NavRayHit open = mesh->raycast({-8.0f, 0.0f, -5.0f}, {8.0f, 0.0f, -5.0f});
    CHECK_FALSE(open.blocked);
    CHECK(open.distance == doctest::Approx(16.0f).epsilon(0.01));
    const NavRayHit blocked = mesh->raycast({0.0f, 0.0f, -6.0f}, {0.0f, 0.0f, 6.0f});
    REQUIRE(blocked.blocked);
    CHECK(blocked.point.z < 0.0f); // before the wall (the wall edge and the agent radius)
    CHECK(blocked.point.z > -2.2f);
    CHECK(blocked.distance == doctest::Approx(blocked.point.z + 6.0f).epsilon(0.01));
    CHECK(mesh->raycast({0.0f, 30.0f, -6.0f}, {0.0f, 0.0f, 6.0f}).blocked); // a start off the mesh
    CHECK(mesh->stats().rayQueries == 3);
}

TEST_CASE("Nav: building twice gives the same mesh and the same paths") {
    NavGeometry g;
    floor(g);
    wall(g, -10.0f, 0.0f, -1.5f, 0.0f);
    wall(g, 1.5f, 0.0f, 10.0f, 0.0f);
    auto a = build(g);
    auto b = build(g);
    CHECK(a->stats().polygons == b->stats().polygons);
    CHECK(a->stats().vertices == b->stats().vertices);
    const NavPath pa = a->findPath({-8.0f, 0.0f, -8.0f}, {8.0f, 0.0f, 8.0f});
    const NavPath pb = b->findPath({-8.0f, 0.0f, -8.0f}, {8.0f, 0.0f, 8.0f});
    REQUIRE(pa.found());
    CHECK(pa.points == pb.points);
    CHECK(pa.length == pb.length);
}

TEST_CASE("Nav: bad input is refused with a reason") {
    NavGeometry good;
    floor(good);
    std::string error;
    CHECK(NavMesh::build(NavGeometry{}, {}, &error) == nullptr);
    CHECK(error.find("at least one triangle") != std::string::npos);

    NavGeometry badIndex = good;
    badIndex.indices.back() = 9999;
    CHECK(NavMesh::build(badIndex, {}, &error) == nullptr);
    CHECK(error.find("index") != std::string::npos);

    NavGeometry nan = good;
    nan.vertices[4] = std::nanf("");
    CHECK(NavMesh::build(nan, {}, &error) == nullptr);
    CHECK(error.find("non-finite") != std::string::npos);

    NavMeshConfig cfg;
    cfg.cellSize = 0.0f;
    CHECK(NavMesh::build(good, cfg, &error) == nullptr);
    CHECK(error.find("NavMeshConfig") != std::string::npos);
    cfg = {};
    cfg.agentHeight = 0.1f; // fewer than 3 cell heights
    CHECK(NavMesh::build(good, cfg, &error) == nullptr);
    cfg = {};
    cfg.detailSampleDistance = 0.5f; // 0 or >= 0.9
    CHECK(NavMesh::build(good, cfg, &error) == nullptr);

    NavGeometry huge;
    huge.addBox({-5000.0f, -1.0f, -5000.0f}, {5000.0f, 0.0f, 5000.0f});
    CHECK(NavMesh::build(huge, {}, &error) == nullptr);
    CHECK(error.find("grid") != std::string::npos);

    // a level with nothing to walk on: a vertical wall only
    NavGeometry wallOnly;
    wallOnly.addQuad({0, 0, 0}, {4, 0, 0}, {4, 6, 0.5f}, {0, 6, 0.5f}); // an 85 degree slab
    CHECK(NavMesh::build(wallOnly, {}, &error) == nullptr);
    CHECK(error.find("walkable") != std::string::npos);
}

TEST_CASE("Nav: stats reach the frame stats") {
    NavGeometry g;
    floor(g);
    auto mesh = build(g);
    mesh->findPath({-3.0f, 0.0f, 0.0f}, {3.0f, 0.0f, 0.0f});
    FrameStats frameStats;
    mesh->reportStats(frameStats);
    const std::filesystem::path file = std::filesystem::temp_directory_path() / "stok_nav_stats_test.json";
    std::string error;
    REQUIRE_MESSAGE(frameStats.writeJson(file, &error), error);
    std::ifstream in(file);
    const std::string json((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    std::filesystem::remove(file);
    for (const char *name : {"nav.polygons", "nav.buildMicros", "nav.pathQueries", "nav.pathsFound", "nav.pathsPartial", "nav.pathsFailed", "nav.rayQueries"}) {
        CHECK_MESSAGE(json.find(name) != std::string::npos, name);
    }
}
