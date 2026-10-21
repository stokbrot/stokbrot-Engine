#pragma once

#include "stok/render/camera.hpp"

#include <cstdint>

// A free-flying debug camera for the player (Task 3.9). Player-only on purpose: the real cameras are entities (Phase 4),
// the editor camera is Task 6.2; this file goes away then. It reads the per-frame view of InputState once per rendered
// frame (never inside a tick), so mouse look does not wait for the simulation.
//
//   hold the right mouse button + move the mouse   look around
//   W / A / S / D                                  forward / left / back / right
//   E or Space / Q or LeftCtrl                     up / down (world Y)
//   LeftShift                                      4x faster
//   mouse wheel                                    speed up / down (x1.25 per notch)
//   gamepad 0: left stick move, right stick look, triggers up/down

namespace stok {
class CVarRegistry;
class FrameStats;
class InputState;
} // namespace stok

struct FlyCameraSettings {
    float speed = 3.0f;           // metres per second (camera.fly_speed)
    float sensitivity = 0.003f;   // radians per raw mouse count (camera.look_sensitivity)
    float stickTurnRate = 2.5f;   // radians per second at full right-stick deflection
};

void registerFlyCameraCVars(stok::CVarRegistry &registry);
FlyCameraSettings readFlyCameraSettings(const stok::CVarRegistry &registry);

class FlyCamera {
  public:
    explicit FlyCamera(const stok::Camera &start); // position and look direction from start.position -> start.target

    // Moves the camera by one frame of input; seconds is the frame's delta (clamped to 0.1 s so a hitch never teleports).
    void update(const stok::InputState &input, double seconds, const FlyCameraSettings &settings);

    stok::Camera camera() const; // fov and clip planes as in `start`
    bool moved() const { return movedFrames_ > 0; } // until then the scene's own camera is used unchanged
    bool looking() const { return looking_; } // the right mouse button is held: the player captures the pointer
    void publishStats(stok::FrameStats &stats) const;

  private:
    stok::Camera base_;
    glm::vec3 position_;
    float yaw_ = 0.0f;   // radians, 0 = looking down -Z, positive turns right (towards +X)
    float pitch_ = 0.0f; // radians, positive looks up, clamped just short of straight up/down
    float speedScale_ = 1.0f; // the mouse wheel's factor
    bool looking_ = false;
    int64_t movedFrames_ = 0;
};
