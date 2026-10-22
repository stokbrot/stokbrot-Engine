// Skeletons, clips, blending, layers and the animator (Task 7.8): a tiny known rig and numeric assertions. No GPU, no window.
#include "stok/anim/animator.hpp"
#include "stok/core/frame_stats.hpp"

#include <doctest/doctest.h>

#include <glm/gtc/constants.hpp>

#include <cmath>
#include <limits>

namespace {

using namespace stok;

// root (0) at the origin; arm (1) 1 m above root; hand (2) 1 m above arm; head (3) 2 m above root. All bind rotations identity.
std::shared_ptr<const Skeleton> makeSkeleton() {
    std::vector<JointTransform> bind(4);
    bind[1].translation = {0.0f, 1.0f, 0.0f};
    bind[2].translation = {0.0f, 1.0f, 0.0f};
    bind[3].translation = {0.0f, 2.0f, 0.0f};
    std::string error;
    auto skeleton = Skeleton::create({"root", "arm", "hand", "head"}, {-1, 0, 1, 0}, bind, &error);
    REQUIRE_MESSAGE(skeleton.has_value(), error);
    return std::make_shared<const Skeleton>(std::move(*skeleton));
}

std::shared_ptr<const AnimationClip> makeClip(const char *name, float duration, std::vector<JointTrack> tracks, std::vector<AnimationEvent> events = {}) {
    std::string error;
    auto clip = AnimationClip::create(name, duration, std::move(tracks), std::move(events), 4, &error);
    REQUIRE_MESSAGE(clip.has_value(), error);
    return std::make_shared<const AnimationClip>(std::move(*clip));
}

glm::quat aboutZ(float degrees) { return glm::angleAxis(glm::radians(degrees), glm::vec3(0, 0, 1)); }

// the arm swings from 0 to `degrees` about Z in `duration` seconds
std::shared_ptr<const AnimationClip> swing(const char *name, float degrees, float duration = 1.0f) {
    JointTrack arm;
    arm.joint = 1;
    arm.rotationTimes = {0.0f, duration};
    arm.rotations = {aboutZ(0.0f), aboutZ(degrees)};
    return makeClip(name, duration, {arm});
}

// the root slides along +X by `distance` over `duration`
std::shared_ptr<const AnimationClip> slide(const char *name, float distance, float duration, std::vector<AnimationEvent> events = {}) {
    JointTrack root;
    root.joint = 0;
    root.translationTimes = {0.0f, duration};
    root.translations = {{0, 0, 0}, {distance, 0, 0}};
    return makeClip(name, duration, {root}, std::move(events));
}

std::shared_ptr<const AnimationClip> still(const char *name, float duration = 1.0f, std::vector<AnimationEvent> events = {}) { return makeClip(name, duration, {}, std::move(events)); }

void checkVec(const glm::vec3 &a, const glm::vec3 &b, float eps = 1e-4f) {
    CHECK(a.x == doctest::Approx(b.x).epsilon(eps));
    CHECK(a.y == doctest::Approx(b.y).epsilon(eps));
    CHECK(a.z == doctest::Approx(b.z).epsilon(eps));
}

glm::vec3 modelPosition(const Skeleton &skeleton, std::span<const JointTransform> pose, size_t joint) {
    std::vector<glm::mat4> model(skeleton.jointCount());
    REQUIRE(skeleton.localToModel(pose, model));
    return glm::vec3(model[joint][3]);
}

constexpr float S45 = 0.70710678f;

} // namespace

TEST_CASE("Anim: a skeleton gives model positions and identity skin matrices at the bind pose") {
    const auto skeleton = makeSkeleton();
    CHECK(skeleton->jointCount() == 4);
    CHECK(*skeleton->jointIndex("hand") == 2);
    CHECK_FALSE(skeleton->jointIndex("tail").has_value());
    checkVec(modelPosition(*skeleton, skeleton->bindPose(), 2), {0, 2, 0});
    checkVec(modelPosition(*skeleton, skeleton->bindPose(), 3), {0, 2, 0});
    std::vector<glm::mat4> skin(4);
    REQUIRE(skeleton->skinMatrices(skeleton->bindPose(), skin));
    for (const glm::mat4 &m : skin) {
        for (int c = 0; c < 4; ++c) {
            for (int r = 0; r < 4; ++r) {
                CHECK(m[c][r] == doctest::Approx(c == r ? 1.0f : 0.0f).epsilon(1e-5));
            }
        }
    }
    CHECK(skeleton->isInSubtree(2, 1));
    CHECK(skeleton->isInSubtree(1, 1));
    CHECK_FALSE(skeleton->isInSubtree(3, 1));
    std::vector<glm::mat4> wrong(3);
    CHECK_FALSE(skeleton->skinMatrices(skeleton->bindPose(), wrong));
}

