// Agents following the character controller (Task 7.11): a physics world and a navmesh built from the same boxes, scenario tests with numeric
// assertions. No GPU, no window.
#include "stok/core/frame_stats.hpp"
#include "stok/nav/nav_crowd.hpp"
#include "stok/nav/nav_mesh.hpp"
#include "stok/physics/physics_world.hpp"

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

constexpr float DT = 1.0f / 60.0f;

// One level, as physics boxes and as navigation triangles, with agents that are a crowd entry plus a character each
struct Sim {
    std::unique_ptr<PhysicsWorld> world;
    NavGeometry geometry;
    std::unique_ptr<NavMesh> mesh;
    std::unique_ptr<NavCrowd> crowd;
    struct Walker {
        NavAgentId agent;
        PhysicsCharacterId character;
    };
    std::vector<Walker> walkers;

    Sim() {
        std::string error;
        world = PhysicsWorld::create({}, &error);
        REQUIRE_MESSAGE(world != nullptr, error);
    }

    void box(const vec3 &lo, const vec3 &hi) {
        PhysicsBodyDesc d;
        d.type = PhysicsBodyType::Static;
        d.shape = PhysicsShapeDesc::box((hi - lo) * 0.5f);
        d.position = (lo + hi) * 0.5f;
        std::string error;
        REQUIRE_MESSAGE(world->createBody(d, &error).valid(), error);
        geometry.addBox(lo, hi);
    }
    void floor() { box({-10.0f, -0.5f, -10.0f}, {10.0f, 0.0f, 10.0f}); }
    void wall(float x0, float z0, float x1, float z1) {
        box({std::min(x0, x1) - 0.15f, 0.0f, std::min(z0, z1) - 0.15f}, {std::max(x0, x1) + 0.15f, 3.0f, std::max(z0, z1) + 0.15f});
    }

    void finish(const NavCrowdConfig &config = {}) {
        std::string error;
        mesh = NavMesh::build(geometry, {}, &error);
        REQUIRE_MESSAGE(mesh != nullptr, error);
        crowd = NavCrowd::create(*mesh, config, &error);
        REQUIRE_MESSAGE(crowd != nullptr, error);
    }

    size_t spawn(const vec3 &position, float maxSpeed = 3.5f) {
        std::string error;
        PhysicsCharacterDesc cd;
        cd.position = position;
        cd.radius = 0.3f;
        Walker w;
        w.character = world->createCharacter(cd, &error);
        REQUIRE_MESSAGE(w.character.valid(), error);
        NavAgentDesc ad;
        ad.position = position;
        ad.maxSpeed = maxSpeed;
        w.agent = crowd->addAgent(ad, &error);
        REQUIRE_MESSAGE(w.agent.valid(), error);
        walkers.push_back(w);
        return walkers.size() - 1;
    }

    vec3 position(size_t i) const { return world->characterState(walkers[i].character)->position; }

    // one fixed tick: positions in, steering out, characters moved, physics stepped
    void tick() {
        for (const Walker &w : walkers) {
            crowd->setPosition(w.agent, world->characterState(w.character)->position);
        }
        crowd->update(DT);
        for (const Walker &w : walkers) {
            PhysicsCharacterInput in;
            in.velocity = crowd->desiredVelocity(w.agent);
            REQUIRE(world->updateCharacter(w.character, in, DT));
        }
        REQUIRE(world->step(DT));
    }

    // ticks until no agent is Moving, at most `maxTicks`; returns the ticks used
    int runUntilSettled(int maxTicks) {
        int t = 0;
        for (; t < maxTicks; ++t) {
            bool moving = false;
            for (const Walker &w : walkers) {
                moving = moving || crowd->state(w.agent) == NavAgentState::Moving;
            }
            if (!moving) {
                break;
            }
            tick();
        }
        return t;
    }
};

float planar(const vec3 &a, const vec3 &b) { return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.z - b.z) * (a.z - b.z)); }

} // namespace

