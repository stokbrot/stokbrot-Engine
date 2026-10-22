#include "stok/nav/nav_mesh.hpp"

#include "stok/core/frame_stats.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"

#include <DetourNavMesh.h>
#include <DetourNavMeshBuilder.h>
#include <DetourNavMeshQuery.h>
#include <Recast.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <limits>

namespace stok {

STOK_DEFINE_LOG_CATEGORY(NavLog, "nav")

namespace {

constexpr int MAX_GRID_CELLS = 16'000'000; // 4000 x 4000 cells: a 800 m level at 0.2 m cells
constexpr int MAX_PATH_POLYS = 1024;
constexpr int MAX_STRAIGHT_POINTS = 512;
constexpr int MAX_SEARCH_NODES = 4096;
constexpr unsigned short WALK_FLAG = 1;

// Collects what Recast complains about, so a failed build can say why
struct BuildLog : rcContext {
    std::vector<std::string> problems;
    BuildLog() : rcContext(true) { enableTimer(false); }
    void doLog(const rcLogCategory category, const char *message, const int length) override {
        if (category != RC_LOG_PROGRESS) {
            problems.emplace_back(message, static_cast<size_t>(length));
        }
    }
};

template <typename T, void (*Free)(T *)>
struct RcDeleter {
    void operator()(T *p) const {
        if (p != nullptr) {
            Free(p);
        }
    }
};
using HeightfieldPtr = std::unique_ptr<rcHeightfield, RcDeleter<rcHeightfield, rcFreeHeightField>>;
using CompactPtr = std::unique_ptr<rcCompactHeightfield, RcDeleter<rcCompactHeightfield, rcFreeCompactHeightfield>>;
using ContourPtr = std::unique_ptr<rcContourSet, RcDeleter<rcContourSet, rcFreeContourSet>>;
using PolyMeshPtr = std::unique_ptr<rcPolyMesh, RcDeleter<rcPolyMesh, rcFreePolyMesh>>;
using DetailPtr = std::unique_ptr<rcPolyMeshDetail, RcDeleter<rcPolyMeshDetail, rcFreePolyMeshDetail>>;

bool fail(std::string *error, const std::string &message) {
    if (error != nullptr) {
        *error = message;
    }
    return false;
}

bool validConfig(const NavMeshConfig &c, std::string *error) {
    const auto ok = [](float v, float lo, float hi) { return std::isfinite(v) && v >= lo && v <= hi; };
    if (!ok(c.agentRadius, 0.0f, 10.0f) || !ok(c.agentHeight, 0.1f, 50.0f) || !ok(c.maxClimb, 0.0f, 10.0f) || !ok(c.maxSlopeDegrees, 0.0f, 89.0f) ||
        !ok(c.cellSize, 0.02f, 5.0f) || !ok(c.cellHeight, 0.02f, 5.0f) || c.minRegionSize < 0 || c.mergeRegionSize < 0 || !ok(c.maxEdgeLength, 0.0f, 1000.0f) ||
        !ok(c.maxEdgeError, 0.1f, 10.0f) || !ok(c.detailSampleDistance, 0.0f, 100.0f) || !ok(c.detailSampleMaxError, 0.0f, 100.0f) ||
        (c.detailSampleDistance != 0.0f && c.detailSampleDistance < 0.9f)) {
        return fail(error, "bad NavMeshConfig: radius 0..10, height 0.1..50, climb 0..10, slope 0..89, cell sizes 0.02..5, edge error 0.1..10, detail distance 0 or 0.9..100");
    }
    if (c.agentHeight < c.cellHeight * 3.0f) {
        return fail(error, "bad NavMeshConfig: agentHeight must be at least 3 cell heights");
    }
    return true;
}

} // namespace

// ---- NavGeometry

uint32_t NavGeometry::addVertex(const glm::vec3 &position) {
    vertices.push_back(position.x);
    vertices.push_back(position.y);
    vertices.push_back(position.z);
    return static_cast<uint32_t>(vertices.size() / 3 - 1);
}

void NavGeometry::addTriangle(uint32_t a, uint32_t b, uint32_t c) {
    indices.push_back(a);
    indices.push_back(b);
    indices.push_back(c);
}

void NavGeometry::addQuad(const glm::vec3 &a, const glm::vec3 &b, const glm::vec3 &c, const glm::vec3 &d) {
    const uint32_t ia = addVertex(a), ib = addVertex(b), ic = addVertex(c), id = addVertex(d);
    addTriangle(ia, ib, ic);
    addTriangle(ia, ic, id);
}

void NavGeometry::addBox(const glm::vec3 &lo, const glm::vec3 &hi) {
    const glm::vec3 p000{lo.x, lo.y, lo.z}, p100{hi.x, lo.y, lo.z}, p110{hi.x, hi.y, lo.z}, p010{lo.x, hi.y, lo.z};
    const glm::vec3 p001{lo.x, lo.y, hi.z}, p101{hi.x, lo.y, hi.z}, p111{hi.x, hi.y, hi.z}, p011{lo.x, hi.y, hi.z};
    addQuad(p010, p011, p111, p110); // +Y (top): seen from above counter-clockwise
    addQuad(p000, p100, p101, p001); // -Y
    addQuad(p001, p101, p111, p011); // +Z
    addQuad(p000, p010, p110, p100); // -Z
    addQuad(p100, p110, p111, p101); // +X
    addQuad(p000, p001, p011, p010); // -X
}

const char *navPathStatusName(NavPathStatus status) {
    switch (status) {
    case NavPathStatus::Found: return "found";
    case NavPathStatus::Partial: return "partial";
    case NavPathStatus::StartOffMesh: return "start_off_mesh";
    case NavPathStatus::EndOffMesh: return "end_off_mesh";
    case NavPathStatus::Failed: return "failed";
    }
    return "?";
}

// ---- NavMesh

struct NavMesh::Impl {
    NavMeshConfig config;
    dtNavMesh *navMesh = nullptr;
    dtNavMeshQuery *query = nullptr;
    dtQueryFilter filter;
    glm::vec3 boundsMin{0.0f}, boundsMax{0.0f};
    mutable NavStats stats;

