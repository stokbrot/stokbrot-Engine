// The editor's viewport camera (Task 6.2): drags, flying, zooming and its pitch limit, driven with synthetic input and no window or GPU.
#include "editor_camera.hpp"

#include "stok/platform/input.hpp"

#include <doctest/doctest.h>

#include <cmath>

namespace {

using namespace stok;
using namespace stok::editor;

InputEvent keyDown(Key key) { InputEvent e; e.type = InputEventType::KeyDown; e.key = key; return e; }
InputEvent keyUp(Key key) { InputEvent e; e.type = InputEventType::KeyUp; e.key = key; return e; }
InputEvent mouseDown(MouseButton b) { InputEvent e; e.type = InputEventType::MouseButtonDown; e.mouseButton = b; return e; }
InputEvent mouseUp(MouseButton b) { InputEvent e; e.type = InputEventType::MouseButtonUp; e.mouseButton = b; return e; }
InputEvent mouseMove(float dx, float dy) { InputEvent e; e.type = InputEventType::MouseMove; e.dx = dx; e.dy = dy; return e; }
InputEvent wheel(float dy) { InputEvent e; e.type = InputEventType::MouseWheel; e.dy = dy; return e; }

constexpr double DT = 1.0 / 60.0;

// one rendered frame: apply the events, update the camera, end the frame
void frame(EditorCamera &camera, InputState &input, bool hovered, std::initializer_list<InputEvent> events = {}) {
    for (const InputEvent &event : events) {
        input.apply(event);
    }
    camera.update(input, hovered, DT, {});
    input.endFrame();
}

EditorCamera lookingDownMinusZ() {
    EditorCamera camera;
    camera.reset({0.0f, 2.0f, 5.0f}, {0.0f, 2.0f, 0.0f}); // forward is -Z
    return camera;
}

} // namespace

TEST_CASE("Editor camera: reset keeps the eye and looks at the target") {
    EditorCamera camera;
    camera.reset({1.0f, 2.0f, 3.0f}, {1.0f, 2.0f, -2.0f});
    CHECK(camera.position().x == doctest::Approx(1.0f));
    CHECK(camera.position().y == doctest::Approx(2.0f));
    CHECK(camera.position().z == doctest::Approx(3.0f));
    CHECK(camera.distance() == doctest::Approx(5.0f));
    CHECK(camera.forward().z == doctest::Approx(-1.0f));
    CHECK_FALSE(camera.moved());
}

TEST_CASE("Editor camera: a drag starts only over the viewport") {
    EditorCamera camera = lookingDownMinusZ();
    InputState input;
    frame(camera, input, /*hovered=*/false, {mouseDown(MouseButton::Right)});
    CHECK_FALSE(camera.grabbing());
    frame(camera, input, false, {mouseMove(100.0f, 0.0f)});
    CHECK_FALSE(camera.moved());
}

TEST_CASE("Editor camera: right drag looks around with the eye standing still") {
    EditorCamera camera = lookingDownMinusZ();
    const glm::vec3 eye = camera.position();
    InputState input;
    frame(camera, input, true, {mouseDown(MouseButton::Right)});
    CHECK(camera.grab() == EditorCamera::Grab::Fly);
    frame(camera, input, true, {mouseMove(100.0f, 0.0f)}); // 100 counts * 0.003 = 0.3 rad to the right
    CHECK(camera.yaw() == doctest::Approx(0.3f));
    CHECK(camera.position().x == doctest::Approx(eye.x).epsilon(1e-4));
    CHECK(camera.position().y == doctest::Approx(eye.y).epsilon(1e-4));
    CHECK(camera.position().z == doctest::Approx(eye.z).epsilon(1e-4));
    CHECK(camera.forward().x > 0.0f); // turned towards +X
    // the drag goes on when the pointer leaves the viewport, and ends with the button
    frame(camera, input, false, {mouseMove(0.0f, -100.0f)});
    CHECK(camera.pitch() == doctest::Approx(0.3f)); // moving the mouse up looks up
    CHECK(camera.grabbing());
    frame(camera, input, false, {mouseUp(MouseButton::Right)});
    CHECK_FALSE(camera.grabbing());
    CHECK(camera.moved());
}

TEST_CASE("Editor camera: pitch stops short of straight up and down") {
    EditorCamera camera = lookingDownMinusZ();
    InputState input;
    frame(camera, input, true, {mouseDown(MouseButton::Right)});
    frame(camera, input, true, {mouseMove(0.0f, -100000.0f)});
    CHECK(camera.pitch() < 1.5708f);
    CHECK(camera.pitch() > 1.4f);
    frame(camera, input, true, {mouseMove(0.0f, 200000.0f)});
    CHECK(camera.pitch() > -1.5708f);
    CHECK(camera.pitch() < -1.4f);
}

