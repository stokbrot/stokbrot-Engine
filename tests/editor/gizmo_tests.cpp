// The viewport's transform handles (Task 6.5): where a handle is on the screen and what a drag from one known pixel to another does.
// No window and no GPU.
#include "gizmo.hpp"

#include "stok/render/camera.hpp"

#include <doctest/doctest.h>

namespace {

using namespace stok;
using namespace stok::editor;

constexpr float WIDTH = 800.0f;
constexpr float HEIGHT = 600.0f;

GizmoView makeView() {
    Camera camera;
    camera.position = {2.0f, 3.0f, 8.0f};
    camera.target = {0.0f, 0.0f, 0.0f};
    GizmoView view;
    view.viewProjection = cameraViewProjection(camera, WIDTH / HEIGHT);
    view.cameraPosition = camera.position;
    view.targetSize = {WIDTH, HEIGHT};
    return view;
}

glm::vec2 pixelOf(const GizmoView &view, const glm::vec3 &world) {
    const std::optional<glm::vec2> pixel = projectToPixel(view, world);
    REQUIRE(pixel.has_value());
    return *pixel;
}

} // namespace

TEST_CASE("Gizmo: a pixel's ray passes through the world points that project onto it") {
    const GizmoView view = makeView();
    for (const glm::vec3 point : {glm::vec3(0, 0, 0), glm::vec3(1, 2, -3), glm::vec3(-2, 0.5f, 1)}) {
        const glm::vec2 pixel = pixelOf(view, point);
        const Ray ray = rayFromPixel(view, pixel);
        // the closest point of the ray to `point` is `point`
        const float t = glm::dot(point - ray.origin, ray.direction);
        CHECK(glm::length(ray.origin + ray.direction * t - point) < 1e-3f);
    }
    CHECK_FALSE(projectToPixel(view, glm::vec3(2.0f, 3.0f, 20.0f)).has_value()); // behind the camera
}

TEST_CASE("Gizmo: closest point of a ray to an axis, planes and segments") {
    const Ray ray{{0.0f, 0.0f, 10.0f}, {0.0f, 0.0f, -1.0f}};
    CHECK(axisParameter(ray, {0.0f, 1.0f, 0.0f}, {1.0f, 0.0f, 0.0f}) == doctest::Approx(0.0f));
    const Ray sideways{{3.0f, 5.0f, 0.0f}, {0.0f, -1.0f, 0.0f}};
    CHECK(axisParameter(sideways, {0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}) == doctest::Approx(3.0f));
    CHECK(axisParameter(sideways, {0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}) == doctest::Approx(0.0f)); // parallel: no answer
    const std::optional<glm::vec3> hit = rayPlane(ray, {0.0f, 0.0f, 2.0f}, {0.0f, 0.0f, 1.0f});
    REQUIRE(hit.has_value());
    CHECK(hit->z == doctest::Approx(2.0f));
    CHECK_FALSE(rayPlane(ray, {0.0f, 0.0f, 20.0f}, {0.0f, 0.0f, 1.0f}).has_value()); // behind the ray
    CHECK(distanceToSegment({5.0f, 3.0f}, {0.0f, 0.0f}, {10.0f, 0.0f}) == doctest::Approx(3.0f));
    CHECK(distanceToSegment({-4.0f, 3.0f}, {0.0f, 0.0f}, {10.0f, 0.0f}) == doctest::Approx(5.0f));
}

TEST_CASE("Gizmo: translate follows the pointer along the axis it grabbed") {
    const GizmoView view = makeView();
    Gizmo gizmo;
    gizmo.mode = GizmoMode::Translate;
    GizmoTarget target;
    target.position = {1.0f, 0.5f, 0.0f};

    CHECK(gizmo.hover(view, target, {5.0f, 5.0f}) == -1);
    for (int axis = 0; axis < 3; ++axis) {
        CAPTURE(axis);
        const std::vector<glm::vec3> handle = gizmo.handle(view, target, axis);
        REQUIRE(handle.size() == 2);
        const glm::vec3 middle = (handle[0] + handle[1]) * 0.5f;
        CHECK(gizmo.hover(view, target, pixelOf(view, middle)) == axis);
    }
    // grab the X handle in its middle, drag until the pointer is over the world point (4, 0.5, 0)
    const std::vector<glm::vec3> handle = gizmo.handle(view, target, 0);
    const glm::vec3 middle = (handle[0] + handle[1]) * 0.5f;
    REQUIRE(gizmo.begin(view, target, pixelOf(view, middle)));
    CHECK(gizmo.dragging());
    CHECK(gizmo.activeAxis() == 0);
    const std::optional<GizmoTarget> moved = gizmo.drag(view, pixelOf(view, {4.0f, 0.5f, 0.0f}));
    REQUIRE(moved.has_value());
    CHECK(moved->position.x == doctest::Approx(1.0f + (4.0f - middle.x)).epsilon(0.01));
    CHECK(moved->position.y == doctest::Approx(0.5f)); // only the grabbed axis moves
    CHECK(moved->position.z == doctest::Approx(0.0f));
    gizmo.end();
    CHECK_FALSE(gizmo.dragging());
    CHECK_FALSE(gizmo.drag(view, {100.0f, 100.0f}).has_value());
}

TEST_CASE("Gizmo: scale multiplies the scale on the grabbed axis by the ratio of the pointer's distances") {
    const GizmoView view = makeView();
    Gizmo gizmo;
    gizmo.mode = GizmoMode::Scale;
    GizmoTarget target;
    target.scale = {2.0f, 1.0f, 1.0f};
    const std::vector<glm::vec3> handle = gizmo.handle(view, target, 0);
    REQUIRE(handle.size() == 2);
    REQUIRE(gizmo.begin(view, target, pixelOf(view, handle[1]))); // the tip
    const glm::vec3 farther = handle[1] * 1.5f;                    // the target is at the origin: the pointer goes half as far again
    const std::optional<GizmoTarget> scaled = gizmo.drag(view, pixelOf(view, farther));
    REQUIRE(scaled.has_value());
    CHECK(scaled->scale.x == doctest::Approx(3.0f).epsilon(0.01));
    CHECK(scaled->scale.y == doctest::Approx(1.0f));
}

