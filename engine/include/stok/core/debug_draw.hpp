#pragma once

#include "stok/core/export.hpp"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstdint>
#include <span>
#include <vector>

// Debug drawing (Task 7.2): game and engine code calls line(), box(), sphere() ... at any time; the renderer draws what has been
// collected (RenderView::debugLines / debugLinesOverlay). This is a CPU collector with no GPU in it, so physics, navigation and
// gameplay code can use it from `core` only (decision 047).
//
// Lifetime: a shape with duration 0 is shown for exactly one rendered frame. A shape with duration d stays until d seconds have
// passed. Call endFrame(dt) once per rendered frame AFTER the frame was rendered (it ages the shapes and drops the finished ones).
// Depth: DebugDepth::Test hides lines behind geometry, DebugDepth::Always draws them on top.
// Colours are 0..1 and used as shown on a display (sRGB values, alpha is a blend factor). One line = two vertices. Not thread-safe.

namespace stok {

// 16 bytes, read by shaders/debug_lines.slang: position, then colour as 8-bit RGBA with R in the low byte.
struct DebugVertex {
    float x = 0.0f, y = 0.0f, z = 0.0f;
    uint32_t rgba = 0xFFFFFFFFu;
};
static_assert(sizeof(DebugVertex) == 16);

enum class DebugDepth : uint8_t { Test, Always };

struct DebugDrawStats {
    int64_t linesSubmitted = 0; // accepted since creation (a persistent line counts once)
    int64_t linesDropped = 0;   // refused because the buffer was full or drawing was off
    int64_t shapes = 0;         // calls to line/box/sphere/... that were accepted (at least partly)
};

class STOK_API DebugDraw {
  public:
    static constexpr size_t DEFAULT_MAX_LINES = 200000;
    static uint32_t packColor(const glm::vec4 &color); // clamps to 0..1

    // ---- shapes (all in world space, metres)
    void line(const glm::vec3 &a, const glm::vec3 &b, const glm::vec4 &color = glm::vec4(1.0f), float duration = 0.0f, DebugDepth depth = DebugDepth::Test);
    void lineStrip(std::span<const glm::vec3> points, const glm::vec4 &color = glm::vec4(1.0f), bool closed = false, float duration = 0.0f, DebugDepth depth = DebugDepth::Test);
    void box(const glm::vec3 &min, const glm::vec3 &max, const glm::vec4 &color = glm::vec4(1.0f), float duration = 0.0f, DebugDepth depth = DebugDepth::Test);
    void obb(const glm::vec3 &center, const glm::vec3 &halfExtents, const glm::quat &rotation, const glm::vec4 &color = glm::vec4(1.0f), float duration = 0.0f, DebugDepth depth = DebugDepth::Test);
    // Three great circles (XY, YZ, XZ), `segments` lines each (at least 3).
    void sphere(const glm::vec3 &center, float radius, const glm::vec4 &color = glm::vec4(1.0f), int segments = 24, float duration = 0.0f, DebugDepth depth = DebugDepth::Test);
    void circle(const glm::vec3 &center, const glm::vec3 &normal, float radius, const glm::vec4 &color = glm::vec4(1.0f), int segments = 24, float duration = 0.0f, DebugDepth depth = DebugDepth::Test);
    // Two rings and four side lines around the segment a-b, plus a half circle in two planes at each end (a capsule's outline).
    void capsule(const glm::vec3 &a, const glm::vec3 &b, float radius, const glm::vec4 &color = glm::vec4(1.0f), int segments = 16, float duration = 0.0f, DebugDepth depth = DebugDepth::Test);
    void cross(const glm::vec3 &center, float halfSize, const glm::vec4 &color = glm::vec4(1.0f), float duration = 0.0f, DebugDepth depth = DebugDepth::Test);
    // A line with a four-line head at `to`; the head is headSize long (0.2 x the length when 0).
    void arrow(const glm::vec3 &from, const glm::vec3 &to, const glm::vec4 &color = glm::vec4(1.0f), float headSize = 0.0f, float duration = 0.0f, DebugDepth depth = DebugDepth::Test);
    // The columns of `transform` as red (x), green (y) and blue (z) lines of length `size` (scaled by the matrix).
    void axes(const glm::mat4 &transform, float size = 1.0f, float duration = 0.0f, DebugDepth depth = DebugDepth::Test);
    // A grid in the XZ plane at height `center.y`: `cells` x `cells` squares of `cellSize`.
    void grid(const glm::vec3 &center, float cellSize, int cells, const glm::vec4 &color = glm::vec4(0.5f, 0.5f, 0.5f, 1.0f), float duration = 0.0f, DebugDepth depth = DebugDepth::Test);
    // The 12 edges of a view frustum from its inverse view-projection matrix (reversed-Z, depth 0..1, as the engine's cameras make it).
    void frustum(const glm::mat4 &inverseViewProjection, const glm::vec4 &color = glm::vec4(1.0f), float duration = 0.0f, DebugDepth depth = DebugDepth::Test);

    // ---- frame handling
    // After the frame was rendered: ages every shape by dt seconds and drops those whose time is up. dt must be >= 0.
    void endFrame(float dt);
    void clear();

    // ---- what the renderer draws: pairs of vertices (one line each)
    std::span<const DebugVertex> depthTested() const { return tested_.vertices; }
    std::span<const DebugVertex> overlay() const { return overlay_.vertices; }
    size_t lineCount() const { return (tested_.vertices.size() + overlay_.vertices.size()) / 2; }

    // false: new shapes are refused (and counted as dropped); what is already collected stays until it expires
    void setEnabled(bool enabled) { enabled_ = enabled; }
    bool enabled() const { return enabled_; }
    // The most lines held at once (both depth modes together); a shape that does not fit completely is dropped completely.
    void setMaxLines(size_t maxLines) { maxLines_ = maxLines; }
    size_t maxLines() const { return maxLines_; }
    const DebugDrawStats &stats() const { return stats_; }

  private:
    struct Bucket {
        std::vector<DebugVertex> vertices;
        std::vector<float> remaining; // per line, seconds
    };
    bool reserve(size_t lines);
    void add(const glm::vec3 &a, const glm::vec3 &b, uint32_t color, float duration, DebugDepth depth);
    static void age(Bucket &bucket, float dt);

    Bucket tested_, overlay_;
    size_t maxLines_ = DEFAULT_MAX_LINES;
    bool enabled_ = true;
    bool warnedFull_ = false;
    DebugDrawStats stats_;
};

} // namespace stok
