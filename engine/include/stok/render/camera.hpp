#pragma once

#include "stok/core/export.hpp"

#include <glm/glm.hpp>

// Camera math (Task 2.8). Every matrix here follows docs/CONVENTIONS.md: right-handed, Y up, the camera looks down -Z,
// column-major (GLM). The projections produce Vulkan clip space directly: y points DOWN (so the picture is upright and a
// counter-clockwise triangle stays counter-clockwise on screen) and depth is REVERSED-Z, 0..1 with the near plane at 1 and the
// far plane at 0 (the depth test is GREATER, the depth buffer is cleared to 0). Nothing else in the engine flips y or depth.
//
//   Camera camera{.position = {0, 2, 5}, .target = {0, 0, 0}};
//   glm::mat4 viewProjection = cameraViewProjection(camera, width / float(height));   // world -> clip

namespace stok {

// World -> view: the eye moves to the origin and looks down -Z, `up` is only a hint (it must not be parallel to the view direction).
STOK_API glm::mat4 makeLookAt(const glm::vec3 &eye, const glm::vec3 &target, const glm::vec3 &up = {0.0f, 1.0f, 0.0f});

// View -> clip. fovY is the full vertical field of view in radians; aspect = width / height; 0 < nearPlane < farPlane.
STOK_API glm::mat4 makePerspective(float fovY, float aspect, float nearPlane, float farPlane);
// View -> clip for a box that is 2*halfWidth wide and 2*halfHeight tall, from nearPlane to farPlane in front of the eye.
STOK_API glm::mat4 makeOrthographic(float halfWidth, float halfHeight, float nearPlane, float farPlane);

struct Camera {
    glm::vec3 position{0.0f, 0.0f, 5.0f};
    glm::vec3 target{0.0f, 0.0f, 0.0f};
    glm::vec3 up{0.0f, 1.0f, 0.0f};
    float fovY = 1.0471976f; // 60 degrees, radians
    float nearPlane = 0.1f;
    float farPlane = 100.0f;
};

STOK_API glm::mat4 cameraView(const Camera &camera);
STOK_API glm::mat4 cameraProjection(const Camera &camera, float aspect);
STOK_API glm::mat4 cameraViewProjection(const Camera &camera, float aspect); // projection * view

// Task 6.2: the picture of `camera` as it would fill the pixel rectangle (x, y, width, height) of a target of targetWidth x targetHeight pixels
// (row 0 at the top), drawn into that whole target: the projection of the rectangle's aspect, then shifted and scaled in clip space so the
// rectangle's corners land on the rectangle's pixels. A point in front of the camera ends up at the same pixel as if a viewport of just that
// rectangle had been rendered and placed there. This is how the editor shows the scene in a panel without a render target of its own
// (decision 042). Pixels outside the rectangle show more of the world around the picture.
STOK_API glm::mat4 cameraViewProjectionInRect(const Camera &camera, float targetWidth, float targetHeight, float x, float y, float width, float height);

} // namespace stok
