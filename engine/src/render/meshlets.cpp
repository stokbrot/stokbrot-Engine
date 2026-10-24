#include "render/meshlets.hpp"

#include "stok/core/assert.hpp"
#include "stok/core/profile.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace stok {

namespace {

// the layout of the buffer: the table of pointers (32 bytes, MeshletTables in the shader), the meshlets, the vertex indices, the triangles
struct Tables {
    uint64_t meshlets;
    uint64_t vertexIndices;
    uint64_t triangles;
    uint32_t pad[2];
};
static_assert(sizeof(Tables) == 32);

} // namespace

uint32_t buildMeshlets(const uint32_t *indices, uint32_t indexCount, const float *positions, uint32_t vertexCount, MeshletLists *out) {
    STOK_PROFILE_ZONE("buildMeshlets");
    std::vector<uint8_t> remap(vertexCount, 0xFF); // mesh vertex -> index inside the open meshlet
    uint32_t added = 0;
    uint32_t first = 0;
    const uint32_t triangleCount = indexCount / 3;
    std::vector<uint32_t> local; // the mesh vertices of the open meshlet, in local order
    float normals[MESHLET_MAX_TRIANGLES][3];
    while (first < triangleCount) {
        MeshletGpu meshlet{};
        meshlet.vertexOffset = static_cast<uint32_t>(out->vertexIndices.size());
        meshlet.triangleOffset = static_cast<uint32_t>(out->triangles.size());
        local.clear();
        uint32_t count = 0;
        for (; first < triangleCount && count < MESHLET_MAX_TRIANGLES; ++first) {
            const uint32_t *triangle = indices + first * 3;
            uint32_t extra = 0;
            for (int k = 0; k < 3; ++k) {
                const bool repeated = (k > 0 && triangle[k] == triangle[0]) || (k == 2 && triangle[2] == triangle[1]);
                if (remap[triangle[k]] == 0xFF && !repeated) {
                    ++extra;
                }
            }
            if (local.size() + extra > MESHLET_MAX_VERTICES) {
                break;
            }
            uint32_t packed = 0;
            for (int k = 0; k < 3; ++k) {
                uint8_t &slot = remap[triangle[k]];
                if (slot == 0xFF) {
                    slot = static_cast<uint8_t>(local.size());
                    local.push_back(triangle[k]);
                }
                packed |= static_cast<uint32_t>(slot) << (8 * k);
            }
            out->triangles.push_back(packed);
            const float *a = positions + triangle[0] * 3;
            const float *b = positions + triangle[1] * 3;
            const float *c = positions + triangle[2] * 3;
            const float e1[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
            const float e2[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
            float n[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
            const float length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            for (float &component : n) {
                component = length > 0.0f ? component / length : 0.0f; // a degenerate triangle has no normal and no say in the cone
            }
            std::memcpy(normals[count], n, sizeof(n));
            ++count;
        }
        STOK_ASSERT(count > 0, "a triangle always fits an empty meshlet");
        meshlet.vertexCount = static_cast<uint32_t>(local.size());
        meshlet.triangleCount = count;

        // bounding sphere: centre of the box, radius to the farthest vertex
        float lo[3] = {1e30f, 1e30f, 1e30f};
        float hi[3] = {-1e30f, -1e30f, -1e30f};
        for (const uint32_t vertex : local) {
            for (int axis = 0; axis < 3; ++axis) {
                lo[axis] = std::min(lo[axis], positions[vertex * 3 + axis]);
                hi[axis] = std::max(hi[axis], positions[vertex * 3 + axis]);
            }
        }
        for (int axis = 0; axis < 3; ++axis) {
            meshlet.sphere[axis] = 0.5f * (lo[axis] + hi[axis]);
        }
        float radius = 0.0f;
        for (const uint32_t vertex : local) {
            float sum = 0.0f;
            for (int axis = 0; axis < 3; ++axis) {
                const float d = positions[vertex * 3 + axis] - meshlet.sphere[axis];
                sum += d * d;
            }
            radius = std::max(radius, std::sqrt(sum));
        }
        meshlet.sphere[3] = radius * 1.0001f + 1e-6f;

        // normal cone: the average normal, and how far the triangles stray from it; useless (cutoff 1) when one faces away by 84 degrees or more
        float axis[3] = {0, 0, 0};
        for (uint32_t i = 0; i < count; ++i) {
            for (int k = 0; k < 3; ++k) {
                axis[k] += normals[i][k];
            }
        }
        const float axisLength = std::sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
        meshlet.cone[3] = 1.0f;
        if (axisLength > 0.0f) {
            for (float &component : axis) {
                component /= axisLength;
            }
            float minDot = 1.0f;
            for (uint32_t i = 0; i < count; ++i) {
                const bool degenerate = normals[i][0] == 0.0f && normals[i][1] == 0.0f && normals[i][2] == 0.0f;
                if (!degenerate) {
                    minDot = std::min(minDot, normals[i][0] * axis[0] + normals[i][1] * axis[1] + normals[i][2] * axis[2]);
                }
            }
            if (minDot > 0.1f) {
                meshlet.cone[0] = axis[0];
                meshlet.cone[1] = axis[1];
                meshlet.cone[2] = axis[2];
                meshlet.cone[3] = std::min(1.0f, std::sqrt(1.0f - minDot * minDot) + 1e-3f);
            }
        }

        for (const uint32_t vertex : local) {
            out->vertexIndices.push_back(vertex);
            remap[vertex] = 0xFF;
        }
        out->meshlets.push_back(meshlet);
        ++added;
    }
    return added;
}

void MeshletStore::destroy() {
    if (device_ != nullptr && !buffer_.isNull()) {
        device_->destroyBuffer(buffer_);
    }
    buffer_ = {};
    address_ = 0;
    bytes_ = 0;
    lists_ = {};
    ranges_.clear();
    dirty_ = false;
}

MeshletStore::Range MeshletStore::range(uint64_t meshId, uint32_t firstIndex, uint32_t indexCount, const uint32_t *indices, const float *positions,
                                        uint32_t vertexCount) {
    const Key key{meshId, firstIndex, indexCount};
    const auto found = ranges_.find(key);
    if (found != ranges_.end()) {
        return found->second;
    }
    Range result;
    result.first = static_cast<uint32_t>(lists_.meshlets.size());
    result.count = buildMeshlets(indices + firstIndex, indexCount, positions, vertexCount, &lists_);
    ranges_.emplace(key, result);
    dirty_ = dirty_ || result.count != 0;
    return result;
}

void MeshletStore::forget(uint64_t meshId) {
    for (auto it = ranges_.begin(); it != ranges_.end();) {
        it = it->first.meshId == meshId ? ranges_.erase(it) : std::next(it);
    }
}

bool MeshletStore::flush(std::string *error) {
    if (!dirty_) {
        return true;
    }
    STOK_PROFILE_ZONE("meshlet upload");
    const uint64_t meshletBytes = lists_.meshlets.size() * sizeof(MeshletGpu);
    const uint64_t vertexBytes = lists_.vertexIndices.size() * sizeof(uint32_t);
    const uint64_t triangleBytes = lists_.triangles.size() * sizeof(uint32_t);
    const uint64_t meshletOffset = sizeof(Tables);
    const uint64_t vertexOffset = meshletOffset + meshletBytes;
    const uint64_t triangleOffset = vertexOffset + vertexBytes;
    const uint64_t total = triangleOffset + triangleBytes;

    GpuBufferDesc desc;
    desc.size = total;
    desc.usage = GpuBufferUsage::DeviceAddress | GpuBufferUsage::TransferDst | GpuBufferUsage::Storage;
    desc.tag = GpuMemoryTag::Geometry;
    desc.name = "meshlets";
    const GpuBufferHandle created = device_->createBuffer(desc, error);
    if (created.isNull()) {
        return false;
    }
    const uint64_t base = device_->bufferAddress(created);
    std::vector<uint8_t> bytes(total);
    const Tables tables{base + meshletOffset, base + vertexOffset, base + triangleOffset, {0, 0}};
    std::memcpy(bytes.data(), &tables, sizeof(tables));
    std::memcpy(bytes.data() + meshletOffset, lists_.meshlets.data(), meshletBytes);
    std::memcpy(bytes.data() + vertexOffset, lists_.vertexIndices.data(), vertexBytes);
    std::memcpy(bytes.data() + triangleOffset, lists_.triangles.data(), triangleBytes);
    if (!device_->uploadToBuffer(created, 0, bytes.data(), total, error)) {
        device_->destroyBuffer(created);
        return false;
    }
    if (!buffer_.isNull()) {
        device_->retireBuffer(buffer_);
    }
    buffer_ = created;
    address_ = base;
    bytes_ = total;
    dirty_ = false;
    ++uploads_;
    return true;
}

} // namespace stok