TEST_CASE("Editor camera: W flies along the view at the configured speed, Shift is four times as fast") {
    EditorCamera camera = lookingDownMinusZ();
    InputState input;
    frame(camera, input, true, {mouseDown(MouseButton::Right), keyDown(Key::W)});
    for (int i = 0; i < 59; ++i) {
        frame(camera, input, true);
    }
    // 60 frames of 1/60 s at 4 m/s: 4 m towards -Z (the first frame already moved)
    CHECK(camera.position().z == doctest::Approx(5.0f - 4.0f).epsilon(1e-3));
    frame(camera, input, true, {keyUp(Key::W)});
    const float z = camera.position().z;
    frame(camera, input, true);
    CHECK(camera.position().z == doctest::Approx(z)); // released: it stops
    // Shift
    frame(camera, input, true, {keyDown(Key::W), keyDown(Key::LeftShift)});
    CHECK(camera.position().z == doctest::Approx(z - 16.0f * static_cast<float>(DT)).epsilon(1e-3));
}

TEST_CASE("Editor camera: the keys do nothing without a fly drag") {
    EditorCamera camera = lookingDownMinusZ();
    InputState input;
    frame(camera, input, true, {keyDown(Key::W), keyDown(Key::D), keyDown(Key::E)});
    frame(camera, input, true);
    CHECK_FALSE(camera.moved());
}

TEST_CASE("Editor camera: diagonal flight is not faster") {
    EditorCamera camera = lookingDownMinusZ();
    InputState input;
    const glm::vec3 start = camera.position();
    frame(camera, input, true, {mouseDown(MouseButton::Right), keyDown(Key::W), keyDown(Key::D), keyDown(Key::E)});
    const float travelled = glm::length(camera.position() - start);
    CHECK(travelled == doctest::Approx(4.0f * static_cast<float>(DT)).epsilon(1e-3));
}

TEST_CASE("Editor camera: the wheel zooms towards the pivot and is clamped") {
    EditorCamera camera = lookingDownMinusZ();
    InputState input;
    const glm::vec3 pivot = camera.pivot();
    frame(camera, input, true, {wheel(1.0f)});
    CHECK(camera.distance() == doctest::Approx(5.0f * 0.85f));
    CHECK(camera.pivot().z == doctest::Approx(pivot.z)); // the pivot stays, the eye moves
    CHECK(camera.position().z == doctest::Approx(pivot.z + 5.0f * 0.85f));
    frame(camera, input, true, {wheel(-2.0f)});
    CHECK(camera.distance() == doctest::Approx(5.0f * 0.85f / (0.85f * 0.85f)));
    for (int i = 0; i < 200; ++i) {
        frame(camera, input, true, {wheel(10.0f)});
    }
    CHECK(camera.distance() == doctest::Approx(0.05f)); // never through the pivot
    frame(camera, input, false, {wheel(-100.0f)});
    CHECK(camera.distance() == doctest::Approx(0.05f)); // not over the viewport: the wheel is not ours
}

TEST_CASE("Editor camera: Alt and the left button orbit around the pivot at a constant distance") {
    EditorCamera camera = lookingDownMinusZ();
    InputState input;
    const glm::vec3 pivot = camera.pivot();
    frame(camera, input, true, {keyDown(Key::LeftAlt), mouseDown(MouseButton::Left)});
    CHECK(camera.grab() == EditorCamera::Grab::Orbit);
    frame(camera, input, true, {mouseMove(200.0f, 50.0f)});
    CHECK(glm::length(camera.position() - pivot) == doctest::Approx(5.0f).epsilon(1e-4));
    CHECK(camera.pivot().x == doctest::Approx(pivot.x));
    CHECK(camera.position().x < 0.0f); // turned right, so the eye went round to the left
    // the left button without Alt does not orbit
    EditorCamera other = lookingDownMinusZ();
    InputState plain;
    frame(other, plain, true, {mouseDown(MouseButton::Left)});
    CHECK_FALSE(other.grabbing());
}

TEST_CASE("Editor camera: the middle button pans in the view plane") {
    EditorCamera camera = lookingDownMinusZ();
    InputState input;
    frame(camera, input, true, {mouseDown(MouseButton::Middle)});
    CHECK(camera.grab() == EditorCamera::Grab::Pan);
    frame(camera, input, true, {mouseMove(100.0f, 0.0f)});
    // 100 counts * 0.0016 m per count per metre * 5 m = 0.8 m; dragging right moves the scene right, so the camera goes left
    CHECK(camera.pivot().x == doctest::Approx(-0.8f));
    CHECK(camera.pivot().y == doctest::Approx(2.0f));
    CHECK(camera.pivot().z == doctest::Approx(0.0f).epsilon(1e-4));
    CHECK(camera.distance() == doctest::Approx(5.0f));
    frame(camera, input, true, {mouseMove(0.0f, 100.0f)}); // dragging down moves the camera up
    CHECK(camera.pivot().y == doctest::Approx(2.8f));
}