    ~Impl() {
        dtFreeNavMeshQuery(query);
        dtFreeNavMesh(navMesh);
    }

    bool snap(const glm::vec3 &point, const glm::vec3 &extents, dtPolyRef &ref, glm::vec3 &snapped) const {
        float nearest[3] = {point.x, point.y, point.z};
        const float center[3] = {point.x, point.y, point.z};
        const float half[3] = {extents.x, extents.y, extents.z};
        ref = 0;
        if (dtStatusFailed(query->findNearestPoly(center, half, &filter, &ref, nearest)) || ref == 0) {
            return false;
        }
        snapped = {nearest[0], nearest[1], nearest[2]};
        return true;
    }
};

NavMesh::NavMesh() : impl_(std::make_unique<Impl>()) {}
NavMesh::~NavMesh() = default;

const NavMeshConfig &NavMesh::config() const {
    return impl_->config;
}
glm::vec3 NavMesh::boundsMin() const {
    return impl_->boundsMin;
}
glm::vec3 NavMesh::boundsMax() const {
    return impl_->boundsMax;
}

std::unique_ptr<NavMesh> NavMesh::build(const NavGeometry &geometry, const NavMeshConfig &config, std::string *error) {
    return build(geometry.vertices, geometry.indices, config, error);
}

std::unique_ptr<NavMesh> NavMesh::build(std::span<const float> vertices, std::span<const uint32_t> indices, const NavMeshConfig &config, std::string *error) {
    STOK_PROFILE_ZONE("NavMesh::build");
    const auto start = std::chrono::steady_clock::now();
    const auto failed = [&](const std::string &message) -> std::unique_ptr<NavMesh> {
        fail(error, message);
        return nullptr;
    };
    if (!validConfig(config, error)) {
        return nullptr;
    }
    if (vertices.size() < 9 || vertices.size() % 3 != 0 || indices.size() < 3 || indices.size() % 3 != 0) {
        return failed("a navigation mesh needs at least one triangle: vertices as x y z triples, indices in threes");
    }
    const int vertexCount = static_cast<int>(vertices.size() / 3);
    const int triangleCount = static_cast<int>(indices.size() / 3);
    for (const float v : vertices) {
        if (!std::isfinite(v)) {
            return failed("a vertex has a non-finite coordinate");
        }
    }
    std::vector<int> triangles(indices.size());
    for (size_t i = 0; i < indices.size(); ++i) {
        if (indices[i] >= static_cast<uint32_t>(vertexCount)) {
            return failed(std::format("index {} is {} but there are {} vertices", i, indices[i], vertexCount));
        }
        triangles[i] = static_cast<int>(indices[i]);
    }

    BuildLog log;
    rcConfig rc{};
    rc.cs = config.cellSize;
    rc.ch = config.cellHeight;
    rc.walkableSlopeAngle = config.maxSlopeDegrees;
    rc.walkableHeight = static_cast<int>(std::ceil(config.agentHeight / rc.ch));
    rc.walkableClimb = static_cast<int>(std::floor(config.maxClimb / rc.ch));
    rc.walkableRadius = static_cast<int>(std::ceil(config.agentRadius / rc.cs));
    rc.maxEdgeLen = static_cast<int>(config.maxEdgeLength / rc.cs);
    rc.maxSimplificationError = config.maxEdgeError;
    rc.minRegionArea = config.minRegionSize * config.minRegionSize;
    rc.mergeRegionArea = config.mergeRegionSize * config.mergeRegionSize;
    rc.maxVertsPerPoly = 6;
    rc.detailSampleDist = config.detailSampleDistance == 0.0f ? 0.0f : rc.cs * config.detailSampleDistance;
    rc.detailSampleMaxError = rc.ch * config.detailSampleMaxError;
    rcCalcBounds(vertices.data(), vertexCount, rc.bmin, rc.bmax);
    // a cell border of the radius around the level, so eroding the edges cannot reach outside
    rcCalcGridSize(rc.bmin, rc.bmax, rc.cs, &rc.width, &rc.height);
    if (rc.width <= 0 || rc.height <= 0 || static_cast<int64_t>(rc.width) * rc.height > MAX_GRID_CELLS) {
        return failed(std::format("the level needs a {} x {} cell grid at cellSize {}; the limit is {} cells", rc.width, rc.height, config.cellSize, MAX_GRID_CELLS));
    }

    const auto step = [&](bool ok, const char *what) -> bool {
        if (!ok) {
            std::string message = std::string("navigation mesh build failed in ") + what;
            if (!log.problems.empty()) {
                message += ": " + log.problems.front(); // the first problem Recast logged says the most
            }
            fail(error, message);
        }
        return ok;
    };

    HeightfieldPtr solid(rcAllocHeightfield());
    if (!step(rcCreateHeightfield(&log, *solid, rc.width, rc.height, rc.bmin, rc.bmax, rc.cs, rc.ch), "the heightfield")) {
        return nullptr;
    }
    std::vector<unsigned char> areas(static_cast<size_t>(triangleCount), 0);
    rcMarkWalkableTriangles(&log, rc.walkableSlopeAngle, vertices.data(), vertexCount, triangles.data(), triangleCount, areas.data());
    if (!step(rcRasterizeTriangles(&log, vertices.data(), vertexCount, triangles.data(), areas.data(), triangleCount, *solid, rc.walkableClimb), "rasterizing")) {
        return nullptr;
    }
    rcFilterLowHangingWalkableObstacles(&log, rc.walkableClimb, *solid);
    rcFilterLedgeSpans(&log, rc.walkableHeight, rc.walkableClimb, *solid);
    rcFilterWalkableLowHeightSpans(&log, rc.walkableHeight, *solid);

    CompactPtr compact(rcAllocCompactHeightfield());
    if (!step(rcBuildCompactHeightfield(&log, rc.walkableHeight, rc.walkableClimb, *solid, *compact), "the compact heightfield")) {
        return nullptr;
    }
    solid.reset();
    if (!step(rcErodeWalkableArea(&log, rc.walkableRadius, *compact), "eroding by the agent radius") ||
        !step(rcBuildDistanceField(&log, *compact), "the distance field") ||
        !step(rcBuildRegions(&log, *compact, 0, rc.minRegionArea, rc.mergeRegionArea), "the regions")) {
        return nullptr;
    }
    ContourPtr contours(rcAllocContourSet());
    if (!step(rcBuildContours(&log, *compact, rc.maxSimplificationError, rc.maxEdgeLen, *contours), "the contours")) {
        return nullptr;
    }
    PolyMeshPtr polyMesh(rcAllocPolyMesh());
    if (!step(rcBuildPolyMesh(&log, *contours, rc.maxVertsPerPoly, *polyMesh), "the polygon mesh")) {
        return nullptr;
    }
    if (polyMesh->npolys == 0) {
        return failed("the level has no walkable surface for this agent (too steep, too low, too narrow or too small)");
    }
    DetailPtr detail(rcAllocPolyMeshDetail());
    if (!step(rcBuildPolyMeshDetail(&log, *polyMesh, *compact, rc.detailSampleDist, rc.detailSampleMaxError, *detail), "the detail mesh")) {
        return nullptr;
    }
    compact.reset();
    contours.reset();

    for (int i = 0; i < polyMesh->npolys; ++i) {
        polyMesh->flags[i] = WALK_FLAG;
        polyMesh->areas[i] = 0; // one area (ground); walkable surfaces got RC_WALKABLE_AREA from rcMarkWalkableTriangles
    }

    dtNavMeshCreateParams params{};
    params.verts = polyMesh->verts;
    params.vertCount = polyMesh->nverts;
    params.polys = polyMesh->polys;
    params.polyAreas = polyMesh->areas;
    params.polyFlags = polyMesh->flags;
    params.polyCount = polyMesh->npolys;
    params.nvp = polyMesh->nvp;
    params.detailMeshes = detail->meshes;
    params.detailVerts = detail->verts;
    params.detailVertsCount = detail->nverts;
    params.detailTris = detail->tris;
    params.detailTriCount = detail->ntris;
    params.walkableHeight = config.agentHeight;
    params.walkableRadius = config.agentRadius;
    params.walkableClimb = config.maxClimb;
    rcVcopy(params.bmin, polyMesh->bmin);
    rcVcopy(params.bmax, polyMesh->bmax);
    params.cs = rc.cs;
    params.ch = rc.ch;
    params.buildBvTree = true;
    unsigned char *navData = nullptr;
    int navDataSize = 0;
    if (!dtCreateNavMeshData(&params, &navData, &navDataSize)) {
        return failed("Detour could not create the navigation data");
    }

    std::unique_ptr<NavMesh> mesh(new NavMesh());
    Impl &impl = *mesh->impl_;
    impl.config = config;
    impl.navMesh = dtAllocNavMesh();
    if (impl.navMesh == nullptr || dtStatusFailed(impl.navMesh->init(navData, navDataSize, DT_TILE_FREE_DATA))) {
        dtFree(navData);
        return failed("Detour could not load the navigation data");
    }
    impl.query = dtAllocNavMeshQuery();
    if (impl.query == nullptr || dtStatusFailed(impl.query->init(impl.navMesh, MAX_SEARCH_NODES))) {
        return failed("Detour could not create the query object");
    }
    impl.filter.setIncludeFlags(WALK_FLAG);
    impl.filter.setExcludeFlags(0);
    impl.boundsMin = {polyMesh->bmin[0], polyMesh->bmin[1], polyMesh->bmin[2]};
    impl.boundsMax = {polyMesh->bmax[0], polyMesh->bmax[1], polyMesh->bmax[2]};
    impl.stats.polygons = polyMesh->npolys;
    impl.stats.vertices = polyMesh->nverts;
    impl.stats.buildMicros = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count();
    STOK_LOG_INFO(NavLog, "navigation mesh: {} polygons, {} vertices, {:.1f} ms (agent r {} h {} climb {} slope {})", polyMesh->npolys, polyMesh->nverts,
                  static_cast<double>(impl.stats.buildMicros) / 1000.0, config.agentRadius, config.agentHeight, config.maxClimb, config.maxSlopeDegrees);
    return mesh;
}

NavPath NavMesh::findPath(const glm::vec3 &start, const glm::vec3 &end, const NavQuery &query) const {
    STOK_PROFILE_ZONE("NavMesh::findPath");
    Impl &impl = *impl_;
    ++impl.stats.pathQueries;
    NavPath result;
    dtPolyRef startRef = 0, endRef = 0;
    glm::vec3 startPoint, endPoint;
    if (!impl.snap(start, query.searchExtents, startRef, startPoint)) {
        result.status = NavPathStatus::StartOffMesh;
        ++impl.stats.pathsFailed;
        return result;
    }
    if (!impl.snap(end, query.searchExtents, endRef, endPoint)) {
        result.status = NavPathStatus::EndOffMesh;
        ++impl.stats.pathsFailed;
        return result;
    }
    dtPolyRef polys[MAX_PATH_POLYS];
    int polyCount = 0;
    const float s[3] = {startPoint.x, startPoint.y, startPoint.z};
    const float e[3] = {endPoint.x, endPoint.y, endPoint.z};
    const dtStatus status = impl.query->findPath(startRef, endRef, s, e, &impl.filter, polys, &polyCount, MAX_PATH_POLYS);
    if (dtStatusFailed(status) || polyCount == 0) {
        result.status = NavPathStatus::Failed;
        ++impl.stats.pathsFailed;
        return result;
    }
    const bool reached = polys[polyCount - 1] == endRef && (status & DT_PARTIAL_RESULT) == 0;
    float target[3] = {e[0], e[1], e[2]};
    if (!reached) { // lead to the closest spot of the last polygon the search got to
        bool overPoly = false;
        impl.query->closestPointOnPoly(polys[polyCount - 1], e, target, &overPoly);
    }
    float corners[MAX_STRAIGHT_POINTS * 3];
    int cornerCount = 0;
    if (dtStatusFailed(impl.query->findStraightPath(s, target, polys, polyCount, corners, nullptr, nullptr, &cornerCount, MAX_STRAIGHT_POINTS)) || cornerCount == 0) {
        result.status = NavPathStatus::Failed;
        ++impl.stats.pathsFailed;
        return result;
    }
    result.points.reserve(static_cast<size_t>(cornerCount));
    for (int i = 0; i < cornerCount; ++i) {
        result.points.emplace_back(corners[i * 3], corners[i * 3 + 1], corners[i * 3 + 2]);
        if (i > 0) {
            result.length += glm::length(result.points[static_cast<size_t>(i)] - result.points[static_cast<size_t>(i) - 1]);
        }
    }
    result.status = reached ? NavPathStatus::Found : NavPathStatus::Partial;
    ++(reached ? impl.stats.pathsFound : impl.stats.pathsPartial);
    return result;
}

std::optional<glm::vec3> NavMesh::nearestPoint(const glm::vec3 &position, const glm::vec3 &searchExtents) const {
    STOK_PROFILE_ZONE("NavMesh::nearestPoint");
    ++impl_->stats.pointQueries;
    dtPolyRef ref = 0;
    glm::vec3 snapped;
    if (!impl_->snap(position, searchExtents, ref, snapped)) {
        return std::nullopt;
    }
    return snapped;
}

NavRayHit NavMesh::raycast(const glm::vec3 &start, const glm::vec3 &end, const NavQuery &query) const {
    STOK_PROFILE_ZONE("NavMesh::raycast");
    Impl &impl = *impl_;
    ++impl.stats.rayQueries;
    NavRayHit hit;
    hit.point = start;
    dtPolyRef startRef = 0;
    glm::vec3 startPoint;
    if (!impl.snap(start, query.searchExtents, startRef, startPoint)) {
        hit.blocked = true;
        return hit;
    }
    const float s[3] = {startPoint.x, startPoint.y, startPoint.z};
    const float e[3] = {end.x, end.y, end.z};
    float t = 0.0f;
    float normal[3] = {0.0f, 0.0f, 0.0f};
    dtPolyRef path[64];
    int pathCount = 0;
    if (dtStatusFailed(impl.query->raycast(startRef, s, e, &impl.filter, &t, normal, path, &pathCount, 64))) {
        hit.blocked = true;
        return hit;
    }
    const float total = glm::length(glm::vec3(e[0] - s[0], e[1] - s[1], e[2] - s[2]));
    if (t >= 1.0f) { // FLT_MAX when nothing was hit
        hit.point = end;
        hit.distance = total;
        return hit;
    }
    hit.blocked = true;
    hit.point = startPoint + (end - startPoint) * t;
    hit.distance = total * t;
    return hit;
}

NavStats NavMesh::stats() const {
    return impl_->stats;
}

void NavMesh::reportStats(FrameStats &frameStats) const {
    const NavStats &s = impl_->stats;
    frameStats.setCounter("nav.polygons", s.polygons);
    frameStats.setCounter("nav.vertices", s.vertices);
    frameStats.setCounter("nav.buildMicros", s.buildMicros);
    frameStats.setCounter("nav.pathQueries", s.pathQueries);
    frameStats.setCounter("nav.pathsFound", s.pathsFound);
    frameStats.setCounter("nav.pathsPartial", s.pathsPartial);
    frameStats.setCounter("nav.pathsFailed", s.pathsFailed);
    frameStats.setCounter("nav.rayQueries", s.rayQueries);
    frameStats.setCounter("nav.pointQueries", s.pointQueries);
}

} // namespace stok
