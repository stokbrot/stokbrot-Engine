// Camera matrices (see stok/render/camera.hpp). Written out by hand instead of calling glm::perspective so the Vulkan y flip
// and the reversed depth are visible in one place, and tested in tests/render/camera_tests.cpp.
#include "stok/render/camera.hpp"

#include "stok/core/assert.hpp"

#include <cmath>

namespace stok {

glm::mat4 makeLookAt(const glm::vec3 &eye, const glm::vec3 &target, const glm::vec3 &up) {
    const glm::vec3 forward = glm::normalize(target - eye);
    const glm::vec3 right = glm::normalize(glm::cross(forward, up));
    const glm::vec3 realUp = glm::cross(right, forward);
    // rows: right, up, -forward (the camera looks down -Z); then move the eye to the origin
    glm::mat4 view(1.0f);
    view[0][0] = right.x;
    view[1][0] = right.y;
    view[2][0] = right.z;
    view[0][1] = realUp.x;
    view[1][1] = realUp.y;
    view[2][1] = realUp.z;
    view[0][2] = -forward.x;
    view[1][2] = -forward.y;
    view[2][2] = -forward.z;
    view[3][0] = -glm::dot(right, eye);
    view[3][1] = -glm::dot(realUp, eye);
    view[3][2] = glm::dot(forward, eye);
    return view;
}

glm::mat4 makePerspective(float fovY, float aspect, float nearPlane, float farPlane) {
    STOK_ASSERT(fovY > 0.0f && aspect > 0.0f && nearPlane > 0.0f && farPlane > nearPlane, "bad perspective parameters");
    const float f = 1.0f / std::tan(fovY * 0.5f);
    glm::mat4 projection(0.0f);
    projection[0][0] = f / aspect;
    projection[1][1] = -f; // Vulkan: +y is down
    // depth = (a * z + b) / -z with z the (negative) view-space depth: z = -near gives 1, z = -far gives 0
    projection[2][2] = nearPlane / (farPlane - nearPlane);
    projection[3][2] = nearPlane * farPlane / (farPlane - nearPlane);
    projection[2][3] = -1.0f; // w = -z
    return projection;
}

glm::mat4 makeOrthographic(float halfWidth, float halfHeight, float nearPlane, float farPlane) {
    STOK_ASSERT(halfWidth > 0.0f && halfHeight > 0.0f && farPlane > nearPlane, "bad orthographic parameters");
    glm::mat4 projection(1.0f);
    projection[0][0] = 1.0f / halfWidth;
    projection[1][1] = -1.0f / halfHeight; // Vulkan: +y is down
    projection[2][2] = 1.0f / (farPlane - nearPlane); // depth = (z + far) / (far - near): z = -near gives 1, z = -far gives 0
    projection[3][2] = farPlane / (farPlane - nearPlane);
    return projection;
}

glm::mat4 cameraView(const Camera &camera) { return makeLookAt(camera.position, camera.target, camera.up); }

glm::mat4 cameraProjection(const Camera &camera, float aspect) {
    return makePerspective(camera.fovY, aspect, camera.nearPlane, camera.farPlane);
}

glm::mat4 cameraViewProjection(const Camera &camera, float aspect) { return cameraProjection(camera, aspect) * cameraView(camera); }

glm::mat4 cameraViewProjectionInRect(const Camera &camera, float targetWidth, float targetHeight, float x, float y, float width, float height) {
    STOK_ASSERT(targetWidth > 0.0f && targetHeight > 0.0f && width > 0.0f && height > 0.0f, "bad viewport rectangle");
    // pixel = x + (ndc * 0.5 + 0.5) * width  and  ndc' = 2 * pixel / target - 1, so ndc' = scale * ndc + offset (y grows downwards in both)
    const float scaleX = width / targetWidth;
    const float scaleY = height / targetHeight;
    const float offsetX = (2.0f * x + width) / targetWidth - 1.0f;
    const float offsetY = (2.0f * y + height) / targetHeight - 1.0f;
    // clip.x' = scaleX * clip.x + offsetX * clip.w: after the divide by w that is scaleX * ndc.x + offsetX (column 3 multiplies w)
    glm::mat4 fit(1.0f);
    fit[0][0] = scaleX;
    fit[1][1] = scaleY;
    fit[3][0] = offsetX;
    fit[3][1] = offsetY;
    return fit * cameraViewProjection(camera, width / height);
}

} // namespace stok
