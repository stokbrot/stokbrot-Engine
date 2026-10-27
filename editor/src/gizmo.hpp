#pragma once

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <optional>
#include <vector>

namespace stok::editor {

// The transform handles of the viewport (Task 6.5) without any ImGui or GPU: the maths of where a handle is on the screen, which one the pointer
// is over and what a drag does to the entity. The viewport draws the same polylines (`handle`) and feeds the pointer in; tests do both with known
// screen positions.
//
// Pixels are those of the render target, row 0 at the top (what ImGui and the renderer's readback use); `viewProjection` maps the world to the
// Vulkan clip space of that whole target (cameraViewProjectionInRect), so a point lands on pixel ((x * 0.5 + 0.5) * width, (y * 0.5 + 0.5) * height).
//
//   Gizmo gizmo;
//   gizmo.mode = GizmoMode::Translate;
//   const int hovered = gizmo.hover(view, target, mouse);   // 0, 1, 2 = X, Y, Z; -1 = none
//   if (pressed) gizmo.begin(view, target, mouse);          // starts a drag when the pointer is over a handle
//   if (down) { if (auto moved = gizmo.drag(view, mouse)) apply(*moved); }   // the dragged target
//   else gizmo.end();

enum class GizmoMode { Translate, Rotate, Scale };

struct GizmoView {
    glm::mat4 viewProjection{1.0f};
    glm::vec3 cameraPosition{0.0f};
    glm::vec2 targetSize{1.0f};
};

struct Ray {
    glm::vec3 origin{0.0f};
    glm::vec3 direction{0.0f, 0.0f, -1.0f}; // unit length
};

// The world ray through a pixel (from the near plane into the scene).
Ray rayFromPixel(const GizmoView &view, glm::vec2 pixel);
// Where a world point is on the target; empty if it is behind the camera.
std::optional<glm::vec2> projectToPixel(const GizmoView &view, const glm::vec3 &world);
// The point of the line (origin, axis) closest to the ray, as a multiple of `axis`; 0 for a ray parallel to the line.
float axisParameter(const Ray &ray, const glm::vec3 &origin, const glm::vec3 &axis);
// Where the ray meets the plane; empty if it is parallel to it or the plane is behind the ray.
std::optional<glm::vec3> rayPlane(const Ray &ray, const glm::vec3 &point, const glm::vec3 &normal);
// Distance in pixels from `point` to the line segment a-b.
float distanceToSegment(glm::vec2 point, glm::vec2 a, glm::vec2 b);

// What the gizmo moves: the entity's world position and rotation, and its local scale.
struct GizmoTarget {
    glm::vec3 position{0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 scale{1.0f};
};

// The inspector's scale lock: `edited` is `before` with one component changed by the user; the result scales the other two by the same ratio, so the
// proportions stay. A component that was 0 cannot give a ratio and is set to the edited value.
glm::vec3 lockedUniformScale(const glm::vec3 &before, const glm::vec3 &edited);

// Round `value` to the nearest multiple of `step`; a step of 0 or less leaves it alone.
float snapValue(float value, float step);

// Snapping while a handle is dragged (the toolbar magnet; Ctrl inverts it). Move and scale steps are in metres and
// scale factor, the rotate step in radians.
struct SnapSettings {
    bool active = false;
    float move = 0.5f;
    float rotate = 0.2617994f; // 15 degrees
    float scale = 0.1f;
};

class Gizmo {
  public:
    SnapSettings snap;
    // Scale mode only: the box at the origin that scales all three axes together (hover and activeAxis return this instead of 0..2).
    static constexpr int UNIFORM_HANDLE = 3;
    float uniformSensitivity = 0.01f; // scale factor per pixel of pointer travel (right and up grow, left and down shrink)
    float centerHalfSize = 7.0f;      // pixels: half the side of the centre box
    GizmoMode mode = GizmoMode::Translate;
    float pickRadius = 7.0f;   // pixels around a handle that count as over it
    float screenSize = 110.0f; // how long an axis looks, in pixels

    // The world points of one handle (axis 0..2): a line from the origin for translate and scale, a ring around the axis for rotate.
    std::vector<glm::vec3> handle(const GizmoView &view, const GizmoTarget &target, int axis) const;
    // The axis whose handle is nearest to `mouse` within pickRadius, -1 for none; in Scale mode the centre box wins (UNIFORM_HANDLE).
    int hover(const GizmoView &view, const GizmoTarget &target, glm::vec2 mouse) const;

    // Starts dragging the hovered axis; false (and nothing started) if the pointer is over none.
    bool begin(const GizmoView &view, const GizmoTarget &target, glm::vec2 mouse);
    // The target as the pointer now drags it; empty while nothing is dragged or when the pointer's ray misses what is dragged against.
    std::optional<GizmoTarget> drag(const GizmoView &view, glm::vec2 mouse);
    void end() { axis_ = -1; }
    bool dragging() const { return axis_ >= 0; }
    int activeAxis() const { return axis_; }

  private:
    float axisLength(const GizmoView &view, const glm::vec3 &origin) const; // world units
    glm::vec3 axisDirection(const GizmoTarget &target, int axis) const;      // Scale: the entity's own axes, otherwise the world's

    int axis_ = -1;
    GizmoMode dragMode_ = GizmoMode::Translate;
    GizmoTarget start_;
    glm::vec3 direction_{1.0f, 0.0f, 0.0f};
    float startParameter_ = 0.0f;
    float startAngle_ = 0.0f;
    glm::vec2 startMouse_{0.0f};
};

} // namespace stok::editor