TEST_CASE("Anim: a skeleton refuses bad joints") {
    std::string error;
    std::vector<JointTransform> two(2);
    CHECK_FALSE(Skeleton::create({}, {}, {}, &error).has_value());
    CHECK_FALSE(Skeleton::create({"a", "a"}, {-1, 0}, two, &error).has_value());
    CHECK(error.find("duplicate") != std::string::npos);
    CHECK_FALSE(Skeleton::create({"a", "b"}, {1, -1}, two, &error).has_value()); // a parent after its child
    CHECK_FALSE(Skeleton::create({"a", "b"}, {-1, 0}, {JointTransform{}}, &error).has_value());
    two[1].scale = {0, 1, 1};
    CHECK_FALSE(Skeleton::create({"a", "b"}, {-1, 0}, two, &error).has_value());
    two[1].scale = {1, 1, 1};
    two[1].translation.x = std::numeric_limits<float>::quiet_NaN();
    CHECK_FALSE(Skeleton::create({"a", "b"}, {-1, 0}, two, &error).has_value());
}

TEST_CASE("Anim: sampling a swing gives the right rotation and joint positions") {
    const auto skeleton = makeSkeleton();
    const auto clip = swing("swing", 90.0f);
    std::vector<JointTransform> pose(4);
    REQUIRE(clip->sample(*skeleton, 0.5f, pose));
    CHECK(pose[1].rotation.z == doctest::Approx(std::sin(glm::radians(22.5f))).epsilon(1e-4));
    CHECK(pose[1].rotation.w == doctest::Approx(std::cos(glm::radians(22.5f))).epsilon(1e-4));
    checkVec(pose[1].translation, {0, 1, 0});                                    // channels without keys keep the bind pose
    checkVec(modelPosition(*skeleton, pose, 2), {-S45, 1.0f + S45, 0.0f});       // the hand: the arm turned 45 degrees left
    checkVec(modelPosition(*skeleton, pose, 3), {0, 2, 0});                      // a joint without a track stays
    REQUIRE(clip->sample(*skeleton, 1.0f, pose));
    checkVec(modelPosition(*skeleton, pose, 2), {-1.0f, 1.0f, 0.0f});
    REQUIRE(clip->sample(*skeleton, 7.0f, pose)); // clamped to the end
    checkVec(modelPosition(*skeleton, pose, 2), {-1.0f, 1.0f, 0.0f});
    REQUIRE(clip->sample(*skeleton, -3.0f, pose));
    checkVec(modelPosition(*skeleton, pose, 2), {0, 2, 0});
    std::vector<JointTransform> small(3);
    CHECK_FALSE(clip->sample(*skeleton, 0.5f, small));

    // skin matrix of the hand at 90 degrees takes its bind position (0,2,0) to the swung position (-1,1,0)
    pose.assign(4, JointTransform{});
    REQUIRE(clip->sample(*skeleton, 1.0f, pose));
    std::vector<glm::mat4> skin(4);
    REQUIRE(skeleton->skinMatrices(pose, skin));
    checkVec(glm::vec3(skin[2] * glm::vec4(0, 2, 0, 1)), {-1.0f, 1.0f, 0.0f});
    checkVec(glm::vec3(skin[3] * glm::vec4(0, 2, 0, 1)), {0.0f, 2.0f, 0.0f});
}

