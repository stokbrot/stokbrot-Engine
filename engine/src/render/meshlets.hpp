#pragma once

// Task 10.6 (decision 086): meshlets for the task/mesh shader path. A meshlet is a cluster of up to 64 vertices and 124 triangles of one index
// range (a submesh at one level of detail) with a bounding sphere and a normal cone for the culling in shaders/meshlet.slang. The engine builds
// them itself the first time a range is drawn (meshoptimizer is a cooker library); MeshletStore keeps them for all meshes in one GPU buffer.
// Internal to engine/src/render/.

#include "gpu/gpu_device_impl.hpp"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace stok {

// 48 bytes, mirrored by MeshletGpu in shaders/lib/gpu_records.slang
struct MeshletGpu {
    uint32_t vertexOffset;   // first entry of the vertex index list (vertex indices of the mesh, without the vertexOffset of the draw)
    uint32_t triangleOffset; // first entry of the triangle list (one word each: three 8-bit indices into the vertices of this meshlet)
    uint32_t vertexCount;
    uint32_t triangleCount;
    float sphere[4];         // object space: centre, radius
    float cone[4];           // object space: axis (average triangle normal), cutoff (sin of the half angle); 1 = the cone culls nothing
};
static_assert(sizeof(MeshletGpu) == 48);

constexpr uint32_t MESHLET_MAX_VERTICES = 64;
constexpr uint32_t MESHLET_MAX_TRIANGLES = 124;
constexpr uint32_t MESHLETS_PER_TASK = 32; // the task stage tests this many meshlets per workgroup

struct MeshletLists {
    std::vector<MeshletGpu> meshlets;
    std::vector<uint32_t> vertexIndices;
    std::vector<uint32_t> triangles;
};

// Appends the meshlets of the triangles `indices[0 .. indexCount)` (positions: three floats per vertex, `vertexCount` vertices) to `out`.
// Triangles are taken in index order (the cooker orders meshes for locality) and a meshlet closes when the next triangle would not fit.
// Returns the number of meshlets added.
uint32_t buildMeshlets(const uint32_t *indices, uint32_t indexCount, const float *positions, uint32_t vertexCount, MeshletLists *out);

class MeshletStore {
  public:
    struct Range {
        uint32_t first = 0;
        uint32_t count = 0;
    };

    void create(GpuDevice &device) { device_ = &device; }
    void destroy(); // the GPU is idle

    // The meshlets of one index range of a mesh (built the first time). `meshId` identifies the mesh until forget().
    Range range(uint64_t meshId, uint32_t firstIndex, uint32_t indexCount, const uint32_t *indices, const float *positions, uint32_t vertexCount);
    void forget(uint64_t meshId); // the ranges of a destroyed mesh stay in the buffer but are no longer found
    // Uploads the lists when ranges were added since the last call; the old buffer is retired (frames in flight may still read it).
    bool flush(std::string *error);

    uint64_t address() const { return address_; } // 0 until the first flush with meshlets
    uint64_t bytes() const { return bytes_; }
    uint32_t meshletCount() const { return static_cast<uint32_t>(lists_.meshlets.size()); }
    int64_t uploads() const { return uploads_; }

  private:
    struct Key {
        uint64_t meshId;
        uint32_t firstIndex;
        uint32_t indexCount;
        bool operator==(const Key &other) const { return meshId == other.meshId && firstIndex == other.firstIndex && indexCount == other.indexCount; }
    };
    struct KeyHash {
        size_t operator()(const Key &key) const {
            return static_cast<size_t>(key.meshId * 0x9E3779B97F4A7C15ull ^ (static_cast<uint64_t>(key.firstIndex) << 32 | key.indexCount));
        }
    };

    GpuDevice *device_ = nullptr;
    MeshletLists lists_;
    std::unordered_map<Key, Range, KeyHash> ranges_;
    GpuBufferHandle buffer_;
    uint64_t address_ = 0;
    uint64_t bytes_ = 0;
    bool dirty_ = false;
    int64_t uploads_ = 0;
};

} // namespace stok
