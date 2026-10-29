// Root motion (Task 13.3b): the animator takes the root joint's horizontal move and yaw out of the pose and reports them. No GPU, no window.
#include "stok/anim/animator.hpp"
#include "stok/core/frame_stats.hpp"

#include <doctest/doctest.h>

#include <cmath>

namespace {

using namespace stok;

constexpr float HALF_PI = 1.57079632679f;

std::shared_ptr<const Skeleton> makeSkeleton() {
    std::vector<JointTransform> bind(2);
    bind[1].translation = {0.0f, 1.0f, 0.0f};
    std::string error;
    auto skeleton = Skeleton::create({"root", "arm"}, {-1, 0}, bind, &error);
    REQUIRE_MESSAGE(skeleton.has_value(), error);
    return std::make_shared<const Skeleton>(std::move(*skeleton));
}

// The root walks `distance` metres along `direction` and turns `yaw` radians over `duration`.
std::shared_ptr<const AnimationClip> walk(const char *name, glm::vec3 direction, float distance, float yaw, float duration) {
    JointTrack root;
    root.joint = 0;
    root.translationTimes = {0.0f, duration};
    root.translations = {{0, 1, 0}, glm::vec3(0, 1, 0) + direction * distance};
    if (yaw != 0.0f) {
        root.rotationTimes = {0.0f, duration};
        root.rotations = {glm::quat(1, 0, 0, 0), glm::angleAxis(yaw, glm::vec3(0, 1, 0))};
    }
    std::string error;
    auto clip = AnimationClip::create(name, duration, {root}, {}, 2, &error);
    REQUIRE_MESSAGE(clip.has_value(), error);
    return std::make_shared<const AnimationClip>(std::move(*clip));
}

std::unique_ptr<Animator> makeAnimator(bool rootMotion, bool loop, std::vector<std::shared_ptr<const AnimationClip>> clips) {
    AnimatorDesc desc;
    AnimLayerDesc base;
    base.name = "base";
    AnimStateDesc state;
    state.name = "go";
    state.clip = clips[0]->name();
    state.loop = loop;
    state.rootMotion = rootMotion;
    base.states = {state};
    desc.layers = {base};
    std::string error;
    auto animator = Animator::create(makeSkeleton(), clips, desc, &error);
    REQUIRE_MESSAGE(animator != nullptr, error);
    return animator;
}

} // namespace

TEST_CASE("RootMotion: the root move leaves the pose and comes out as a delta") {
    auto animator = makeAnimator(true, false, {walk("go", {1, 0, 0}, 2.0f, 0.0f, 2.0f)});
    CHECK(animator->usesRootMotion());
    REQUIRE(animator->update(0.5f));
    CHECK(animator->rootMotionTranslation().x == doctest::Approx(0.5f));
    CHECK(animator->pose()[0].translation.x == doctest::Approx(0.0f));
    CHECK(animator->pose()[0].translation.y == doctest::Approx(1.0f)); // height stays in the pose
    REQUIRE(animator->update(0.5f));
    CHECK(animator->rootMotionTranslation().x == doctest::Approx(0.5f)); // the delta of this update, not a total
    CHECK(animator->pose()[0].translation.x == doctest::Approx(0.0f));
}

TEST_CASE("RootMotion: a state without the flag keeps its move in the pose") {
    auto animator = makeAnimator(false, false, {walk("go", {1, 0, 0}, 2.0f, 0.0f, 2.0f)});
    CHECK_FALSE(animator->usesRootMotion());
    REQUIRE(animator->update(1.0f));
    CHECK(animator->rootMotionTranslation() == glm::vec3(0.0f));
    CHECK(animator->pose()[0].translation.x == doctest::Approx(1.0f));
}