TEST_CASE("Anim: translation and scale keys interpolate linearly and rotation takes the short way round") {
    const auto skeleton = makeSkeleton();
    JointTrack t;
    t.joint = 3;
    t.translationTimes = {0.0f, 1.0f, 3.0f};
    t.translations = {{0, 2, 0}, {2, 2, 0}, {2, 2, 4}};
    t.scaleTimes = {0.0f, 2.0f};
    t.scales = {{1, 1, 1}, {3, 3, 3}};
    t.rotationTimes = {0.0f, 1.0f};
    t.rotations = {aboutZ(10.0f), -aboutZ(350.0f)}; // the same orientation as -10 degrees, written as the negated quaternion
    const auto clip = makeClip("keys", 3.0f, {t});
    std::vector<JointTransform> pose(4);
    REQUIRE(clip->sample(*skeleton, 0.5f, pose));
    checkVec(pose[3].translation, {1, 2, 0});
    checkVec(pose[3].scale, {1.5f, 1.5f, 1.5f});
    // halfway between +10 and -10 degrees is 0 degrees (the long way would pass through 180)
    CHECK(std::fabs(pose[3].rotation.z) < 1e-3f);
    CHECK(std::fabs(pose[3].rotation.w) == doctest::Approx(1.0f).epsilon(1e-3));
    REQUIRE(clip->sample(*skeleton, 2.0f, pose));
    checkVec(pose[3].translation, {2, 2, 2});
    CHECK(clip->keyCount() == 3 + 2 + 2);
}

TEST_CASE("Anim: clips refuse bad data") {
    std::string error;
    JointTrack t;
    t.joint = 1;
    t.rotationTimes = {0.0f, 1.0f};
    t.rotations = {aboutZ(0.0f), aboutZ(10.0f)};
    CHECK(AnimationClip::create("ok", 1.0f, {t}, {}, 4, &error).has_value());
    CHECK_FALSE(AnimationClip::create("zero", 0.0f, {t}, {}, 4, &error).has_value());
    CHECK_FALSE(AnimationClip::create("joint", 1.0f, {t}, {}, 1, &error).has_value()); // joint 1 of a 1 joint skeleton
    CHECK(error.find("joint 1") != std::string::npos);
    CHECK_FALSE(AnimationClip::create("twice", 1.0f, {t, t}, {}, 4, &error).has_value());
    JointTrack late = t;
    late.rotationTimes = {0.0f, 1.5f};
    CHECK_FALSE(AnimationClip::create("late", 1.0f, {late}, {}, 4, &error).has_value());
    JointTrack unordered = t;
    unordered.rotationTimes = {0.5f, 0.5f};
    CHECK_FALSE(AnimationClip::create("order", 1.0f, {unordered}, {}, 4, &error).has_value());
    JointTrack mismatch = t;
    mismatch.rotations.pop_back();
    CHECK_FALSE(AnimationClip::create("count", 1.0f, {mismatch}, {}, 4, &error).has_value());
    JointTrack nan = t;
    nan.rotations[1] = glm::quat(0, 0, 0, 0);
    CHECK_FALSE(AnimationClip::create("zeroq", 1.0f, {nan}, {}, 4, &error).has_value());
    CHECK_FALSE(AnimationClip::create("event", 1.0f, {}, {{1.5f, "late"}}, 4, &error).has_value());
    CHECK_FALSE(AnimationClip::create("event", 1.0f, {}, {{0.5f, ""}}, 4, &error).has_value());
    const auto sorted = AnimationClip::create("sorted", 1.0f, {}, {{0.8f, "b"}, {0.2f, "a"}}, 4, &error);
    REQUIRE(sorted.has_value());
    CHECK(sorted->events()[0].name == "a");
}

TEST_CASE("Anim: event windows are open at the start and closed at the end") {
    const auto clip = still("ev", 1.0f, {{0.0f, "zero"}, {0.5f, "half"}, {1.0f, "end"}});
    auto collect = [&](float t0, float t1, bool includeStart) {
        std::string names;
        clip->eventsBetween(t0, t1, includeStart, [&](const AnimationEvent &e) { names += e.name + ","; });
        return names;
    };
    CHECK(collect(0.0f, 0.5f, false) == "half,");
    CHECK(collect(0.0f, 0.5f, true) == "zero,half,");
    CHECK(collect(0.5f, 1.0f, false) == "end,");
    CHECK(collect(0.1f, 0.4f, false).empty());
}

