#pragma once

#include "stok/core/export.hpp"

#include <glm/vec2.hpp>

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

// Blend space maths (Task 13.3a, decision 130): samples at points of a 1D line or a 2D plane; weights(p) tells how much each sample counts at p.
//
//   * 1D: samples sorted by x; the two neighbours of p are blended linearly; outside the range the end sample plays alone.
//   * 2D: the points are triangulated once (Delaunay, brute force: blend spaces have a handful of samples); inside a triangle the weights are
//     its barycentric coordinates. Outside the hull (or with no triangle, e.g. collinear points) p is moved to the nearest point on an edge and
//     that edge's two samples share the weight.
//   * The weights are never negative, sum to 1, and a sample's own point gives that sample weight 1 and every other 0.

namespace stok {

class STOK_API BlendSpace {
  public:
    // At least one point; all points finite and distinct. nullopt and a message otherwise.
    static std::optional<BlendSpace> create(bool is2D, std::span<const glm::vec2> points, std::string *error = nullptr);

    bool is2D() const { return is2D_; }
    size_t sampleCount() const { return points_.size(); }
    size_t triangleCount() const { return triangles_.size(); }

    // out gets sampleCount() weights (indices as passed to create).
    void weights(glm::vec2 p, std::vector<float> &out) const;

  private:
    bool is2D_ = false;
    std::vector<glm::vec2> points_;
    std::vector<std::array<uint32_t, 3>> triangles_;
    std::vector<uint32_t> order_; // 1D: sample indices sorted by x
};

} // namespace stok