TEST_CASE("Crowd: an agent walks around a wall through the gap with the character controller and arrives") {
    Sim s;
    s.floor();
    s.wall(-10.0f, 0.0f, -1.5f, 0.0f);
    s.wall(1.5f, 0.0f, 10.0f, 0.0f);
    s.finish();
    const size_t a = s.spawn({-8.0f, 0.0f, -8.0f});
    CHECK(s.crowd->setTarget(s.walkers[a].agent, {-8.0f, 0.0f, 8.0f}) == NavPathStatus::Found);
    CHECK(s.crowd->state(s.walkers[a].agent) == NavAgentState::Moving);
    CHECK(s.crowd->path(s.walkers[a].agent).size() >= 3);

    bool passedGap = false;
    int ticks = 0;
    for (; ticks < 1500 && s.crowd->state(s.walkers[a].agent) == NavAgentState::Moving; ++ticks) {
        s.tick();
        const vec3 p = s.position(a);
        if (std::fabs(p.z) < 0.3f) {
            passedGap = true;
            CHECK(std::fabs(p.x) < 1.5f); // never inside the wall
        }
    }
    CHECK(s.crowd->state(s.walkers[a].agent) == NavAgentState::Arrived);
    CHECK(passedGap);
    CHECK(planar(s.position(a), {-8.0f, 0.0f, 8.0f}) < 0.4f);
    CHECK(std::fabs(s.position(a).y) < 0.1f);
    // about 21 m at up to 3.5 m/s: 6 s plus the slow-down, never more than 12 s
    CHECK(ticks > 330);
    CHECK(ticks < 720);
    CHECK(s.crowd->desiredVelocity(s.walkers[a].agent) == vec3(0.0f));
}

TEST_CASE("Crowd: an unreachable target ends Unreachable next to the obstacle") {
    Sim s;
    s.floor();
    s.wall(-3.0f, -3.0f, 3.0f, -3.0f);
    s.wall(-3.0f, 3.0f, 3.0f, 3.0f);
    s.wall(-3.0f, -3.0f, -3.0f, 3.0f);
    s.wall(3.0f, -3.0f, 3.0f, 3.0f);
    s.finish();
    const size_t a = s.spawn({-8.0f, 0.0f, 0.0f});
    CHECK(s.crowd->setTarget(s.walkers[a].agent, {0.0f, 0.0f, 0.0f}) == NavPathStatus::Partial);
    s.runUntilSettled(1500);
    CHECK(s.crowd->state(s.walkers[a].agent) == NavAgentState::Unreachable);
    CHECK(s.position(a).x < -3.0f);
    CHECK(s.position(a).x > -4.6f);
    CHECK(s.crowd->stats().unreachable == 1);
}

TEST_CASE("Crowd: a target or an agent off the mesh is refused with the state OffMesh") {
    Sim s;
    s.floor();
    s.finish();
    const size_t a = s.spawn({0.0f, 0.0f, 0.0f});
    CHECK(s.crowd->setTarget(s.walkers[a].agent, {50.0f, 0.0f, 0.0f}) == NavPathStatus::StartOffMesh);
    CHECK(s.crowd->state(s.walkers[a].agent) == NavAgentState::OffMesh);
    s.crowd->setPosition(s.walkers[a].agent, {0.0f, 30.0f, 0.0f});
    CHECK(s.crowd->setTarget(s.walkers[a].agent, {3.0f, 0.0f, 0.0f}) == NavPathStatus::StartOffMesh);
    CHECK(s.crowd->desiredVelocity(s.walkers[a].agent) == vec3(0.0f));
    // stop and retarget works from any state
    s.crowd->setPosition(s.walkers[a].agent, {0.0f, 0.0f, 0.0f});
    CHECK(s.crowd->setTarget(s.walkers[a].agent, {3.0f, 0.0f, 0.0f}) == NavPathStatus::Found);
    CHECK(s.crowd->stop(s.walkers[a].agent));
    CHECK(s.crowd->state(s.walkers[a].agent) == NavAgentState::Idle);
}

TEST_CASE("Crowd: two agents walking towards each other pass without overlapping") {
    Sim s;
    s.floor();
    s.finish();
    const size_t a = s.spawn({-8.0f, 0.0f, 0.0f});
    const size_t b = s.spawn({8.0f, 0.0f, 0.1f});
    s.crowd->setTarget(s.walkers[a].agent, {8.0f, 0.0f, 0.0f});
    s.crowd->setTarget(s.walkers[b].agent, {-8.0f, 0.0f, 0.0f});
    float closest = 1e9f;
    for (int t = 0; t < 1500; ++t) {
        s.tick();
        closest = std::min(closest, planar(s.position(a), s.position(b)));
        if (s.crowd->state(s.walkers[a].agent) != NavAgentState::Moving && s.crowd->state(s.walkers[b].agent) != NavAgentState::Moving) {
            break;
        }
    }
    CHECK(s.crowd->state(s.walkers[a].agent) == NavAgentState::Arrived);
    CHECK(s.crowd->state(s.walkers[b].agent) == NavAgentState::Arrived);
    CHECK(planar(s.position(a), {8.0f, 0.0f, 0.0f}) < 0.5f);
    CHECK(planar(s.position(b), {-8.0f, 0.0f, 0.0f}) < 0.5f);
    CHECK(closest > 0.55f); // the separation pushed them apart (two characters of radius 0.3 would touch at 0.6)
}

