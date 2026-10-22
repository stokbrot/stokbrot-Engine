#include "stok/core/debug_draw.hpp"

#include <doctest/doctest.h>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>

namespace {

using namespace stok;

glm::vec3 pos(const DebugVertex &v) { return {v.x, v.y, v.z}; }

} // namespace

TEST_CASE("DebugDraw: line packs the colour and lands in the depth bucket asked for") {
    DebugDraw draw;
    draw.line({0, 0, 0}, {1, 2, 3}, {1.0f, 0.5f, 0.0f, 1.0f});
    draw.line({0, 0, 0}, {0, 1, 0}, {0, 0, 1, 0.5f}, 0.0f, DebugDepth::Always);
    REQUIRE(draw.depthTested().size() == 2);
    REQUIRE(draw.overlay().size() == 2);
    CHECK(draw.lineCount() == 2);
    CHECK(pos(draw.depthTested()[1]) == glm::vec3(1, 2, 3));
    CHECK(draw.depthTested()[0].rgba == 0xFF0080FFu); // A B G R: 255, 0, 128 (0.5 rounds to 128), 255
    CHECK(draw.overlay()[0].rgba == 0x80FF0000u);
    CHECK(DebugDraw::packColor({2.0f, -1.0f, NAN, 1.0f}) == 0xFF0000FFu); // clamped; NaN reads as 0
}

TEST_CASE("DebugDraw: line counts of the shapes") {
    DebugDraw draw;
    auto added = [&](auto &&fn) {
        const size_t before = draw.lineCount();
        fn();
        return draw.lineCount() - before;
    };
    CHECK(added([&] { draw.box({0, 0, 0}, {1, 1, 1}); }) == 12);
    CHECK(added([&] { draw.obb({0, 0, 0}, {1, 1, 1}, glm::quat(1, 0, 0, 0)); }) == 12);
    CHECK(added([&] { draw.sphere({0, 0, 0}, 1.0f, glm::vec4(1.0f), 24); }) == 72);
    CHECK(added([&] { draw.sphere({0, 0, 0}, 1.0f, glm::vec4(1.0f), 1); }) == 9); // at least 3 segments
    CHECK(added([&] { draw.circle({0, 0, 0}, {0, 1, 0}, 1.0f, glm::vec4(1.0f), 16); }) == 16);
    CHECK(added([&] { draw.capsule({0, 0, 0}, {0, 2, 0}, 0.5f, glm::vec4(1.0f), 16); }) == 68);
    CHECK(added([&] { draw.cross({0, 0, 0}, 1.0f); }) == 3);
    CHECK(added([&] { draw.arrow({0, 0, 0}, {0, 0, 2}); }) == 5);
    CHECK(added([&] { draw.axes(glm::mat4(1.0f)); }) == 3);
    CHECK(added([&] { draw.grid({0, 0, 0}, 1.0f, 4); }) == 10);
    CHECK(added([&] { draw.frustum(glm::mat4(1.0f)); }) == 12);
    const glm::vec3 strip[] = {{0, 0, 0}, {1, 0, 0}, {1, 1, 0}};
    CHECK(added([&] { draw.lineStrip(strip); }) == 2);
    CHECK(added([&] { draw.lineStrip(strip, glm::vec4(1.0f), true); }) == 3);
    // degenerate input adds nothing
    CHECK(added([&] { draw.arrow({1, 1, 1}, {1, 1, 1}); }) == 0);
    CHECK(added([&] { draw.circle({0, 0, 0}, {0, 0, 0}, 1.0f); }) == 0);
    CHECK(added([&] { draw.grid({0, 0, 0}, 0.0f, 4); }) == 0);
    CHECK(added([&] { draw.lineStrip(std::span<const glm::vec3>(strip, 1)); }) == 0);
}

TEST_CASE("DebugDraw: a box has its 8 corners and 12 edges of the right length") {
    DebugDraw draw;
    draw.box({-1, 0, 2}, {1, 2, 5});
    const auto v = draw.depthTested();
    REQUIRE(v.size() == 24);
    float totalLength = 0.0f;
    for (size_t i = 0; i < v.size(); i += 2) {
        const float len = glm::length(pos(v[i + 1]) - pos(v[i]));
        totalLength += len;
        CHECK((std::abs(len - 2.0f) < 1e-5f || std::abs(len - 3.0f) < 1e-5f));
    }
    CHECK(totalLength == doctest::Approx(4 * 2.0f + 4 * 2.0f + 4 * 3.0f)); // x: 2, y: 2, z: 3
    for (const DebugVertex &vertex : v) {
        CHECK((vertex.x == -1.0f || vertex.x == 1.0f));
        CHECK((vertex.y == 0.0f || vertex.y == 2.0f));
        CHECK((vertex.z == 2.0f || vertex.z == 5.0f));
    }
}

TEST_CASE("DebugDraw: an oriented box is rotated about its centre") {
    DebugDraw draw;
    const glm::quat quarterTurnY = glm::angleAxis(glm::half_pi<float>(), glm::vec3(0, 1, 0));
    draw.obb({10, 0, 0}, {2, 1, 1}, quarterTurnY, glm::vec4(1.0f));
    float maxX = -1e9f, maxZ = -1e9f;
    for (const DebugVertex &v : draw.depthTested()) {
        maxX = std::max(maxX, v.x);
        maxZ = std::max(maxZ, v.z);
    }
    CHECK(maxX == doctest::Approx(11.0f)); // the long axis (2) now points along z
    CHECK(maxZ == doctest::Approx(2.0f));
}

