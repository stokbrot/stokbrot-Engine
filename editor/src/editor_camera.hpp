#pragma once

#include "stok/render/camera.hpp"

#include <cstdint>

namespace stok {
class FrameStats;
class InputState;
} // namespace stok

namespace stok::editor {

struct EditorCameraSettings {
    float flySpeed = 4.0f;        // metres per second while flying (LeftShift is 4x, the wheel scales it)
    float lookSensitivity = 0.003f; // radians per raw mouse count
    float panSpeed = 0.0016f;     // metres per raw mouse count per metre of distance to the pivot
    float zoomStep = 0.85f;       // the distance to the pivot is multiplied by this per wheel notch (towards the pivot)
};

// The camera of the viewport (Task 6.2): an orbit camera that also flies. It keeps a pivot, a distance, a yaw and a pitch; the eye sits `distance` behind
// the pivot. Nothing else in the editor moves it, and it is not the scene's camera entity.
//
//   hold the right mouse button + mouse    look around (fly): WASD forward/left/back/right, E/Q up/down, Shift 4x, wheel = speed
//   hold the middle mouse button + mouse   pan sideways and up/down
//   hold Alt + the left mouse button       orbit around the pivot
//   mouse wheel                            zoom towards / away from the pivot
//
// A drag starts only while the pointer is over the viewport (`hovered`) and goes on until its button is released wherever the pointer is; keys
// move the camera only during a fly drag, so typing in a text field never does.
//
//   EditorCamera camera;
//   camera.reset({0, 2, 6}, {0, 0, 0});
//   camera.update(input, viewportHovered, dt, settings);   // once per rendered frame, with that frame's input
//   Camera c = camera.camera();
class EditorCamera {
  public:
    enum class Grab { None, Fly, Pan, Orbit };

    // Looks from `eye` at `target`; the pivot is the target. Eye and target must differ.
    void reset(const glm::vec3 &eye, const glm::vec3 &target);

    // Editor round 1 (F in the viewport): keeps the view direction, makes `center` the pivot and moves the eye `distance` metres back from it.
    void focus(const glm::vec3 &center, float distance);

    void update(const InputState &input, bool hovered, double seconds, const EditorCameraSettings &settings);

    Grab grab() const { return grab_; }
    bool grabbing() const { return grab_ != Grab::None; } // the caller captures the pointer (relative mouse mode) while true
    bool moved() const { return movedFrames_ > 0; }

    glm::vec3 position() const;
    glm::vec3 forward() const;
    const glm::vec3 &pivot() const { return pivot_; }
    float distance() const { return distance_; }
    float yaw() const { return yaw_; }
    float pitch() const { return pitch_; }

    stok::Camera camera() const; // 60 degrees, near 0.05, far 2000

    // editor.camera.moved_frames, editor.camera.position_mm.x/y/z, editor.camera.yaw_mrad, .pitch_mrad, .distance_mm
    void publishStats(FrameStats &stats) const;

  private:
    glm::vec3 pivot_{0.0f};
    float distance_ = 5.0f;
    float yaw_ = 0.0f;   // radians, 0 = looking down -Z, positive turns right (towards +X)
    float pitch_ = 0.0f; // radians, positive looks up
    float speedScale_ = 1.0f;
    Grab grab_ = Grab::None;
    int64_t movedFrames_ = 0;
};

} // namespace stok::editor
