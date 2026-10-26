#include "editor_camera.hpp"

#include "stok/core/frame_stats.hpp"
#include "stok/core/profile.hpp"
#include "stok/platform/input.hpp"

#include <algorithm>
#include <cmath>

namespace stok::editor {

namespace {

constexpr float MAX_PITCH = 1.55f; // about 89 degrees: the look-at "up" hint must never be parallel to the view
constexpr float FAST_FACTOR = 4.0f;
constexpr float WHEEL_STEP = 1.25f;
constexpr float MIN_DISTANCE = 0.05f;
constexpr float MAX_DISTANCE = 5000.0f;

glm::vec3 forwardOf(float yaw, float pitch) {
    return {std::sin(yaw) * std::cos(pitch), std::sin(pitch), -std::cos(yaw) * std::cos(pitch)};
}

glm::vec3 rightOf(float yaw) { return {std::cos(yaw), 0.0f, std::sin(yaw)}; }

} // namespace

glm::vec3 EditorCamera::forward() const { return forwardOf(yaw_, pitch_); }

glm::vec3 EditorCamera::position() const { return pivot_ - forward() * distance_; }

void EditorCamera::reset(const glm::vec3 &eye, const glm::vec3 &target) {
    const glm::vec3 direction = target - eye;
    const float length = glm::length(direction);
    pivot_ = target;
    grab_ = Grab::None;
    if (length < 1e-6f) { // no direction to keep: look down -Z from the eye
        pivot_ = eye + glm::vec3(0.0f, 0.0f, -1.0f);
        distance_ = 1.0f;
        yaw_ = 0.0f;
        pitch_ = 0.0f;
        return;
    }
    const glm::vec3 unit = direction / length;
    distance_ = std::clamp(length, MIN_DISTANCE, MAX_DISTANCE);
    yaw_ = std::atan2(unit.x, -unit.z);
    pitch_ = std::clamp(std::asin(std::clamp(unit.y, -1.0f, 1.0f)), -MAX_PITCH, MAX_PITCH);
    pivot_ = eye + forwardOf(yaw_, pitch_) * distance_; // the clamps may have moved it
}

void EditorCamera::focus(const glm::vec3 &center, float distance) {
    pivot_ = center;
    distance_ = std::clamp(distance, MIN_DISTANCE, MAX_DISTANCE);
    ++movedFrames_;
}

void EditorCamera::update(const InputState &input, bool hovered, double seconds, const EditorCameraSettings &settings) {
    STOK_PROFILE_ZONE("editor camera");
    using stok::Key;
    using stok::MouseButton;
    const float dt = static_cast<float>(std::clamp(seconds, 0.0, 0.1)); // a hitch never teleports the camera
    const glm::vec3 before = position();
    const float yawBefore = yaw_, pitchBefore = pitch_, distanceBefore = distance_;
    const glm::vec3 pivotBefore = pivot_;

    // a drag starts over the viewport and ends with its button
    const bool alt = input.down(Key::LeftAlt) || input.down(Key::RightAlt);
    if (grab_ == Grab::None && hovered) {
        if (input.pressed(MouseButton::Right)) {
            grab_ = Grab::Fly;
        } else if (input.pressed(MouseButton::Middle)) {
            grab_ = Grab::Pan;
        } else if (input.pressed(MouseButton::Left) && alt) {
            grab_ = Grab::Orbit;
        }
    }
    const bool held = (grab_ == Grab::Fly && input.down(MouseButton::Right)) || (grab_ == Grab::Pan && input.down(MouseButton::Middle)) ||
                      (grab_ == Grab::Orbit && input.down(MouseButton::Left));
    if (!held) {
        grab_ = Grab::None;
    }

    const float dx = input.mouseDeltaX(), dy = input.mouseDeltaY();
    switch (grab_) {
    case Grab::Fly: {
        const glm::vec3 eye = position();
        yaw_ += dx * settings.lookSensitivity;
        pitch_ = std::clamp(pitch_ - dy * settings.lookSensitivity, -MAX_PITCH, MAX_PITCH); // mouse y grows downwards
        yaw_ = std::remainder(yaw_, 6.2831853f);
        if (input.wheelY() != 0.0f) {
            speedScale_ = std::clamp(speedScale_ * std::pow(WHEEL_STEP, input.wheelY()), 0.01f, 100.0f);
        }
        const float speed = settings.flySpeed * speedScale_ * (input.down(Key::LeftShift) ? FAST_FACTOR : 1.0f);
        float f = (input.down(Key::W) ? 1.0f : 0.0f) - (input.down(Key::S) ? 1.0f : 0.0f);
        float r = (input.down(Key::D) ? 1.0f : 0.0f) - (input.down(Key::A) ? 1.0f : 0.0f);
        float u = (input.down(Key::E) ? 1.0f : 0.0f) - (input.down(Key::Q) ? 1.0f : 0.0f);
        glm::vec3 velocity = forward() * f + rightOf(yaw_) * r + glm::vec3(0.0f, u, 0.0f);
        if (const float length = glm::length(velocity); length > 1.0f) {
            velocity /= length; // diagonals are not faster
        }
        pivot_ = eye + velocity * speed * dt + forward() * distance_; // the eye stays where it is (plus the move), the view turns around it
        break;
    }
    case Grab::Orbit:
        yaw_ += dx * settings.lookSensitivity;
        pitch_ = std::clamp(pitch_ - dy * settings.lookSensitivity, -MAX_PITCH, MAX_PITCH);
        yaw_ = std::remainder(yaw_, 6.2831853f);
        break;
    case Grab::Pan: {
        const glm::vec3 right = rightOf(yaw_);
        const glm::vec3 up = glm::cross(right, forward());
        pivot_ += (-right * dx + up * dy) * settings.panSpeed * distance_;
        break;
    }
    case Grab::None:
        if (hovered && input.wheelY() != 0.0f) {
            distance_ = std::clamp(distance_ * std::pow(settings.zoomStep, input.wheelY()), MIN_DISTANCE, MAX_DISTANCE);
        }
        break;
    }

    if (position() != before || yaw_ != yawBefore || pitch_ != pitchBefore || distance_ != distanceBefore || pivot_ != pivotBefore) {
        ++movedFrames_;
    }
}

stok::Camera EditorCamera::camera() const {
    stok::Camera camera;
    camera.position = position();
    camera.target = pivot_;
    camera.up = {0.0f, 1.0f, 0.0f};
    camera.fovY = 1.0471976f;
    camera.nearPlane = 0.05f;
    camera.farPlane = 2000.0f;
    return camera;
}

void EditorCamera::publishStats(FrameStats &stats) const {
    const glm::vec3 eye = position();
    stats.setCounter("editor.camera.moved_frames", movedFrames_);
    stats.setCounter("editor.camera.position_mm.x", static_cast<int64_t>(std::lround(eye.x * 1000.0f)));
    stats.setCounter("editor.camera.position_mm.y", static_cast<int64_t>(std::lround(eye.y * 1000.0f)));
    stats.setCounter("editor.camera.position_mm.z", static_cast<int64_t>(std::lround(eye.z * 1000.0f)));
    stats.setCounter("editor.camera.yaw_mrad", static_cast<int64_t>(std::lround(yaw_ * 1000.0f)));
    stats.setCounter("editor.camera.pitch_mrad", static_cast<int64_t>(std::lround(pitch_ * 1000.0f)));
    stats.setCounter("editor.camera.distance_mm", static_cast<int64_t>(std::lround(distance_ * 1000.0f)));
}

} // namespace stok::editor