TEST_CASE("Anim: blending poses and layers with masks and additive mode") {
    const auto skeleton = makeSkeleton();
    std::vector<JointTransform> a(4), b(4), out(4);
    swing("s", 90.0f)->sample(*skeleton, 1.0f, b);
    a.assign(skeleton->bindPose().begin(), skeleton->bindPose().end());
    REQUIRE(blendPoses(a, b, 0.5f, out));
    checkVec(modelPosition(*skeleton, out, 2), {-S45, 1.0f + S45, 0.0f});
    std::vector<JointTransform> three(3);
    CHECK_FALSE(blendPoses(a, b, 0.5f, three));

    // an override layer through a mask on "arm" moves the arm and hand but not the head
    std::vector<JointTransform> base = a;
    const auto mask = AnimationMask::subtree(*skeleton, "arm");
    REQUIRE(mask.has_value());
    CHECK(mask->weights == std::vector<float>{0.0f, 1.0f, 1.0f, 0.0f});
    JointTransform movedHead = a[3];
    movedHead.translation = {5, 5, 5};
    std::vector<JointTransform> layer = b;
    layer[3] = movedHead;
    REQUIRE(applyLayer(*skeleton, base, layer, AnimLayerMode::Override, 1.0f, *mask));
    checkVec(modelPosition(*skeleton, base, 2), {-1.0f, 1.0f, 0.0f});
    checkVec(modelPosition(*skeleton, base, 3), {0, 2, 0});
    base = a;
    REQUIRE(applyLayer(*skeleton, base, layer, AnimLayerMode::Override, 0.5f, *mask)); // half weight: half the swing
    checkVec(modelPosition(*skeleton, base, 2), {-S45, 1.0f + S45, 0.0f});
    base = a;
    REQUIRE(applyLayer(*skeleton, base, layer, AnimLayerMode::Override, 0.0f, *mask)); // weight 0: untouched
    checkVec(modelPosition(*skeleton, base, 2), {0, 2, 0});

    // additive: the 90 degree swing on top of a base that already turned the arm 90 degrees the other way cancels out
    JointTransform back = a[1];
    back.rotation = aboutZ(-90.0f);
    base = a;
    base[1] = back;
    REQUIRE(applyLayer(*skeleton, base, b, AnimLayerMode::Additive, 1.0f, AnimationMask{}));
    checkVec(modelPosition(*skeleton, base, 2), {0, 2, 0});
    CHECK_FALSE(applyLayer(*skeleton, base, b, AnimLayerMode::Override, 1.0f, AnimationMask{{1.0f}})); // mask of the wrong size
}

TEST_CASE("Anim: an animator crossfades between states with exact numbers") {
    const auto skeleton = makeSkeleton();
    AnimatorDesc desc;
    desc.parameters = {{"speed", AnimParamType::Float, 0.0f}};
    AnimLayerDesc base;
    base.name = "base";
    base.states = {{"idle", "idle", 1.0f, true}, {"run", "run", 1.0f, true}};
    base.transitions = {{"idle", "run", {{"speed", AnimCompare::Greater, 0.1f}}, 0.5f, -1.0f}, {"run", "idle", {{"speed", AnimCompare::LessEqual, 0.1f}}, 0.5f, -1.0f}};
    desc.layers = {base};
    std::string error;
    auto animator = Animator::create(skeleton, {still("idle"), slide("run", 2.0f, 2.0f)}, desc, &error);
    REQUIRE_MESSAGE(animator != nullptr, error);
    CHECK(animator->currentState(0) == "idle");
    checkVec(animator->pose()[0].translation, {0, 0, 0}); // a valid pose before the first update

    for (int i = 0; i < 5; ++i) {
        REQUIRE(animator->update(0.1f));
    }
    CHECK(animator->currentState(0) == "idle");
    CHECK_FALSE(animator->transitioning(0));
    CHECK(animator->stateTime(0) == doctest::Approx(0.5f));

    animator->setFloat("speed", 1.0f);
    REQUIRE(animator->update(0.1f)); // the transition starts and 0.1 s of it passes: run time 0.1, fade 0.2
    CHECK(animator->currentState(0) == "run");
    CHECK(animator->transitioning(0));
    CHECK(animator->fadeProgress(0) == doctest::Approx(0.2f));
    checkVec(animator->pose()[0].translation, {0.2f * 0.1f, 0, 0});
    REQUIRE(animator->update(0.1f)); // fade 0.4, run time 0.2 -> x = 0.2
    checkVec(animator->pose()[0].translation, {0.4f * 0.2f, 0, 0});
    for (int i = 0; i < 3; ++i) {
        REQUIRE(animator->update(0.1f));
    }
    CHECK_FALSE(animator->transitioning(0)); // fade done after 0.5 s
    REQUIRE(animator->update(0.1f));
    checkVec(animator->pose()[0].translation, {0.6f, 0, 0}); // run at 0.6 s of 2 m / 2 s
    animator->setFloat("speed", 0.0f);
    REQUIRE(animator->update(0.25f));
    CHECK(animator->currentState(0) == "idle");
    CHECK(animator->transitioning(0));
    CHECK(animator->fadeProgress(0) == doctest::Approx(0.5f));
    checkVec(animator->pose()[0].translation, {0.5f * 0.85f, 0, 0}); // halfway between run at 0.85 s (x = 0.85) and idle (x = 0)
}

