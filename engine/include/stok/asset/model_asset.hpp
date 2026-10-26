#pragma once

#include "stok/asset/mesh_format.hpp"
#include "stok/core/export.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace stok {

// A cooked model (asset type Model): what the mesh importer produces and the runtime loads. It is the payload of a
// `.stok` file (see cooked_asset.hpp); writeModelPayload/readModelPayload only deal with the payload.
//
// A model is a list of meshes, each made of submeshes (one per glTF primitive), plus the node instances that place
// the meshes in the model's space. Submeshes of all meshes share one vertex array and one index array:
//   - submesh vertices are `vertices[vertexOffset, vertexOffset + vertexCount)`; indices are relative to vertexOffset,
//     so a draw uses vertexOffset as its base vertex;
//   - every submesh has `lodCount` level-of-detail ranges into `indices`, `lods[submesh * lodCount + level]`;
//     level 0 is the full-resolution mesh, each next level has fewer triangles;
//   - `materialSlot` is the glTF material index (NO_MATERIAL when the primitive has none); Task 3.5 turns slots
//     into material assets.
inline constexpr uint32_t MODEL_NO_MATERIAL = 0xFFFFFFFFu;
inline constexpr uint32_t MODEL_MAX_LODS = 8;

// ModelSubmesh::flags
inline constexpr uint32_t SUBMESH_HAS_TANGENTS = 1u << 0; // the vertex tangents come from the source
inline constexpr uint32_t SUBMESH_TANGENTS_GENERATED = 1u << 1; // Task 5.2: the source had none; the importer computed them from the UVs
// (a submesh with neither flag has all-zero tangents: no UVs, so the lit shader draws it without a normal map)

// AABB and bounding sphere. The sphere is centred on the AABB centre and encloses every vertex.
struct ModelBounds {
    float min[3];
    float max[3];
    float sphereCenter[3];
    float sphereRadius;
};

struct ModelLod {
    uint32_t firstIndex; // into ModelData::indices
    uint32_t indexCount; // a multiple of 3
    float error;         // the simplifier's relative error against level 0 (0 for level 0)
    uint32_t reserved;
};

struct ModelSubmesh {
    uint32_t vertexOffset;
    uint32_t vertexCount;
    uint32_t materialSlot;
    uint32_t flags;
    ModelBounds bounds;
    uint32_t reserved[2];
};

struct ModelMesh {
    uint32_t firstSubmesh;
    uint32_t submeshCount;
    uint32_t reserved0[2];
    ModelBounds bounds; // union of the submesh bounds
    uint32_t reserved1[2];
};

// One placement of a mesh: the node's world matrix (column-major, glTF/GLM layout) at import time.
struct ModelInstance {
    float world[16];
    uint32_t meshIndex;
    uint32_t reserved[3];
};

// Skinning (Task 7.8b, decision 054). A model with a glTF skin carries one skeleton, a skin stream with one entry per vertex (same index as
// `vertices`, kept apart so ModelVertex and the static renderer path stay as they are) and the glTF animations targeting its joints.
// Joints are ordered parent before child (parent -1 = root); joint indices in the skin stream refer to that order. Vertices of meshes the
// skin does not drive have all-zero weights. The bind pose is the joints' local TRS; inverse bind matrices are derived from it at runtime.
struct ModelSkinVertex {
    uint16_t joints[4];
    float weights[4]; // sum 1 for skinned vertices, all 0 otherwise
};

struct ModelJoint {
    std::string name;
    int32_t parent = -1;
    float translation[3] = {0, 0, 0};
    float rotation[4] = {0, 0, 0, 1}; // x y z w
    float scale[3] = {1, 1, 1};
};

// Key times in seconds with one value per time: translations and scales 3 floats, rotations 4 (x y z w).
struct ModelClipTrack {
    uint32_t joint = 0;
    std::vector<float> translationTimes, translations;
    std::vector<float> rotationTimes, rotations;
    std::vector<float> scaleTimes, scales;
};

struct ModelClip {
    std::string name;
    float duration = 0.0f;
    std::vector<ModelClipTrack> tracks;
};

inline constexpr uint32_t MODEL_MAX_JOINTS = 256;

