#include "stok/anim/blend_space.hpp"

#include "stok/core/profile.hpp"

#include <glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace stok {

namespace {

using Tri = std::array<uint32_t, 3>;

float cross(glm::vec2 a, glm::vec2 b) { return a.x * b.y - a.y * b.x; }

float area2(glm::vec2 a, glm::vec2 b, glm::vec2 c) { return cross(b - a, c - a); }

// > 0 when d lies strictly inside the circle through a, b, c (counter-clockwise)
float inCircle(glm::vec2 a, glm::vec2 b, glm::vec2 c, glm::vec2 d) {
    const glm::vec2 A = a - d, B = b - d, C = c - d;
    return (A.x * A.x + A.y * A.y) * cross(B, C) - (B.x * B.x + B.y * B.y) * cross(A, C) + (C.x * C.x + C.y * C.y) * cross(A, B);
}

// do the segments p0-p1 and q0-q1 cross in their interiors?
bool properCross(glm::vec2 p0, glm::vec2 p1, glm::vec2 q0, glm::vec2 q1) {
    const float d1 = area2(p0, p1, q0), d2 = area2(p0, p1, q1), d3 = area2(q0, q1, p0), d4 = area2(q0, q1, p1);
    return ((d1 > 0.0f) != (d2 > 0.0f)) && d1 != 0.0f && d2 != 0.0f && ((d3 > 0.0f) != (d4 > 0.0f)) && d3 != 0.0f && d4 != 0.0f;
}

bool strictlyInside(glm::vec2 a, glm::vec2 b, glm::vec2 c, glm::vec2 p) {
    const float s = area2(a, b, c) > 0.0f ? 1.0f : -1.0f;
    return s * area2(a, b, p) > 0.0f && s * area2(b, c, p) > 0.0f && s * area2(c, a, p) > 0.0f;
}

bool overlap(const std::vector<glm::vec2> &pts, const Tri &t, const Tri &u) {
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            if (properCross(pts[t[i]], pts[t[(i + 1) % 3]], pts[u[j]], pts[u[(j + 1) % 3]])) {
                return true;
            }
        }
        if (strictlyInside(pts[u[0]], pts[u[1]], pts[u[2]], pts[t[i]]) || strictlyInside(pts[t[0]], pts[t[1]], pts[t[2]], pts[u[i]])) {
            return true;
        }
    }
    return false;
}

// closest point on segment a-b to p: the parameter t in [0, 1]
float closestOnSegment(glm::vec2 a, glm::vec2 b, glm::vec2 p) {
    const glm::vec2 ab = b - a;
    const float len2 = glm::dot(ab, ab);
    return len2 > 0.0f ? std::clamp(glm::dot(p - a, ab) / len2, 0.0f, 1.0f) : 0.0f;
}

} // namespace

std::optional<BlendSpace> BlendSpace::create(bool is2D, std::span<const glm::vec2> points, std::string *error) {
    auto fail = [&](const std::string &message) -> std::optional<BlendSpace> {
        if (error != nullptr) {
            *error = "blend space: " + message;
        }
        return std::nullopt;
    };
    if (points.empty()) {
        return fail("needs at least one sample");
    }
    for (size_t i = 0; i < points.size(); ++i) {
        if (!std::isfinite(points[i].x) || !std::isfinite(points[i].y)) {
            return fail("a sample point is not finite");
        }
        for (size_t j = 0; j < i; ++j) {
            if (points[i] == points[j] || (!is2D && points[i].x == points[j].x)) {
                return fail("two samples share a point");
            }
        }
    }
    BlendSpace space;
    space.is2D_ = is2D;
    space.points_.assign(points.begin(), points.end());
    const uint32_t n = static_cast<uint32_t>(points.size());
    if (!is2D) {
        space.order_.resize(n);
        for (uint32_t i = 0; i < n; ++i) {
            space.order_[i] = i;
        }
        std::sort(space.order_.begin(), space.order_.end(), [&](uint32_t a, uint32_t b) { return points[a].x < points[b].x; });
        return space;
    }
    for (uint32_t i = 0; i < n; ++i) {
        for (uint32_t j = i + 1; j < n; ++j) {
            for (uint32_t k = j + 1; k < n; ++k) {
                const float a2 = area2(points[i], points[j], points[k]);
                if (a2 == 0.0f) {
                    continue;
                }
                Tri t = a2 > 0.0f ? Tri{i, j, k} : Tri{i, k, j}; // counter-clockwise
                bool empty = true;
                for (uint32_t m = 0; m < n && empty; ++m) {
                    empty = m == i || m == j || m == k || inCircle(points[t[0]], points[t[1]], points[t[2]], points[m]) <= 0.0f;
                }
                if (!empty) {
                    continue;
                }
                // cocircular points allow two triangulations: keep the first, drop what overlaps it
                const bool clash = std::any_of(space.triangles_.begin(), space.triangles_.end(), [&](const Tri &u) { return overlap(space.points_, t, u); });
                if (!clash) {
                    space.triangles_.push_back(t);
                }
            }
        }
    }
    return space;
}