TEST_CASE("DebugDraw: every point of a sphere and a capsule is at the radius") {
    DebugDraw draw;
    draw.sphere({1, 2, 3}, 2.5f);
    for (const DebugVertex &v : draw.depthTested()) {
        CHECK(glm::length(pos(v) - glm::vec3(1, 2, 3)) == doctest::Approx(2.5f));
    }
    draw.clear();
    CHECK(draw.lineCount() == 0);
    const glm::vec3 a(0, 0, 0), b(0, 3, 0);
    draw.capsule(a, b, 0.5f, glm::vec4(1.0f), 16);
    float lowest = 1e9f, highest = -1e9f;
    for (const DebugVertex &v : draw.depthTested()) {
        // the distance to the segment a-b is the radius
        const float t = std::clamp(v.y / 3.0f, 0.0f, 1.0f);
        CHECK(glm::length(pos(v) - glm::mix(a, b, t)) == doctest::Approx(0.5f).epsilon(1e-4));
        lowest = std::min(lowest, v.y);
        highest = std::max(highest, v.y);
    }
    CHECK(lowest == doctest::Approx(-0.5f)); // the caps reach a radius beyond each end
    CHECK(highest == doctest::Approx(3.5f));
}

TEST_CASE("DebugDraw: axes use red, green and blue along the matrix columns") {
    DebugDraw draw;
    const glm::mat4 t = glm::translate(glm::mat4(1.0f), glm::vec3(1, 2, 3)) * glm::mat4_cast(glm::angleAxis(glm::half_pi<float>(), glm::vec3(0, 0, 1)));
    draw.axes(t, 2.0f);
    const auto v = draw.depthTested();
    REQUIRE(v.size() == 6);
    CHECK(pos(v[0]) == glm::vec3(1, 2, 3));
    CHECK(v[1].x == doctest::Approx(1.0f)); // x axis rotated onto +y: (1, 2 + 2, 3)
    CHECK(v[1].y == doctest::Approx(4.0f));
    CHECK((v[0].rgba & 0xFFu) == 255u);
    CHECK(((v[2].rgba >> 8) & 0xFFu) == 255u);
    CHECK(((v[4].rgba >> 16) & 0xFFu) == 255u);
}

TEST_CASE("DebugDraw: a frustum of the identity matrix is the reversed-Z clip box") {
    DebugDraw draw;
    draw.frustum(glm::mat4(1.0f));
    for (const DebugVertex &v : draw.depthTested()) {
        CHECK(std::abs(v.x) == 1.0f);
        CHECK(std::abs(v.y) == 1.0f);
        CHECK((v.z == 0.0f || v.z == 1.0f));
    }
    DebugDraw broken;
    broken.frustum(glm::mat4(0.0f)); // w = 0: refused, counted
    CHECK(broken.lineCount() == 0);
    CHECK(broken.stats().linesDropped == 12);
}

TEST_CASE("DebugDraw: a shape lives for its duration in rendered frames and not longer") {
    DebugDraw draw;
    draw.line({0, 0, 0}, {1, 0, 0});                        // one frame
    draw.line({0, 1, 0}, {1, 1, 0}, glm::vec4(1.0f), 0.5f); // half a second
    draw.line({0, 2, 0}, {1, 2, 0}, glm::vec4(1.0f), 0.5f, DebugDepth::Always);
    CHECK(draw.lineCount() == 3);
    draw.endFrame(0.25f);
    CHECK(draw.lineCount() == 2);
    CHECK(draw.depthTested().size() == 2);
    CHECK(draw.depthTested()[0].y == 1.0f);
    draw.endFrame(0.25f);
    CHECK(draw.lineCount() == 0); // 0.5 - 0.25 - 0.25 = 0: finished
    draw.line({0, 0, 0}, {1, 0, 0}, glm::vec4(1.0f), 1.0f);
    draw.endFrame(-5.0f); // a negative dt ages nothing
    draw.endFrame(NAN);
    CHECK(draw.lineCount() == 1);
    draw.endFrame(1.0f);
    CHECK(draw.lineCount() == 0);
}

TEST_CASE("DebugDraw: a shape that does not fit is dropped whole and the buffer recovers") {
    DebugDraw draw;
    draw.setMaxLines(20);
    draw.box({0, 0, 0}, {1, 1, 1}); // 12
    CHECK(draw.lineCount() == 12);
    draw.box({0, 0, 0}, {2, 2, 2}); // 24 > 20: dropped whole
    CHECK(draw.lineCount() == 12);
    CHECK(draw.stats().linesDropped == 12);
    CHECK(draw.stats().linesSubmitted == 12);
    CHECK(draw.stats().shapes == 1);
    for (int i = 0; i < 8; ++i) {
        draw.line({0, 0, 0}, {0, 0, 1});
    }
    CHECK(draw.lineCount() == 20);
    draw.line({0, 0, 0}, {0, 0, 1});
    CHECK(draw.lineCount() == 20);
    draw.endFrame(0.016f);
    CHECK(draw.lineCount() == 0);
    draw.box({0, 0, 0}, {1, 1, 1});
    CHECK(draw.lineCount() == 12);
}

TEST_CASE("DebugDraw: disabled drawing refuses new shapes and keeps old ones") {
    DebugDraw draw;
    draw.line({0, 0, 0}, {1, 0, 0}, glm::vec4(1.0f), 1.0f);
    draw.setEnabled(false);
    draw.line({0, 0, 0}, {2, 0, 0});
    CHECK(draw.lineCount() == 1);
    CHECK(draw.stats().linesDropped == 1);
    draw.setEnabled(true);
    draw.line({0, 0, 0}, {2, 0, 0});
    CHECK(draw.lineCount() == 2);
}