TEST_CASE("Crowd: a group sent to one point all stop around it without piling up") {
    Sim s;
    s.floor();
    s.finish();
    const int count = 8;
    for (int i = 0; i < count; ++i) {
        s.spawn({-8.0f + 0.9f * static_cast<float>(i), 0.0f, -8.0f});
    }
    for (const Sim::Walker &w : s.walkers) {
        s.crowd->setTarget(w.agent, {0.0f, 0.0f, 4.0f});
    }
    const int ticks = s.runUntilSettled(2400);
    CHECK(ticks < 2400);
    float closest = 1e9f;
    for (size_t i = 0; i < s.walkers.size(); ++i) {
        CHECK(s.crowd->state(s.walkers[i].agent) == NavAgentState::Arrived);
        CHECK(planar(s.position(i), {0.0f, 0.0f, 4.0f}) < 2.0f);
        for (size_t j = i + 1; j < s.walkers.size(); ++j) {
            closest = std::min(closest, planar(s.position(i), s.position(j)));
        }
    }
    CHECK(closest > 0.3f);
    CHECK(s.crowd->stats().arrivals == count);
}

TEST_CASE("Crowd: a new target while moving changes the path, and being pushed off the path repaths") {
    Sim s;
    s.floor();
    s.finish();
    const size_t a = s.spawn({-8.0f, 0.0f, 0.0f});
    s.crowd->setTarget(s.walkers[a].agent, {8.0f, 0.0f, 0.0f});
    for (int t = 0; t < 60; ++t) {
        s.tick();
    }
    CHECK(s.crowd->setTarget(s.walkers[a].agent, {-8.0f, 0.0f, 8.0f}) == NavPathStatus::Found);
    CHECK(s.crowd->path(s.walkers[a].agent).back().z == doctest::Approx(8.0f).epsilon(0.02));
    s.runUntilSettled(1500);
    CHECK(s.crowd->state(s.walkers[a].agent) == NavAgentState::Arrived);
    CHECK(planar(s.position(a), {-8.0f, 0.0f, 8.0f}) < 0.4f);

    // told it stands 4 m away from its path (as after being shoved by a moving platform): it makes a new path
    s.crowd->setTarget(s.walkers[a].agent, {8.0f, 0.0f, 8.0f});
    const int64_t before = s.crowd->stats().repaths;
    s.crowd->setPosition(s.walkers[a].agent, {-8.0f, 0.0f, 3.0f});
    s.crowd->update(DT);
    CHECK(s.crowd->stats().repaths == before + 1);
    CHECK(s.crowd->state(s.walkers[a].agent) == NavAgentState::Moving);
}

TEST_CASE("Crowd: an agent that cannot make progress repaths a few times and then gives up as Stuck") {
    Sim s;
    s.floor();
    s.finish();
    const size_t a = s.spawn({-8.0f, 0.0f, 0.0f});
    s.crowd->setTarget(s.walkers[a].agent, {8.0f, 0.0f, 0.0f});
    // the character is never moved: the crowd sees the same position every tick
    for (int t = 0; t < 600 && s.crowd->state(s.walkers[a].agent) == NavAgentState::Moving; ++t) {
        s.crowd->setPosition(s.walkers[a].agent, {-8.0f, 0.0f, 0.0f});
        s.crowd->update(DT);
    }
    CHECK(s.crowd->state(s.walkers[a].agent) == NavAgentState::Stuck);
    CHECK(s.crowd->stats().stuck == 1);
    CHECK(s.crowd->stats().repaths == 1 + 3); // the target plus three stuck repaths
}