TEST_CASE("RootMotion: a loop wrap adds the end of one pass and the start of the next") {
    auto animator = makeAnimator(true, true, {walk("go", {0, 0, 1}, 1.0f, 0.0f, 1.0f)});
    REQUIRE(animator->update(0.75f));
    CHECK(animator->rootMotionTranslation().z == doctest::Approx(0.75f));
    REQUIRE(animator->update(0.75f)); // 0.75 -> 1.0 and 0.0 -> 0.5
    CHECK(animator->rootMotionTranslation().z == doctest::Approx(0.75f));
    FrameStats stats;
    animator->reportStats(stats);
    CHECK(stats.counters().at("anim.rootmotion") >= 3);
}

TEST_CASE("RootMotion: the yaw is taken out of the pose and the move is in the start frame") {
    auto animator = makeAnimator(true, false, {walk("go", {0, 0, 1}, 1.0f, HALF_PI, 1.0f)});
    REQUIRE(animator->update(1.0f));
    CHECK(animator->rootMotionYaw() == doctest::Approx(HALF_PI).epsilon(1e-3));
    CHECK(animator->rootMotionTranslation().z == doctest::Approx(1.0f));
    const glm::vec3 forward = animator->pose()[0].rotation * glm::vec3(0, 0, 1);
    CHECK(forward.z == doctest::Approx(1.0f).epsilon(1e-3)); // the pose still faces yaw 0
}

TEST_CASE("RootMotion: the delta resets when nothing moves")  {
    auto animator = makeAnimator(true, false, {walk("go", {1, 0, 0}, 1.0f, 0.0f, 1.0f)});
    REQUIRE(animator->update(1.0f));
    CHECK(animator->rootMotionTranslation().x == doctest::Approx(1.0f));
    REQUIRE(animator->update(0.5f)); // the clip has ended and holds its last key
    CHECK(animator->rootMotionTranslation().x == doctest::Approx(0.0f));
}

TEST_CASE("RootMotion: the total is the same at any frame rate") {
    for (const float step : {1.0f / 30.0f, 1.0f / 60.0f, 1.0f / 144.0f, 0.1f}) {
        auto animator = makeAnimator(true, false, {walk("go", {1, 0, 0}, 2.0f, 0.0f, 2.0f)});
        float total = 0.0f;
        const int frames = static_cast<int>(std::round(2.0f / step));
        for (int i = 0; i < frames; ++i) {
            REQUIRE(animator->update(step));
            total += animator->rootMotionTranslation().x;
        }
        CHECK(total == doctest::Approx(2.0f).epsilon(0.005)); // within 1 cm
    }
}

TEST_CASE("RootMotion: a crossfade blends the deltas of both states") {
    AnimatorDesc desc;
    desc.parameters = {{"go", AnimParamType::Trigger, 0.0f}};
    AnimLayerDesc base;
    base.name = "base";
    AnimStateDesc a;
    a.name = "a";
    a.clip = "slow";
    a.rootMotion = true;
    AnimStateDesc b = a;
    b.name = "b";
    b.clip = "fast";
    base.states = {a, b};
    AnimTransitionDesc t;
    t.from = "a";
    t.to = "b";
    t.conditions = {{"go", AnimCompare::Triggered, 0.0f}};
    t.duration = 1.0f;
    base.transitions = {t};
    desc.layers = {base};
    std::string error;
    auto animator = Animator::create(makeSkeleton(), {walk("slow", {1, 0, 0}, 1.0f, 0.0f, 10.0f), walk("fast", {1, 0, 0}, 5.0f, 0.0f, 10.0f)}, desc, &error);
    REQUIRE_MESSAGE(animator != nullptr, error);
    REQUIRE(animator->trigger("go"));
    REQUIRE(animator->update(0.5f)); // half faded: 0.5 * (0.5 * 5 / 10 ... ) -> slow 0.05 m, fast 0.25 m
    CHECK(animator->rootMotionTranslation().x == doctest::Approx(0.5f * 0.25f + 0.5f * 0.05f).epsilon(0.02));
}
