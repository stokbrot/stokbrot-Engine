#pragma once

#include "stok/core/export.hpp"

#include <glm/glm.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

// The navigation mesh (Task 7.10, decision 057): Recast builds a walkable polygon mesh from level triangles, Detour answers path and surface
// queries on it. No Recast or Detour type is visible here. Depends on `core` only.
//
// Units: metres, right-handed, Y up. Triangles must wind counter-clockwise seen from the walkable side, as everywhere in the engine (a floor
// seen from above is counter-clockwise, so its normal points up). The mesh is built for ONE agent size (radius, height, step height, slope):
// the walkable area is already shrunk by the radius, and floors with less than `agentHeight` of headroom are not walkable.
//
// A path query snaps the start and end to the mesh within `searchExtents` (half sizes around the point). The result says why a path is
// missing: the start or end is off the mesh, or the end is on a part of the mesh the start cannot reach (`Partial`: the points then lead to the
// closest reachable spot, which an agent may still walk to). Not thread-safe (one query object inside); build once, query from one thread.

namespace stok {

class FrameStats;

struct NavMeshConfig {
    float agentRadius = 0.4f;
    float agentHeight = 1.8f;
    float maxClimb = 0.4f; // the highest step an agent walks up (and down)
    float maxSlopeDegrees = 45.0f;
    float cellSize = 0.2f;   // xz voxel size; the mesh follows the level to about this accuracy (agentRadius / 2 or less)
    float cellHeight = 0.1f; // y voxel size
    int minRegionSize = 8;   // smaller isolated floor patches (in cells, per side) are dropped
    int mergeRegionSize = 20;
    float maxEdgeLength = 12.0f; // metres
    float maxEdgeError = 1.3f;   // cells
    float detailSampleDistance = 6.0f; // in cells; 0 or >= 0.9 cells, the height detail used by path points
    float detailSampleMaxError = 1.0f; // in cell heights
};

// Level geometry as an indexed triangle list. `addBox` appends the 12 triangles of an axis-aligned box with outward normals (floors, walls, stairs).
struct STOK_API NavGeometry {
    std::vector<float> vertices;    // x y z per vertex
    std::vector<uint32_t> indices;  // three per triangle
    uint32_t addVertex(const glm::vec3 &position);
    void addTriangle(uint32_t a, uint32_t b, uint32_t c);
    void addBox(const glm::vec3 &minCorner, const glm::vec3 &maxCorner);
    // A quad a-b-c-d, counter-clockwise seen from the side its normal points to (a ramp is a quad)
    void addQuad(const glm::vec3 &a, const glm::vec3 &b, const glm::vec3 &c, const glm::vec3 &d);
};

enum class NavPathStatus : uint8_t {
    Found,        // the points lead to (the snapped) end
    Partial,      // the end is not reachable from the start: the points lead to the closest reachable spot
    StartOffMesh, // no walkable surface within searchExtents of the start
    EndOffMesh,
    Failed, // the search itself failed (should not happen with a valid mesh)
};
STOK_API const char *navPathStatusName(NavPathStatus status);

struct NavPath {
    NavPathStatus status = NavPathStatus::Failed;
    std::vector<glm::vec3> points; // the corners to walk through, first = snapped start, last = snapped end (or closest spot)
    float length = 0.0f;
    bool found() const { return status == NavPathStatus::Found; }
};

struct NavQuery {
    glm::vec3 searchExtents{1.0f, 2.0f, 1.0f}; // half sizes of the box around start and end in which a walkable polygon is looked for
};

struct NavRayHit {
    bool blocked = false;  // the straight walk along the mesh from start to end leaves the mesh
    glm::vec3 point{0.0f}; // where it leaves (or the end when not blocked)
    float distance = 0.0f; // from the start to `point`
};

struct NavStats {
    int64_t polygons = 0;
    int64_t vertices = 0;
    int64_t buildMicros = 0;
    int64_t pathQueries = 0;
    int64_t pathsFound = 0;
    int64_t pathsPartial = 0;
    int64_t pathsFailed = 0; // off the mesh or failed
    int64_t rayQueries = 0;
    int64_t pointQueries = 0;
};

class STOK_API NavMesh {
  public:
    // Builds the mesh; returns null and sets `error` for bad input (no triangles, an index out of range, a non-finite vertex, a bad config, a grid
    // too large) or when the level has no walkable surface for this agent.
    static std::unique_ptr<NavMesh> build(std::span<const float> vertices, std::span<const uint32_t> indices, const NavMeshConfig &config, std::string *error);
    static std::unique_ptr<NavMesh> build(const NavGeometry &geometry, const NavMeshConfig &config, std::string *error);
    ~NavMesh();
    NavMesh(const NavMesh &) = delete;
    NavMesh &operator=(const NavMesh &) = delete;

    const NavMeshConfig &config() const;
    glm::vec3 boundsMin() const;
    glm::vec3 boundsMax() const;

    NavPath findPath(const glm::vec3 &start, const glm::vec3 &end, const NavQuery &query = {}) const;
    // The closest point on the mesh within the extents of `position`; nullopt when there is none.
    std::optional<glm::vec3> nearestPoint(const glm::vec3 &position, const glm::vec3 &searchExtents = {1.0f, 2.0f, 1.0f}) const;
    // Walks the straight line start -> end along the mesh and reports where it leaves it. Both points are snapped like in findPath; a start off the
    // mesh counts as blocked at the start.
    NavRayHit raycast(const glm::vec3 &start, const glm::vec3 &end, const NavQuery &query = {}) const;

    NavStats stats() const;
    void reportStats(FrameStats &frameStats) const;

  private:
    NavMesh();
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace stok