TEST_CASE("Crowd: the same scenario twice gives bit identical positions") {
    const auto run = [] {
        Sim s;
        s.floor();
        s.wall(-10.0f, 0.0f, -1.5f, 0.0f);
        s.wall(1.5f, 0.0f, 10.0f, 0.0f);
        s.finish();
        for (int i = 0; i < 4; ++i) {
            const size_t w = s.spawn({-8.0f + 2.0f * static_cast<float>(i), 0.0f, -8.0f});
            s.crowd->setTarget(s.walkers[w].agent, {8.0f - 2.0f * static_cast<float>(i), 0.0f, 8.0f});
        }
        for (int t = 0; t < 400; ++t) {
            s.tick();
        }
        std::vector<vec3> out;
        for (size_t i = 0; i < s.walkers.size(); ++i) {
            out.push_back(s.position(i));
        }
        return out;
    };
    const std::vector<vec3> first = run();
    const std::vector<vec3> second = run();
    CHECK(first == second);
    CHECK(first[0].z > -8.0f); // they did move
}

TEST_CASE("Crowd: ids are generation checked, the crowd has a size limit and bad input is refused") {
    Sim s;
    s.floor();
    NavCrowdConfig small;
    small.maxAgents = 2;
    s.finish(small);
    std::string error;
    const NavAgentId a = s.crowd->addAgent({.position = {0.0f, 0.0f, 0.0f}}, &error);
    const NavAgentId b = s.crowd->addAgent({.position = {2.0f, 0.0f, 0.0f}}, &error);
    REQUIRE(a.valid());
    REQUIRE(b.valid());
    CHECK_FALSE(s.crowd->addAgent({}, &error).valid());
    CHECK(error.find("full") != std::string::npos);
    CHECK(s.crowd->agentCount() == 2);
    CHECK(s.crowd->removeAgent(a));
    CHECK_FALSE(s.crowd->removeAgent(a));
    CHECK_FALSE(s.crowd->valid(a));
    CHECK_FALSE(s.crowd->setPosition(a, {1.0f, 0.0f, 1.0f}));
    CHECK(s.crowd->setTarget(a, {1.0f, 0.0f, 1.0f}) == NavPathStatus::Failed);
    const NavAgentId c = s.crowd->addAgent({.position = {1.0f, 0.0f, 0.0f}}, &error); // reuses the slot with a new generation
    REQUIRE(c.valid());
    CHECK(c.index == a.index);
    CHECK_FALSE(c == a);
    CHECK_FALSE(s.crowd->valid(a));
    CHECK(s.crowd->state(a) == NavAgentState::Idle);
    CHECK(s.crowd->path(a).empty());

    CHECK_FALSE(s.crowd->addAgent({.radius = 0.0f}, &error).valid());
    CHECK_FALSE(s.crowd->setPosition(b, {std::nanf(""), 0.0f, 0.0f}));
    NavCrowdConfig bad;
    bad.maxAgents = 0;
    CHECK(NavCrowd::create(*s.mesh, bad, &error) == nullptr);
    CHECK(error.find("maxAgents") != std::string::npos);
    bad = {};
    bad.stuckSeconds = -1.0f;
    CHECK(NavCrowd::create(*s.mesh, bad, &error) == nullptr);
    s.crowd->update(0.0f); // a zero or negative step is ignored
    s.crowd->update(-1.0f);
}

TEST_CASE("Crowd: stats reach the frame stats") {
    Sim s;
    s.floor();
    s.finish();
    const size_t a = s.spawn({0.0f, 0.0f, 0.0f});
    s.crowd->setTarget(s.walkers[a].agent, {2.0f, 0.0f, 0.0f});
    s.runUntilSettled(600);
    FrameStats frameStats;
    s.crowd->reportStats(frameStats);
    const std::filesystem::path file = std::filesystem::temp_directory_path() / "stok_navcrowd_stats_test.json";
    std::string error;
    REQUIRE_MESSAGE(frameStats.writeJson(file, &error), error);
    std::ifstream in(file);
    const std::string json((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    std::filesystem::remove(file);
    for (const char *name : {"navcrowd.agents", "navcrowd.updates", "navcrowd.agentSteps", "navcrowd.repaths", "navcrowd.arrivals", "navcrowd.unreachable", "navcrowd.stuck"}) {
        CHECK_MESSAGE(json.find(name) != std::string::npos, name);
    }
    CHECK(s.crowd->stats().arrivals == 1);
    CHECK(s.crowd->stats().agentSteps > 0);
}