TEST_CASE("Anim: triggers last one update, exit times wait, one shot states hold their last frame") {
    const auto skeleton = makeSkeleton();
    AnimatorDesc desc;
    desc.parameters = {{"attack", AnimParamType::Trigger, 0.0f}, {"armed", AnimParamType::Bool, 0.0f}};
    AnimLayerDesc base;
    base.name = "base";
    base.states = {{"idle", "idle", 1.0f, true}, {"attack", "swing", 1.0f, false}, {"recover", "idle", 1.0f, true}};
    base.transitions = {{"idle", "attack", {{"attack", AnimCompare::Triggered, 0.0f}, {"armed", AnimCompare::IsTrue, 0.0f}}, 0.0f, -1.0f}, {"attack", "recover", {}, 0.0f, 1.0f}};
    desc.layers = {base};
    std::string error;
    auto animator = Animator::create(skeleton, {still("idle"), swing("swing", 90.0f)}, desc, &error);
    REQUIRE_MESSAGE(animator != nullptr, error);

    animator->trigger("attack"); // not armed: the condition fails, and the trigger is gone after this update
    animator->update(0.1f);
    CHECK(animator->currentState(0) == "idle");
    animator->setBool("armed", true);
    animator->update(0.1f);
    CHECK(animator->currentState(0) == "idle"); // the trigger of the earlier update does not linger
    animator->trigger("attack");
    animator->update(0.5f); // cut (duration 0): the swing is half played
    CHECK(animator->currentState(0) == "attack");
    CHECK_FALSE(animator->transitioning(0));
    checkVec(modelPosition(*skeleton, animator->pose(), 2), {-S45, 1.0f + S45, 0.0f});
    animator->update(0.4f); // 0.9: not yet at the exit time 1.0
    CHECK(animator->currentState(0) == "attack");
    animator->update(0.4f); // the clip holds its last frame at 1.0 ...
    checkVec(modelPosition(*skeleton, animator->pose(), 2), {-1.0f, 1.0f, 0.0f});
    animator->update(0.1f); // ... and the exit time lets it go on the next update
    CHECK(animator->currentState(0) == "recover");
    CHECK(animator->setFloat("nope", 1.0f) == false);
    CHECK(animator->setBool("attack", true) == false); // wrong type
    CHECK(animator->trigger("armed") == false);
}