TEST_CASE("Gizmo: the centre box scales all three axes by the pointer's travel") {
    const GizmoView view = makeView();
    Gizmo gizmo;
    gizmo.mode = GizmoMode::Scale;
    GizmoTarget target;
    target.scale = {2.0f, 1.0f, 0.5f};
    const glm::vec2 center = pixelOf(view, target.position);
    CHECK(gizmo.hover(view, target, center + glm::vec2(3.0f, -3.0f)) == Gizmo::UNIFORM_HANDLE);
    gizmo.mode = GizmoMode::Translate; // the box belongs to the Scale tool
    CHECK(gizmo.hover(view, target, center + glm::vec2(3.0f, -3.0f)) != Gizmo::UNIFORM_HANDLE);
    gizmo.mode = GizmoMode::Scale;
    REQUIRE(gizmo.begin(view, target, center));
    CHECK(gizmo.activeAxis() == Gizmo::UNIFORM_HANDLE);
    const std::optional<GizmoTarget> grown = gizmo.drag(view, center + glm::vec2(50.0f, 0.0f)); // 50 px right: x1.5
    REQUIRE(grown.has_value());
    CHECK(grown->scale.x == doctest::Approx(3.0f));
    CHECK(grown->scale.y == doctest::Approx(1.5f));
    CHECK(grown->scale.z == doctest::Approx(0.75f)); // the proportions stay
    const std::optional<GizmoTarget> shrunk = gizmo.drag(view, center + glm::vec2(-50.0f, 30.0f)); // left and down: x(1 - 0.8)
    REQUIRE(shrunk.has_value());
    CHECK(shrunk->scale.x == doctest::Approx(0.4f));
    const std::optional<GizmoTarget> tiny = gizmo.drag(view, center + glm::vec2(-5000.0f, 0.0f)); // never zero or negative
    REQUIRE(tiny.has_value());
    CHECK(tiny->scale.x > 0.0f);
    CHECK(tiny->position == target.position);
}

TEST_CASE("Gizmo: the inspector's scale lock keeps the proportions") {
    const glm::vec3 before(2.0f, 1.0f, 0.5f);
    const glm::vec3 y = lockedUniformScale(before, {2.0f, 3.0f, 0.5f}); // Y x3
    CHECK(y.x == doctest::Approx(6.0f));
    CHECK(y.y == doctest::Approx(3.0f));
    CHECK(y.z == doctest::Approx(1.5f));
    const glm::vec3 x = lockedUniformScale(before, {1.0f, 1.0f, 0.5f}); // X halved
    CHECK(x == glm::vec3(1.0f, 0.5f, 0.25f));
    CHECK(lockedUniformScale(before, before) == before);                                    // nothing changed
    const glm::vec3 fromZero = lockedUniformScale({0.0f, 1.0f, 1.0f}, {2.0f, 1.0f, 1.0f}); // no ratio from zero: the others follow the value
    CHECK(fromZero == glm::vec3(2.0f, 2.0f, 2.0f));
}

TEST_CASE("Gizmo: rotate turns the entity by the angle the pointer travels around the ring") {
    const GizmoView view = makeView();
    Gizmo gizmo;
    gizmo.mode = GizmoMode::Rotate;
    const GizmoTarget target;
    const std::vector<glm::vec3> ring = gizmo.handle(view, target, 1); // around Y
    REQUIRE(ring.size() == 65);
    REQUIRE(gizmo.begin(view, target, pixelOf(view, ring[8])));
    CHECK(gizmo.activeAxis() == 1);
    const std::optional<GizmoTarget> turned = gizmo.drag(view, pixelOf(view, ring[24])); // a quarter turn on
    REQUIRE(turned.has_value());
    const glm::quat expected = glm::angleAxis(glm::radians(90.0f), glm::vec3(0, 1, 0));
    CHECK(std::abs(glm::dot(turned->rotation, expected)) == doctest::Approx(1.0f).epsilon(0.001));
    CHECK(turned->position == target.position);
}

TEST_CASE("Gizmo: snapValue rounds to the nearest step") {
    CHECK(snapValue(0.74f, 0.5f) == doctest::Approx(0.5f));
    CHECK(snapValue(0.76f, 0.5f) == doctest::Approx(1.0f));
    CHECK(snapValue(-0.3f, 0.5f) == doctest::Approx(-0.5f));
    CHECK(snapValue(0.123f, 0.0f) == doctest::Approx(0.123f)); // no step: unchanged
}

TEST_CASE("Gizmo: a translate drag with snapping lands on the grid") {
    const GizmoView view = makeView();
    const GizmoTarget target;
    Gizmo gizmo;
    gizmo.mode = GizmoMode::Translate;
    const glm::vec3 tip = gizmo.handle(view, target, 0).back();
    const glm::vec2 grab = *projectToPixel(view, tip);
    REQUIRE(gizmo.begin(view, target, grab));
    gizmo.snap = {true, 0.5f, 0.2617994f, 0.1f};
    const std::optional<GizmoTarget> moved = gizmo.drag(view, grab + glm::vec2(13.0f, 0.0f));
    REQUIRE(moved.has_value());
    CHECK(std::fmod(std::abs(moved->position.x), 0.5f) == doctest::Approx(0.0f).epsilon(0.001));
}
