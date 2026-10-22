#include "stok/core/debug_draw.hpp"

#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>

namespace stok {

STOK_DEFINE_LOG_CATEGORY(DebugDrawLog, "debug.draw")

namespace {

glm::vec3 anyPerpendicular(const glm::vec3 &n) {
    const glm::vec3 helper = std::abs(n.x) < 0.9f ? glm::vec3(1, 0, 0) : glm::vec3(0, 1, 0);
    return glm::normalize(glm::cross(n, helper));
}

} // namespace

uint32_t DebugDraw::packColor(const glm::vec4 &color) {
    auto channel = [](float v) { return static_cast<uint32_t>(std::lround(std::clamp(std::isfinite(v) ? v : 0.0f, 0.0f, 1.0f) * 255.0f)); };
    return channel(color.r) | (channel(color.g) << 8) | (channel(color.b) << 16) | (channel(color.a) << 24);
}

bool DebugDraw::reserve(size_t lines) {
    const size_t held = lineCount();
    if (!enabled_ || held + lines > maxLines_) {
        stats_.linesDropped += static_cast<int64_t>(lines);
        if (enabled_ && !warnedFull_) {
            warnedFull_ = true;
            STOK_LOG_WARN(DebugDrawLog, "the line buffer is full ({} lines); further shapes are dropped until lines expire (reported once)", maxLines_);
        }
        return false;
    }
    stats_.linesSubmitted += static_cast<int64_t>(lines);
    ++stats_.shapes;
    return true;
}

void DebugDraw::add(const glm::vec3 &a, const glm::vec3 &b, uint32_t color, float duration, DebugDepth depth) {
    Bucket &bucket = depth == DebugDepth::Test ? tested_ : overlay_;
    bucket.vertices.push_back({a.x, a.y, a.z, color});
    bucket.vertices.push_back({b.x, b.y, b.z, color});
    bucket.remaining.push_back(std::isfinite(duration) ? std::max(duration, 0.0f) : 0.0f);
}

void DebugDraw::line(const glm::vec3 &a, const glm::vec3 &b, const glm::vec4 &color, float duration, DebugDepth depth) {
    if (reserve(1)) {
        add(a, b, packColor(color), duration, depth);
    }
}

void DebugDraw::lineStrip(std::span<const glm::vec3> points, const glm::vec4 &color, bool closed, float duration, DebugDepth depth) {
    if (points.size() < 2) {
        return;
    }
    const bool close = closed && points.size() > 2;
    if (!reserve(points.size() - 1 + (close ? 1 : 0))) {
        return;
    }
    const uint32_t c = packColor(color);
    for (size_t i = 0; i + 1 < points.size(); ++i) {
        add(points[i], points[i + 1], c, duration, depth);
    }
    if (close) {
        add(points.back(), points.front(), c, duration, depth);
    }
}

void DebugDraw::box(const glm::vec3 &min, const glm::vec3 &max, const glm::vec4 &color, float duration, DebugDepth depth) {
    obb((min + max) * 0.5f, (max - min) * 0.5f, glm::quat(1, 0, 0, 0), color, duration, depth);
}

void DebugDraw::obb(const glm::vec3 &center, const glm::vec3 &half, const glm::quat &rotation, const glm::vec4 &color, float duration, DebugDepth depth) {
    if (!reserve(12)) {
        return;
    }
    glm::vec3 corner[8];
    for (int i = 0; i < 8; ++i) {
        const glm::vec3 local((i & 1) ? half.x : -half.x, (i & 2) ? half.y : -half.y, (i & 4) ? half.z : -half.z);
        corner[i] = center + rotation * local;
    }
    const uint32_t c = packColor(color);
    for (int i = 0; i < 8; ++i) {
        for (int bit = 1; bit <= 4; bit <<= 1) {
            if ((i & bit) == 0) {
                add(corner[i], corner[i | bit], c, duration, depth);
            }
        }
    }
}

namespace {

// `segments` lines around `center` in the plane with normal n; the helper of circle(), sphere() and capsule() (called after reserve())
template <typename Add> void ring(const glm::vec3 &center, const glm::vec3 &n, float radius, int segments, Add add) {
    const glm::vec3 u = anyPerpendicular(n) * radius;
    const glm::vec3 v = glm::cross(n, u);
    glm::vec3 previous = center + u;
    for (int i = 1; i <= segments; ++i) {
        const float angle = glm::two_pi<float>() * static_cast<float>(i) / static_cast<float>(segments);
        const glm::vec3 next = center + u * std::cos(angle) + v * std::sin(angle);
        add(previous, next);
        previous = next;
    }
}

} // namespace

void DebugDraw::circle(const glm::vec3 &center, const glm::vec3 &normal, float radius, const glm::vec4 &color, int segments, float duration, DebugDepth depth) {
    segments = std::max(segments, 3);
    if (glm::length(normal) < 1e-6f || !reserve(static_cast<size_t>(segments))) {
        return;
    }
    const uint32_t c = packColor(color);
    ring(center, glm::normalize(normal), radius, segments, [&](const glm::vec3 &a, const glm::vec3 &b) { add(a, b, c, duration, depth); });
}

void DebugDraw::sphere(const glm::vec3 &center, float radius, const glm::vec4 &color, int segments, float duration, DebugDepth depth) {
    segments = std::max(segments, 3);
    if (!reserve(static_cast<size_t>(segments) * 3)) {
        return;
    }
    const uint32_t c = packColor(color);
    for (const glm::vec3 &n : {glm::vec3(0, 0, 1), glm::vec3(1, 0, 0), glm::vec3(0, 1, 0)}) {
        ring(center, n, radius, segments, [&](const glm::vec3 &a, const glm::vec3 &b) { add(a, b, c, duration, depth); });
    }
}

void DebugDraw::capsule(const glm::vec3 &a, const glm::vec3 &b, float radius, const glm::vec4 &color, int segments, float duration, DebugDepth depth) {
    segments = std::max(segments, 4) & ~1; // even, so a half circle has segments / 2 lines
    if (!reserve(static_cast<size_t>(segments) * 4 + 4)) { // two rings, four side lines, four half circles
        return;
    }
    const glm::vec3 axis = b - a;
    const float length = glm::length(axis);
    const glm::vec3 up = length > 1e-6f ? axis / length : glm::vec3(0, 1, 0);
    const uint32_t c = packColor(color);
    const glm::vec3 u = anyPerpendicular(up) * radius;
    const glm::vec3 v = glm::cross(up, u);
    auto emit = [&](const glm::vec3 &p, const glm::vec3 &q) { add(p, q, c, duration, depth); };
    ring(a, up, radius, segments, emit);
    ring(b, up, radius, segments, emit);
    for (const glm::vec3 &side : {u, -u, v, -v}) {
        add(a + side, b + side, c, duration, depth);
    }
    const int half = segments / 2;
    for (int cap = 0; cap < 2; ++cap) {
        const glm::vec3 end = cap == 0 ? a : b;
        const glm::vec3 pole = cap == 0 ? -up : up;
        for (const glm::vec3 &across : {u, v}) {
            glm::vec3 previous = end + across;
            for (int i = 1; i <= half; ++i) {
                const float angle = glm::pi<float>() * static_cast<float>(i) / static_cast<float>(half); // across -> pole -> -across
                const glm::vec3 next = end + across * std::cos(angle) + pole * radius * std::sin(angle);
                emit(previous, next);
                previous = next;
            }
        }
    }
}

void DebugDraw::cross(const glm::vec3 &center, float h, const glm::vec4 &color, float duration, DebugDepth depth) {
    if (!reserve(3)) {
        return;
    }
    const uint32_t c = packColor(color);
    add(center - glm::vec3(h, 0, 0), center + glm::vec3(h, 0, 0), c, duration, depth);
    add(center - glm::vec3(0, h, 0), center + glm::vec3(0, h, 0), c, duration, depth);
    add(center - glm::vec3(0, 0, h), center + glm::vec3(0, 0, h), c, duration, depth);
}

void DebugDraw::arrow(const glm::vec3 &from, const glm::vec3 &to, const glm::vec4 &color, float headSize, float duration, DebugDepth depth) {
    const glm::vec3 d = to - from;
    const float length = glm::length(d);
    if (length < 1e-6f) {
        return;
    }
    if (!reserve(5)) {
        return;
    }
    const uint32_t c = packColor(color);
    add(from, to, c, duration, depth);
    const glm::vec3 dir = d / length;
    const float head = headSize > 0.0f ? headSize : length * 0.2f;
    const glm::vec3 u = anyPerpendicular(dir) * (head * 0.4f);
    const glm::vec3 v = glm::cross(dir, u);
    const glm::vec3 base = to - dir * head;
    for (const glm::vec3 &side : {u, -u, v, -v}) {
        add(to, base + side, c, duration, depth);
    }
}

void DebugDraw::axes(const glm::mat4 &t, float size, float duration, DebugDepth depth) {
    if (!reserve(3)) {
        return;
    }
    const glm::vec3 origin(t[3]);
    add(origin, origin + glm::vec3(t[0]) * size, packColor({1, 0, 0, 1}), duration, depth);
    add(origin, origin + glm::vec3(t[1]) * size, packColor({0, 1, 0, 1}), duration, depth);
    add(origin, origin + glm::vec3(t[2]) * size, packColor({0.2f, 0.4f, 1, 1}), duration, depth);
}

void DebugDraw::grid(const glm::vec3 &center, float cellSize, int cells, const glm::vec4 &color, float duration, DebugDepth depth) {
    if (cells < 1 || !(cellSize > 0.0f) || !reserve(static_cast<size_t>(cells + 1) * 2)) {
        return;
    }
    const uint32_t c = packColor(color);
    const float half = cellSize * static_cast<float>(cells) * 0.5f;
    for (int i = 0; i <= cells; ++i) {
        const float o = -half + cellSize * static_cast<float>(i);
        add(center + glm::vec3(o, 0, -half), center + glm::vec3(o, 0, half), c, duration, depth);
        add(center + glm::vec3(-half, 0, o), center + glm::vec3(half, 0, o), c, duration, depth);
    }
}

void DebugDraw::frustum(const glm::mat4 &inverseViewProjection, const glm::vec4 &color, float duration, DebugDepth depth) {
    glm::vec3 corner[8];
    for (int i = 0; i < 8; ++i) {
        const glm::vec4 ndc((i & 1) ? 1.0f : -1.0f, (i & 2) ? 1.0f : -1.0f, (i & 4) ? 1.0f : 0.0f, 1.0f); // bit 2 set: depth 1 = near (reversed-Z)
        const glm::vec4 world = inverseViewProjection * ndc;
        if (!std::isfinite(world.w) || std::abs(world.w) < 1e-12f) {
            stats_.linesDropped += 12;
            return;
        }
        corner[i] = glm::vec3(world) / world.w;
    }
    if (!reserve(12)) {
        return;
    }
    const uint32_t c = packColor(color);
    for (int i = 0; i < 8; ++i) {
        for (int bit = 1; bit <= 4; bit <<= 1) {
            if ((i & bit) == 0) {
                add(corner[i], corner[i | bit], c, duration, depth);
            }
        }
    }
}

void DebugDraw::age(Bucket &bucket, float dt) {
    size_t kept = 0;
    for (size_t i = 0; i < bucket.remaining.size(); ++i) {
        const float left = bucket.remaining[i] - dt;
        if (left <= 0.0f) {
            continue;
        }
        bucket.remaining[kept] = left;
        bucket.vertices[kept * 2] = bucket.vertices[i * 2];
        bucket.vertices[kept * 2 + 1] = bucket.vertices[i * 2 + 1];
        ++kept;
    }
    bucket.remaining.resize(kept);
    bucket.vertices.resize(kept * 2);
}

void DebugDraw::endFrame(float dt) {
    STOK_PROFILE_ZONE("DebugDraw::endFrame");
    dt = std::isfinite(dt) ? std::max(dt, 0.0f) : 0.0f;
    age(tested_, dt);
    age(overlay_, dt);
    if (lineCount() < maxLines_) {
        warnedFull_ = false;
    }
}

void DebugDraw::clear() {
    tested_ = {};
    overlay_ = {};
}

} // namespace stok