TEST_CASE("Anim: a transition during a crossfade fades on from the frozen pose") {
    const auto skeleton = makeSkeleton();
    AnimatorDesc desc;
    desc.parameters = {{"go", AnimParamType::Bool, 0.0f}, {"back", AnimParamType::Bool, 0.0f}};
    AnimLayerDesc base;
    base.name = "base";
    base.states = {{"a", "a", 1.0f, true}, {"b", "b", 1.0f, true}};
    base.transitions = {{"a", "b", {{"go", AnimCompare::IsTrue, 0.0f}}, 1.0f, -1.0f}, {"b", "a", {{"back", AnimCompare::IsTrue, 0.0f}}, 1.0f, -1.0f}};
    desc.layers = {base};
    std::string error;
    auto animator = Animator::create(skeleton, {slide("a", 0.0f, 1.0f), slide("b", 10.0f, 10.0f)}, desc, &error); // a: x = 0; b: x = t
    REQUIRE_MESSAGE(animator != nullptr, error);
    animator->setBool("go", true);
    animator->update(0.5f); // fade 0.5, b at 0.5 -> x = 0.25
    checkVec(animator->pose()[0].translation, {0.25f, 0, 0});
    animator->setBool("go", false);
    animator->setBool("back", true);
    animator->update(0.25f); // interrupted: frozen 0.25, fade towards a (x = 0) at 0.25 of 1 s: 0.75 * 0.25
    CHECK(animator->currentState(0) == "a");
    checkVec(animator->pose()[0].translation, {0.75f * 0.25f, 0, 0});
    animator->update(0.75f);
    CHECK(animator->fadeProgress(0) == doctest::Approx(1.0f));
    CHECK_FALSE(animator->transitioning(0));
    checkVec(animator->pose()[0].translation, {0, 0, 0});
}

TEST_CASE("Anim: events fire once as the playhead passes them, also over loop wraps and while fading out") {
    const auto skeleton = makeSkeleton();
    AnimatorDesc desc;
    desc.parameters = {{"go", AnimParamType::Bool, 0.0f}};
    AnimLayerDesc base;
    base.name = "base";
    base.states = {{"idle", "idle", 1.0f, true}, {"other", "other", 1.0f, true}};
    base.transitions = {{"idle", "other", {{"go", AnimCompare::IsTrue, 0.0f}}, 1.0f, -1.0f}};
    desc.layers = {base};
    std::string error;
    auto animator = Animator::create(skeleton, {still("idle", 1.0f, {{0.0f, "start"}, {0.25f, "left"}, {0.75f, "right"}}), still("other", 4.0f, {{0.1f, "other"}})}, desc, &error);
    REQUIRE_MESSAGE(animator != nullptr, error);

    auto names = [&] {
        std::string s;
        for (const AnimFiredEvent &e : animator->events()) {
            s += e.name + ",";
        }
        return s;
    };
    animator->update(0.4f);
    CHECK(names() == "start,left,"); // the event at time 0 fires on the first update ...
    CHECK(animator->events()[0].layer == "base");
    CHECK(animator->events()[0].state == "idle");
    CHECK(animator->events()[0].clip == "idle");
    CHECK(animator->events()[1].time == doctest::Approx(0.25f));
    animator->update(0.4f);
    CHECK(names() == "right,");
    animator->update(0.4f); // ... and again on each wrap: 0.8 -> 1.0 -> 0.2
    CHECK(names() == "start,");
    animator->update(1.0f); // a whole lap from 0.2: the rest of this one (left, right), the wrap (start), back at 0.2
    CHECK(names() == "left,right,start,");
    animator->setBool("go", true);
    animator->update(0.2f); // the new state's event at 0.1; the idle being faded out goes 0.2 -> 0.4 and passes 0.25
    CHECK(names() == "other,left,");
    CHECK(animator->stats().eventsFired == 9);

    // a state faster than the time step passes its events once per lap
    AnimatorDesc fastDesc;
    AnimLayerDesc fast;
    fast.name = "fast";
    fast.states = {{"spin", "idle", 3.0f, true}};
    fastDesc.layers = {fast};
    auto spinner = Animator::create(skeleton, {still("idle", 1.0f, {{0.5f, "tick"}})}, fastDesc, &error);
    REQUIRE_MESSAGE(spinner != nullptr, error);
    spinner->update(1.0f); // three laps
    CHECK(spinner->events().size() == 3);
}