// Lightmap UVs (Task 11.9a, decision 103). A static (not skinned) model can carry a second UV set made by xatlas: one entry per vertex (same
// index as `vertices`, kept apart like the skin stream so ModelVertex and the renderer's vertex buffer stay as they are). All of the model's
// submeshes share ONE atlas, `lightmapWidth` x `lightmapHeight` texels at the cook's texels-per-metre setting; the values are normalised to
// 0..1 and charts keep `lightmapPadding` texels between each other. Triangles of the coarser LODs use the chart that fits all three of their
// vertices (or the first copy of a vertex), so their lightmap UVs are only approximate.
struct ModelLightmapUv {
    float uv[2];
};

static_assert(sizeof(ModelSkinVertex) == 24, "ModelSkinVertex is written to disk as it is");
static_assert(sizeof(ModelLightmapUv) == 8, "ModelLightmapUv is written to disk as it is");
static_assert(sizeof(ModelBounds) == 40 && sizeof(ModelLod) == 16 && sizeof(ModelSubmesh) == 64 && sizeof(ModelMesh) == 64
                  && sizeof(ModelInstance) == 80,
              "these structs are written to disk as they are");

struct STOK_API ModelData {
    std::vector<ModelVertex> vertices;
    std::vector<uint32_t> indices;
    std::vector<ModelMesh> meshes;
    std::vector<ModelSubmesh> submeshes;
    uint32_t lodCount = 1;
    std::vector<ModelLod> lods; // submeshes.size() * lodCount
    std::vector<ModelInstance> instances;
    std::vector<ModelSkinVertex> skin; // empty (no skin) or one per vertex
    std::vector<ModelLightmapUv> lightmapUvs; // Task 11.9a: empty (no lightmap UVs; always so with a skin) or one per vertex
    uint32_t lightmapWidth = 0;               // the atlas the lightmapUvs belong to, in texels (0 without lightmap UVs)
    uint32_t lightmapHeight = 0;
    uint32_t lightmapPadding = 0;             // texels the cooker kept free around every chart
    std::vector<ModelJoint> joints;    // empty without a skin
    std::vector<ModelClip> clips;

    bool skinned() const { return !joints.empty(); }
    bool hasLightmapUvs() const { return !lightmapUvs.empty(); }
    const ModelLod &lod(size_t submesh, uint32_t level) const { return lods[submesh * lodCount + level]; }
    int64_t triangleCount(uint32_t level) const; // over all submeshes at that level (not counting instances)
};

// Payload layout (typeVersion 3, little-endian, every section starts on a 16-byte boundary of the payload):
//   0   header, 64 bytes: u32 vertexCount, indexCount, meshCount, submeshCount, lodCount, instanceCount,
//       skinCount (0 or vertexCount), animSize (bytes of the animation section),
//       lightmapUvCount (0 or vertexCount), lightmapWidth, lightmapHeight, lightmapPadding, 16 reserved bytes (0)
//   then vertices, indices, meshes, submeshes, lods, instances, skin, lightmap UVs, each as the arrays of the structs above, then the animation
//   section: u32 jointCount, per joint {u32 nameLength, name bytes, i32 parent, 10 floats t r s}, u32 clipCount, per clip {u32 nameLength,
//   name, f32 duration, u32 trackCount, per track {u32 joint, u32 translationCount, rotationCount, scaleCount, then for translation, rotation and
//   scale each its times and then its values}}. animSize is 0 without joints.
// Version 2 files (no lightmap UV section) are refused with "cook the asset again" (cooked_asset.cpp checks the typeVersion).
// The writer is deterministic: the same ModelData always gives the same bytes.
STOK_API std::vector<uint8_t> writeModelPayload(const ModelData &model);

// Validates everything a draw would rely on: sizes against the payload, a lodCount in 1..MODEL_MAX_LODS, index ranges
// inside the index array and below the submesh vertex count, lod ranges inside the index array and whole triangles,
// submesh ranges inside the vertex array, mesh and instance references. Returns nullopt and an explanation on any problem.
STOK_API std::optional<ModelData> readModelPayload(std::span<const uint8_t> payload, std::string *error);

} // namespace stok
