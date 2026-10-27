#include "gizmo.hpp"

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>

namespace stok::editor {

namespace {

constexpr int RING_SEGMENTS = 64;
constexpr float MIN_SCALE_PARAMETER = 0.05f; // of an axis length: a scale drag that starts closer to the origin has no ratio to go by

glm::vec3 axisVector(int axis) { return axis == 0 ? glm::vec3(1, 0, 0) : axis == 1 ? glm::vec3(0, 1, 0) : glm::vec3(0, 0, 1); }

// two unit vectors perpendicular to `axis` (and to each other) that depend on the axis only, so differences of angles are real rotations
void ringBasis(const glm::vec3 &axis, glm::vec3 *u, glm::vec3 *w) {
    *u = glm::normalize(glm::cross(axis, std::abs(axis.y) < 0.9f ? glm::vec3(0, 1, 0) : glm::vec3(1, 0, 0)));
    *w = glm::cross(axis, *u);
}

float angleAround(const glm::vec3 &axis, const glm::vec3 &v) {
    glm::vec3 u, w;
    ringBasis(axis, &u, &w);
    return std::atan2(glm::dot(v, w), glm::dot(v, u));
}

} // namespace

Ray rayFromPixel(const GizmoView &view, glm::vec2 pixel) {
    const glm::mat4 inverse = glm::inverse(view.viewProjection);
    const float x = pixel.x / view.targetSize.x * 2.0f - 1.0f, y = pixel.y / view.targetSize.y * 2.0f - 1.0f;
    // reversed-Z: depth 1 is the near plane
    const glm::vec4 nearPoint = inverse * glm::vec4(x, y, 1.0f, 1.0f);
    const glm::vec4 farPoint = inverse * glm::vec4(x, y, 0.5f, 1.0f);
    const glm::vec3 a = glm::vec3(nearPoint) / nearPoint.w, b = glm::vec3(farPoint) / farPoint.w;
    return {a, glm::normalize(b - a)};
}

std::optional<glm::vec2> projectToPixel(const GizmoView &view, const glm::vec3 &world) {
    const glm::vec4 clip = view.viewProjection * glm::vec4(world, 1.0f);
    if (clip.w <= 1e-6f) {
        return std::nullopt;
    }
    return glm::vec2((clip.x / clip.w * 0.5f + 0.5f) * view.targetSize.x, (clip.y / clip.w * 0.5f + 0.5f) * view.targetSize.y);
}

float axisParameter(const Ray &ray, const glm::vec3 &origin, const glm::vec3 &axis) {
    // closest points of two lines: p = origin + s * axis, q = ray.origin + t * ray.direction (the ray's direction is a unit vector)
    const glm::vec3 w = origin - ray.origin;
    const float a = glm::dot(axis, axis), b = glm::dot(axis, ray.direction);
    const float d = glm::dot(axis, w), e = glm::dot(ray.direction, w);
    const float denominator = a - b * b;
    if (std::abs(denominator) < 1e-6f) {
        return 0.0f;
    }
    return (b * e - d) / denominator;
}

std::optional<glm::vec3> rayPlane(const Ray &ray, const glm::vec3 &point, const glm::vec3 &normal) {
    const float denominator = glm::dot(normal, ray.direction);
    if (std::abs(denominator) < 1e-6f) {
        return std::nullopt;
    }
    const float t = glm::dot(normal, point - ray.origin) / denominator;
    if (t < 0.0f) {
        return std::nullopt;
    }
    return ray.origin + ray.direction * t;
}

float distanceToSegment(glm::vec2 point, glm::vec2 a, glm::vec2 b) {
    const glm::vec2 ab = b - a;
    const float lengthSquared = glm::dot(ab, ab);
    const float t = lengthSquared > 0.0f ? std::clamp(glm::dot(point - a, ab) / lengthSquared, 0.0f, 1.0f) : 0.0f;
    return glm::length(point - (a + ab * t));
}

float Gizmo::axisLength(const GizmoView &view, const glm::vec3 &origin) const {
    // metres per pixel at the origin's depth: where the rays of two neighbouring pixels meet the plane through the origin facing the camera
    const std::optional<glm::vec2> center = projectToPixel(view, origin);
    const glm::vec3 toOrigin = origin - view.cameraPosition;
    if (!center || glm::length(toOrigin) < 1e-4f) {
        return 1.0f;
    }
    const glm::vec3 normal = glm::normalize(toOrigin);
    const std::optional<glm::vec3> a = rayPlane(rayFromPixel(view, *center), origin, normal);
    const std::optional<glm::vec3> b = rayPlane(rayFromPixel(view, *center + glm::vec2(1.0f, 0.0f)), origin, normal);
    if (!a || !b) {
        return 1.0f;
    }
    return std::max(glm::length(*b - *a) * screenSize, 1e-4f);
}

glm::vec3 Gizmo::axisDirection(const GizmoTarget &target, int axis) const {
    const glm::vec3 base = axisVector(axis);
    return mode == GizmoMode::Scale ? glm::normalize(target.rotation * base) : base;
}

std::vector<glm::vec3> Gizmo::handle(const GizmoView &view, const GizmoTarget &target, int axis) const {
    const float length = axisLength(view, target.position);
    const glm::vec3 direction = axisDirection(target, axis);
    std::vector<glm::vec3> points;
    if (mode == GizmoMode::Rotate) {
        glm::vec3 u, w;
        ringBasis(direction, &u, &w);
        for (int i = 0; i <= RING_SEGMENTS; ++i) {
            const float angle = glm::two_pi<float>() * static_cast<float>(i) / static_cast<float>(RING_SEGMENTS);
            points.push_back(target.position + (u * std::cos(angle) + w * std::sin(angle)) * length * 0.8f);
        }
    } else {
        points = {target.position, target.position + direction * length};
    }
    return points;
}

glm::vec3 lockedUniformScale(const glm::vec3 &before, const glm::vec3 &edited) {
    int changed = -1;
    for (int i = 0; i < 3; ++i) {
        if (edited[i] != before[i]) {
            changed = i;
            break;
        }
    }
    if (changed < 0) {
        return edited;
    }
    glm::vec3 result = edited;
    for (int i = 0; i < 3; ++i) {
        if (i != changed) {
            result[i] = before[changed] != 0.0f ? before[i] * (edited[changed] / before[changed]) : edited[changed];
        }
    }
    return result;
}

int Gizmo::hover(const GizmoView &view, const GizmoTarget &target, glm::vec2 mouse) const {
    if (mode == GizmoMode::Scale) {
        if (const std::optional<glm::vec2> center = projectToPixel(view, target.position)) {
            if (std::abs(mouse.x - center->x) <= centerHalfSize && std::abs(mouse.y - center->y) <= centerHalfSize) {
                return UNIFORM_HANDLE;
            }
        }
    }
    int best = -1;
    float bestDistance = pickRadius;
    for (int axis = 0; axis < 3; ++axis) {
        std::optional<glm::vec2> previous;
        for (const glm::vec3 &point : handle(view, target, axis)) {
            const std::optional<glm::vec2> pixel = projectToPixel(view, point);
            if (pixel && previous) {
                const float distance = distanceToSegment(mouse, *previous, *pixel);
                if (distance < bestDistance) {
                    bestDistance = distance;
                    best = axis;
                }
            }
            previous = pixel;
        }
    }
    return best;
}

bool Gizmo::begin(const GizmoView &view, const GizmoTarget &target, glm::vec2 mouse) {
    const int axis = hover(view, target, mouse);
    if (axis < 0) {
        return false;
    }
    if (axis == UNIFORM_HANDLE) { // all three axes by how far the pointer travels on the screen
        axis_ = axis;
        dragMode_ = mode;
        start_ = target;
        startMouse_ = mouse;
        return true;
    }
    const Ray ray = rayFromPixel(view, mouse);
    const glm::vec3 direction = axisDirection(target, axis);
    float parameter = 0.0f, angle = 0.0f;
    if (mode == GizmoMode::Rotate) {
        const std::optional<glm::vec3> hit = rayPlane(ray, target.position, direction);
        if (!hit) {
            return false;
        }
        angle = angleAround(direction, *hit - target.position);
    } else {
        parameter = axisParameter(ray, target.position, direction);
        if (mode == GizmoMode::Scale) {
            const float minimum = MIN_SCALE_PARAMETER * axisLength(view, target.position);
            if (std::abs(parameter) < minimum) {
                parameter = parameter < 0.0f ? -minimum : minimum;
            }
        }
    }
    axis_ = axis;
    dragMode_ = mode;
    start_ = target;
    direction_ = direction;
    startParameter_ = parameter;
    startAngle_ = angle;
    return true;
}

float snapValue(float value, float step) {
    return step > 0.0f ? std::round(value / step) * step : value;
}

std::optional<GizmoTarget> Gizmo::drag(const GizmoView &view, glm::vec2 mouse) {
    if (axis_ < 0) {
        return std::nullopt;
    }
    GizmoTarget result = start_;
    if (axis_ == UNIFORM_HANDLE) {
        const glm::vec2 travel = mouse - startMouse_;
        result.scale = start_.scale * std::max(1.0f + (travel.x - travel.y) * uniformSensitivity, 0.001f);
        if (snap.active) {
            for (int i = 0; i < 3; ++i) {
                result.scale[i] = std::max(snapValue(result.scale[i], snap.scale), snap.scale);
            }
        }
        return result;
    }
    const Ray ray = rayFromPixel(view, mouse);
    switch (dragMode_) {
    case GizmoMode::Translate:
        result.position = start_.position + direction_ * (axisParameter(ray, start_.position, direction_) - startParameter_);
        if (snap.active) { // the world coordinate on the dragged axis lands on the grid
            result.position[axis_] = snapValue(result.position[axis_], snap.move);
        }
        break;
    case GizmoMode::Scale: {
        const float ratio = axisParameter(ray, start_.position, direction_) / startParameter_;
        result.scale[axis_] = start_.scale[axis_] * std::max(ratio, 0.001f);
        if (snap.active) {
            result.scale[axis_] = std::max(snapValue(result.scale[axis_], snap.scale), snap.scale);
        }
        break;
    }
    case GizmoMode::Rotate: {
        const std::optional<glm::vec3> hit = rayPlane(ray, start_.position, direction_);
        if (!hit) {
            return std::nullopt;
        }
        float delta = angleAround(direction_, *hit - start_.position) - startAngle_;
        if (snap.active) {
            delta = snapValue(delta, snap.rotate);
        }
        result.rotation = glm::normalize(glm::angleAxis(delta, direction_) * start_.rotation);
        break;
    }
    }
    return result;
}

} // namespace stok::editor