TEST_CASE("Anim: an upper body layer plays on the arm only and its weight is adjustable") {
    const auto skeleton = makeSkeleton();
    AnimatorDesc desc;
    AnimLayerDesc base;
    base.name = "base";
    base.states = {{"walk", "walk", 1.0f, true}};
    AnimLayerDesc upper;
    upper.name = "upper";
    upper.states = {{"wave", "wave", 1.0f, false}};
    upper.maskRoot = "arm";
    upper.weight = 1.0f;
    desc.layers = {base, upper};
    std::string error;
    auto animator = Animator::create(skeleton, {slide("walk", 4.0f, 4.0f), swing("wave", 90.0f)}, desc, &error);
    REQUIRE_MESSAGE(animator != nullptr, error);
    animator->update(1.0f); // the root walked 1 m; the wave is complete
    checkVec(animator->pose()[0].translation, {1, 0, 0});
    checkVec(modelPosition(*skeleton, animator->pose(), 2), {-1.0f + 1.0f, 1.0f, 0.0f}); // the hand: root offset 1 m + swung arm
    checkVec(modelPosition(*skeleton, animator->pose(), 3), {1.0f, 2.0f, 0.0f});         // the head follows the root only

    CHECK(animator->setLayerWeight("upper", 0.5f));
    animator->update(1e-3f);
    const glm::vec3 half = modelPosition(*skeleton, animator->pose(), 2);
    CHECK(half.x == doctest::Approx(1.001f - S45).epsilon(1e-3)); // the root is at 1.001 m now
    CHECK_FALSE(animator->setLayerWeight("base", 0.5f)); // the base layer has no weight
    CHECK_FALSE(animator->setLayerWeight("missing", 0.5f));

    std::vector<glm::mat4> skin(4);
    REQUIRE(animator->skinMatrices(skin));
    std::vector<glm::mat4> wrong(2);
    CHECK_FALSE(animator->skinMatrices(wrong));
}

TEST_CASE("Anim: an animator refuses descriptions that refer to nothing") {
    const auto skeleton = makeSkeleton();
    const std::vector<std::shared_ptr<const AnimationClip>> clips{still("idle"), swing("swing", 90.0f)};
    std::string error;
    auto make = [&](const std::function<void(AnimatorDesc &)> &tweak) {
        AnimatorDesc desc;
        AnimLayerDesc base;
        base.name = "base";
        base.states = {{"idle", "idle", 1.0f, true}, {"swing", "swing", 1.0f, true}};
        desc.parameters = {{"f", AnimParamType::Float, 0.0f}, {"b", AnimParamType::Bool, 0.0f}, {"t", AnimParamType::Trigger, 0.0f}};
        desc.layers = {base};
        tweak(desc);
        return Animator::create(skeleton, clips, desc, &error);
    };
    CHECK(make([](AnimatorDesc &) {}) != nullptr);
    CHECK(make([](AnimatorDesc &d) { d.layers.clear(); }) == nullptr);
    CHECK(make([](AnimatorDesc &d) { d.layers[0].states[0].clip = "nope"; }) == nullptr);
    CHECK(error.find("nope") != std::string::npos);
    CHECK(make([](AnimatorDesc &d) { d.layers[0].states[1].name = "idle"; }) == nullptr);
    CHECK(make([](AnimatorDesc &d) { d.layers[0].states[0].speed = 0.0f; }) == nullptr);
    CHECK(make([](AnimatorDesc &d) { d.layers[0].initialState = "x"; }) == nullptr);
    CHECK(make([](AnimatorDesc &d) { d.layers[0].transitions = {{"idle", "ghost", {}, 0.1f, -1.0f}}; }) == nullptr);
    CHECK(make([](AnimatorDesc &d) { d.layers[0].transitions = {{"idle", "swing", {{"ghost", AnimCompare::Greater, 0.0f}}, 0.1f, -1.0f}}; }) == nullptr);
    CHECK(make([](AnimatorDesc &d) { d.layers[0].transitions = {{"idle", "swing", {{"b", AnimCompare::Greater, 0.0f}}, 0.1f, -1.0f}}; }) == nullptr);   // float compare on a bool
    CHECK(make([](AnimatorDesc &d) { d.layers[0].transitions = {{"idle", "swing", {{"f", AnimCompare::Triggered, 0.0f}}, 0.1f, -1.0f}}; }) == nullptr); // trigger on a float
    CHECK(make([](AnimatorDesc &d) { d.layers[0].transitions = {{"idle", "swing", {{"b", AnimCompare::IsTrue, 0.0f}}, -1.0f, -1.0f}}; }) == nullptr);
    CHECK(make([](AnimatorDesc &d) { d.layers[0].mode = AnimLayerMode::Additive; }) == nullptr);
    CHECK(make([](AnimatorDesc &d) { d.parameters.push_back({"f", AnimParamType::Bool, 0.0f}); }) == nullptr);
    CHECK(make([](AnimatorDesc &d) {
              AnimLayerDesc l = d.layers[0];
              l.name = "upper";
              l.maskRoot = "tail";
              d.layers.push_back(l);
          }) == nullptr);
    CHECK(make([](AnimatorDesc &d) {
              AnimLayerDesc l = d.layers[0];
              l.name = "upper";
              l.weight = 2.0f;
              d.layers.push_back(l);
          }) == nullptr);
    CHECK(Animator::create(nullptr, clips, {}, &error) == nullptr);
    std::vector<JointTransform> one(1);
    auto tiny = Skeleton::create({"only"}, {-1}, one, &error);
    REQUIRE(tiny.has_value());
    AnimatorDesc desc;
    AnimLayerDesc base;
    base.name = "base";
    base.states = {{"idle", "idle", 1.0f, true}};
    desc.layers = {base};
    CHECK(Animator::create(std::make_shared<const Skeleton>(std::move(*tiny)), clips, desc, &error) == nullptr); // clips for 4 joints on a 1 joint skeleton
}

