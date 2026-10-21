#include "fly_camera.hpp"

#include "stok/core/cvar.hpp"
#include "stok/core/frame_stats.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/platform/input.hpp"

#include <algorithm>
#include <cmath>
#include <string>

STOK_DEFINE_LOG_CATEGORY(Camera, "camera")

namespace {

constexpr float MAX_PITCH = 1.55f; // about 89 degrees: the look-at "up" hint must never be parallel to the view
constexpr float FAST_FACTOR = 4.0f;
constexpr float WHEEL_STEP = 1.25f;

glm::vec3 forwardOf(float yaw, float pitch) {
    return {std::sin(yaw) * std::cos(pitch), std::sin(pitch), -std::cos(yaw) * std::cos(pitch)};
}

} // namespace

void registerFlyCameraCVars(stok::CVarRegistry &registry) {
    if (registry.exists("camera.fly_speed")) {
        return;
    }
    const auto range = [](double low, double high) {
        return [low, high](const stok::CVarValue &value) -> std::string {
            const double v = std::get<double>(value);
            return (v >= low && v <= high) ? std::string() : "must be between " + std::to_string(low) + " and " + std::to_string(high);
        };
    };
    registry.add<double>("camera.fly_speed", 3.0, "Fly camera speed in metres per second (Task 3.9; LeftShift is 4x, the wheel scales it)",
                         stok::CVAR_NONE, range(0.01, 1000.0));
    registry.add<double>("camera.look_sensitivity", 0.003, "Fly camera mouse look in radians per raw mouse count (Task 3.9)", stok::CVAR_NONE,
                         range(0.00001, 0.1));
}

FlyCameraSettings readFlyCameraSettings(const stok::CVarRegistry &registry) {
    FlyCameraSettings settings;
    settings.speed = static_cast<float>(std::get<double>(registry.info("camera.fly_speed")->value));
    settings.sensitivity = static_cast<float>(std::get<double>(registry.info("camera.look_sensitivity")->value));
    return settings;
}

FlyCamera::FlyCamera(const stok::Camera &start) : base_(start), position_(start.position) {
    const glm::vec3 direction = start.target - start.position;
    const float length = glm::length(direction);
    if (length > 1e-6f) {
        const glm::vec3 forward = direction / length;
        yaw_ = std::atan2(forward.x, -forward.z);
        pitch_ = std::clamp(std::asin(std::clamp(forward.y, -1.0f, 1.0f)), -MAX_PITCH, MAX_PITCH);
    }
    STOK_LOG_INFO(Camera, "fly camera: hold the right mouse button to look, WASD to move, E/Q up/down, Shift faster, wheel changes speed");
}

void FlyCamera::update(const stok::InputState &input, double seconds, const FlyCameraSettings &settings) {
    STOK_PROFILE_ZONE("fly camera");
    using stok::Key;
    const float dt = static_cast<float>(std::clamp(seconds, 0.0, 0.1));
    const glm::vec3 before = position_;
    const float yawBefore = yaw_, pitchBefore = pitch_;

    // look
    looking_ = input.down(stok::MouseButton::Right);
    if (looking_) {
        yaw_ += input.mouseDeltaX() * settings.sensitivity;
        pitch_ -= input.mouseDeltaY() * settings.sensitivity; // mouse y grows downwards
    }
    const stok::StickValue look = input.rightStick(0);
    yaw_ += look.x * settings.stickTurnRate * dt;
    pitch_ += look.y * settings.stickTurnRate * dt;
    pitch_ = std::clamp(pitch_, -MAX_PITCH, MAX_PITCH);
    yaw_ = std::remainder(yaw_, 6.2831853f);

    // speed
    if (input.wheelY() != 0.0f) {
        speedScale_ = std::clamp(speedScale_ * std::pow(WHEEL_STEP, input.wheelY()), 0.01f, 100.0f);
    }
    const float speed = settings.speed * speedScale_ * (input.down(Key::LeftShift) ? FAST_FACTOR : 1.0f);

    // move: forward follows the view (flying), right stays horizontal, up is world Y
    const glm::vec3 forward = forwardOf(yaw_, pitch_);
    const glm::vec3 right{std::cos(yaw_), 0.0f, std::sin(yaw_)};
    const stok::StickValue move = input.leftStick(0);
    float f = move.y, r = move.x, u = input.rightTrigger(0) - input.leftTrigger(0);
    f += (input.down(Key::W) ? 1.0f : 0.0f) - (input.down(Key::S) ? 1.0f : 0.0f);
    r += (input.down(Key::D) ? 1.0f : 0.0f) - (input.down(Key::A) ? 1.0f : 0.0f);
    u += ((input.down(Key::E) || input.down(Key::Space)) ? 1.0f : 0.0f) - ((input.down(Key::Q) || input.down(Key::LeftCtrl)) ? 1.0f : 0.0f);
    glm::vec3 velocity = forward * f + right * r + glm::vec3(0.0f, u, 0.0f);
    if (const float length = glm::length(velocity); length > 1.0f) {
        velocity /= length; // diagonals are not faster
    }
    position_ += velocity * speed * dt;

    if (position_ != before || yaw_ != yawBefore || pitch_ != pitchBefore) {
        ++movedFrames_;
    }
}

stok::Camera FlyCamera::camera() const {
    stok::Camera camera = base_;
    camera.position = position_;
    camera.target = position_ + forwardOf(yaw_, pitch_);
    camera.up = {0.0f, 1.0f, 0.0f};
    return camera;
}

void FlyCamera::publishStats(stok::FrameStats &stats) const {
    stats.setCounter("camera.fly.moved_frames", movedFrames_);
    stats.setCounter("camera.position_mm.x", static_cast<int64_t>(std::lround(position_.x * 1000.0f)));
    stats.setCounter("camera.position_mm.y", static_cast<int64_t>(std::lround(position_.y * 1000.0f)));
    stats.setCounter("camera.position_mm.z", static_cast<int64_t>(std::lround(position_.z * 1000.0f)));
    stats.setCounter("camera.yaw_mrad", static_cast<int64_t>(std::lround(yaw_ * 1000.0f)));
    stats.setCounter("camera.pitch_mrad", static_cast<int64_t>(std::lround(pitch_ * 1000.0f)));
}