void BlendSpace::weights(glm::vec2 p, std::vector<float> &out) const {
    STOK_PROFILE_ZONE("BlendSpace::weights");
    out.assign(points_.size(), 0.0f);
    if (points_.size() == 1) {
        out[0] = 1.0f;
        return;
    }
    if (!is2D_) {
        if (p.x <= points_[order_.front()].x) {
            out[order_.front()] = 1.0f;
        } else if (p.x >= points_[order_.back()].x) {
            out[order_.back()] = 1.0f;
        } else {
            size_t hi = 1;
            while (points_[order_[hi]].x < p.x) {
                ++hi;
            }
            const uint32_t a = order_[hi - 1], b = order_[hi];
            const float t = (p.x - points_[a].x) / (points_[b].x - points_[a].x);
            out[a] = 1.0f - t;
            out[b] = t;
        }
        return;
    }
    for (const Tri &t : triangles_) {
        const glm::vec2 a = points_[t[0]], b = points_[t[1]], c = points_[t[2]];
        const float total = area2(a, b, c);
        const float wa = area2(p, b, c) / total, wb = area2(a, p, c) / total, wc = area2(a, b, p) / total;
        constexpr float EPS = -1e-6f;
        if (wa >= EPS && wb >= EPS && wc >= EPS) {
            out[t[0]] = std::max(wa, 0.0f);
            out[t[1]] = std::max(wb, 0.0f);
            out[t[2]] = std::max(wc, 0.0f);
            const float sum = out[t[0]] + out[t[1]] + out[t[2]];
            out[t[0]] /= sum;
            out[t[1]] /= sum;
            out[t[2]] /= sum;
            return;
        }
    }
    // outside every triangle (or none): the nearest point on an edge, shared by that edge's two samples
    float best = std::numeric_limits<float>::max(), bestLen = best;
    uint32_t ba = 0, bb = 0;
    float bt = 0.0f;
    auto consider = [&](uint32_t i, uint32_t j) {
        const float t = closestOnSegment(points_[i], points_[j], p);
        const glm::vec2 q = points_[i] + (points_[j] - points_[i]) * t;
        const float d = glm::dot(p - q, p - q);
        const float len = glm::dot(points_[j] - points_[i], points_[j] - points_[i]);
        if (d < best - 1e-6f || (d <= best + 1e-6f && len < bestLen)) { // ties go to the shorter edge (neighbours on a line)
            best = d;
            bestLen = len;
            ba = i;
            bb = j;
            bt = t;
        }
    };
    if (triangles_.empty()) {
        for (uint32_t i = 0; i < points_.size(); ++i) {
            for (uint32_t j = i + 1; j < points_.size(); ++j) {
                consider(i, j);
            }
        }
    } else {
        for (const Tri &t : triangles_) {
            consider(t[0], t[1]);
            consider(t[1], t[2]);
            consider(t[2], t[0]);
        }
    }
    out[ba] += 1.0f - bt;
    out[bb] += bt;
}

} // namespace stok