TEST_CASE("Anim: update refuses bad time steps and stats are reported") {
    const auto skeleton = makeSkeleton();
    AnimatorDesc desc;
    AnimLayerDesc base;
    base.name = "base";
    base.states = {{"idle", "idle", 1.0f, true}};
    desc.layers = {base};
    std::string error;
    auto animator = Animator::create(skeleton, {still("idle", 1.0f, {{0.5f, "e"}})}, desc, &error);
    REQUIRE_MESSAGE(animator != nullptr, error);
    CHECK_FALSE(animator->update(0.0f));
    CHECK_FALSE(animator->update(-1.0f));
    CHECK_FALSE(animator->update(2.0f));
    CHECK_FALSE(animator->update(std::numeric_limits<float>::quiet_NaN()));
    CHECK(animator->stateTime(0) == 0.0f);
    CHECK(animator->update(0.6f));
    CHECK(animator->layerCount() == 1);
    FrameStats frame;
    animator->reportStats(frame);
    CHECK(frame.counters().at("anim.updates") == 1);
    CHECK(frame.counters().at("anim.clipSamples") == 1);
    CHECK(frame.counters().at("anim.jointsEvaluated") == 4);
    CHECK(frame.counters().at("anim.events") == 1);
    CHECK(frame.counters().at("anim.transitions") == 0);
}

TEST_CASE("Anim: two animators with the same inputs give bit identical poses") {
    const auto skeleton = makeSkeleton();
    auto build = [&] {
        AnimatorDesc desc;
        desc.parameters = {{"go", AnimParamType::Bool, 0.0f}};
        AnimLayerDesc base;
        base.name = "base";
        base.states = {{"a", "walk", 1.3f, true}, {"b", "wave", 0.7f, true}};
        base.transitions = {{"a", "b", {{"go", AnimCompare::IsTrue, 0.0f}}, 0.4f, -1.0f}};
        AnimLayerDesc upper;
        upper.name = "upper";
        upper.states = {{"w", "wave", 1.0f, true}};
        upper.maskRoot = "arm";
        upper.mode = AnimLayerMode::Additive;
        upper.weight = 0.6f;
        desc.layers = {base, upper};
        std::string error;
        auto animator = Animator::create(skeleton, {slide("walk", 3.0f, 2.0f), swing("wave", 70.0f, 1.5f)}, desc, &error);
        REQUIRE_MESSAGE(animator != nullptr, error);
        return animator;
    };
    auto a = build();
    auto b = build();
    for (int i = 0; i < 200; ++i) {
        if (i == 80) {
            a->setBool("go", true);
            b->setBool("go", true);
        }
        a->update(1.0f / 60.0f);
        b->update(1.0f / 60.0f);
    }
    REQUIRE(a->pose().size() == b->pose().size());
    for (size_t j = 0; j < a->pose().size(); ++j) {
        CHECK(a->pose()[j].translation == b->pose()[j].translation);
        CHECK(a->pose()[j].rotation == b->pose()[j].rotation);
        CHECK(a->pose()[j].scale == b->pose()[j].scale);
    }
}
