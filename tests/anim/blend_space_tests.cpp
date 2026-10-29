// Blend spaces (Task 13.3a): weight maths and the animator's blend space states. No GPU, no window.
#include "stok/anim/animator.hpp"
#include "stok/anim/blend_space.hpp"
#include "stok/core/frame_stats.hpp"

#include <doctest/doctest.h>

#include <numeric>

namespace {

using namespace stok;

BlendSpace makeSpace(bool is2D, std::vector<glm::vec2> points) {
    std::string error;
    auto space = BlendSpace::create(is2D, points, &error);
    REQUIRE_MESSAGE(space.has_value(), error);
    return std::move(*space);
}

float sum(const std::vector<float> &w) { return std::accumulate(w.begin(), w.end(), 0.0f); }

std::shared_ptr<const Skeleton> makeSkeleton() {
    std::vector<JointTransform> bind(2);
    bind[1].translation = {0.0f, 1.0f, 0.0f};
    std::string error;
    auto skeleton = Skeleton::create({"root", "arm"}, {-1, 0}, bind, &error);
    REQUIRE_MESSAGE(skeleton.has_value(), error);
    return std::make_shared<const Skeleton>(std::move(*skeleton));
}

std::shared_ptr<const AnimationClip> slide(const char *name, float distance, float duration) {
    JointTrack root;
    root.joint = 0;
    root.translationTimes = {0.0f, duration};
    root.translations = {{0, 0, 0}, {distance, 0, 0}};
    std::string error;
    auto clip = AnimationClip::create(name, duration, {root}, {}, 2, &error);
    REQUIRE_MESSAGE(clip.has_value(), error);
    return std::make_shared<const AnimationClip>(std::move(*clip));
}

} // namespace

TEST_CASE("BlendSpace: 1D weights are linear between neighbours and clamp at the ends") {
    const BlendSpace space = makeSpace(false, {{2.0f, 0.0f}, {0.0f, 0.0f}, {4.0f, 0.0f}}); // unsorted on purpose
    std::vector<float> w;
    space.weights({1.0f, 0.0f}, w);
    CHECK(w[1] == doctest::Approx(0.5f));
    CHECK(w[0] == doctest::Approx(0.5f));
    CHECK(w[2] == 0.0f);
    space.weights({3.0f, 0.0f}, w);
    CHECK(w[0] == doctest::Approx(0.5f));
    CHECK(w[2] == doctest::Approx(0.5f));
    space.weights({-5.0f, 0.0f}, w);
    CHECK(w[1] == 1.0f);
    space.weights({9.0f, 0.0f}, w);
    CHECK(w[2] == 1.0f);
    space.weights({2.0f, 0.0f}, w);
    CHECK(w[0] == doctest::Approx(1.0f));
    CHECK(sum(w) == doctest::Approx(1.0f));
}

TEST_CASE("BlendSpace: 2D sample points play alone and weights always sum to one") {
    const std::vector<glm::vec2> pts = {{0, 0}, {1, 0}, {0, 1}, {1, 1}, {0.5f, 2.0f}};
    const BlendSpace space = makeSpace(true, pts);
    CHECK(space.triangleCount() >= 3);
    std::vector<float> w;
    for (size_t i = 0; i < pts.size(); ++i) {
        space.weights(pts[i], w);
        for (size_t j = 0; j < pts.size(); ++j) {
            CHECK(w[j] == doctest::Approx(i == j ? 1.0f : 0.0f).epsilon(1e-4));
        }
    }
    for (float x = -1.0f; x <= 2.0f; x += 0.37f) {
        for (float y = -1.0f; y <= 3.0f; y += 0.41f) {
            space.weights({x, y}, w);
            CHECK(sum(w) == doctest::Approx(1.0f).epsilon(1e-4));
            for (float v : w) {
                CHECK(v >= 0.0f);
            }
        }
    }
}

TEST_CASE("BlendSpace: 2D square of cocircular points is triangulated without overlap and the centre is shared") {
    const BlendSpace space = makeSpace(true, {{0, 0}, {1, 0}, {1, 1}, {0, 1}});
    CHECK(space.triangleCount() == 2);
    std::vector<float> w;
    space.weights({0.5f, 0.5f}, w);
    CHECK(sum(w) == doctest::Approx(1.0f));
    space.weights({0.25f, 0.0f}, w); // on the bottom edge: only its two corners count
    CHECK(w[0] == doctest::Approx(0.75f));
    CHECK(w[1] == doctest::Approx(0.25f));
    CHECK(w[2] == doctest::Approx(0.0f).epsilon(1e-4));
}

TEST_CASE("BlendSpace: outside the hull and collinear points go to the nearest edge") {
    const BlendSpace tri = makeSpace(true, {{0, 0}, {2, 0}, {0, 2}});
    std::vector<float> w;
    tri.weights({3.0f, -1.0f}, w); // nearest to the corner (2, 0)
    CHECK(w[1] == doctest::Approx(1.0f));
    const BlendSpace line = makeSpace(true, {{0, 0}, {1, 0}, {2, 0}});
    CHECK(line.triangleCount() == 0);
    line.weights({1.5f, 5.0f}, w);
    CHECK(w[1] == doctest::Approx(0.5f));
    CHECK(w[2] == doctest::Approx(0.5f));
    const BlendSpace one = makeSpace(true, {{3, 3}});
    one.weights({0, 0}, w);
    CHECK(w[0] == 1.0f);
}

TEST_CASE("BlendSpace: bad samples are refused") {
    std::string error;
    CHECK_FALSE(BlendSpace::create(false, {}, &error).has_value());
    const std::vector<glm::vec2> dup = {{1, 0}, {1, 0}};
    CHECK_FALSE(BlendSpace::create(true, dup, &error).has_value());
    const std::vector<glm::vec2> sameX = {{1, 0}, {1, 5}};
    CHECK_FALSE(BlendSpace::create(false, sameX, &error).has_value());
    const std::vector<glm::vec2> nan = {{std::nanf(""), 0}};
    CHECK_FALSE(BlendSpace::create(false, nan, &error).has_value());
}

TEST_CASE("BlendSpace: an animator blend state mixes clips by parameter and keeps them in phase") {
    const auto skeleton = makeSkeleton();
    AnimatorDesc desc;
    desc.parameters = {{"speed", AnimParamType::Float, 0.0f}};
    AnimLayerDesc base;
    base.name = "base";
    AnimStateDesc move;
    move.name = "move";
    move.blend.paramX = "speed";
    move.blend.samples = {{"idle", 0.0f, 0.0f}, {"run", 2.0f, 0.0f}};
    base.states = {move};
    desc.layers = {base};
    std::string error;
    auto animator = Animator::create(skeleton, {slide("idle", 0.0f, 1.0f), slide("run", 2.0f, 2.0f)}, desc, &error);
    REQUIRE_MESSAGE(animator != nullptr, error);

    animator->setFloat("speed", 2.0f); // run alone: 1 m/s
    REQUIRE(animator->update(0.5f));
    CHECK(animator->pose()[0].translation.x == doctest::Approx(0.5f));

    animator->setFloat("speed", 1.0f); // half and half: length 1.5 s, the phase carries over (0.5 / 2 = 0.25 -> 0.25 + 0.3 / 1.5)
    REQUIRE(animator->update(0.3f));
    const float phase = 0.25f + 0.3f / 1.5f;
    CHECK(animator->pose()[0].translation.x == doctest::Approx(phase).epsilon(1e-3));

    FrameStats stats;
    animator->reportStats(stats);
    CHECK(stats.counters().at("anim.blendspaces") > 0);
}

TEST_CASE("BlendSpace: an animator refuses blend states that refer to nothing") {
    const auto skeleton = makeSkeleton();
    AnimatorDesc desc;
    desc.parameters = {{"speed", AnimParamType::Float, 0.0f}};
    AnimLayerDesc base;
    base.name = "base";
    AnimStateDesc move;
    move.name = "move";
    move.blend.paramX = "nope";
    move.blend.samples = {{"run", 0.0f, 0.0f}};
    base.states = {move};
    desc.layers = {base};
    std::string error;
    CHECK(Animator::create(skeleton, {slide("run", 1.0f, 1.0f)}, desc, &error) == nullptr);
    CHECK_FALSE(error.empty());
    base.states[0].blend.paramX = "speed";
    base.states[0].blend.samples = {{"ghost", 0.0f, 0.0f}};
    desc.layers = {base};
    CHECK(Animator::create(skeleton, {slide("run", 1.0f, 1.0f)}, desc, &error) == nullptr);
}
