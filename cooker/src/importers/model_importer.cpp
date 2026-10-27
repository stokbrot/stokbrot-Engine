#include "importers/model_importer.hpp"

#include "cooker_log.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/vfs.hpp"

#include <fastgltf/core.hpp>
#include <fastgltf/tools.hpp>
#include <fastgltf/types.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <meshoptimizer.h>
#include <xatlas.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <memory>
#include <span>

namespace stok {

namespace fg = fastgltf;

namespace {

constexpr float OVERDRAW_THRESHOLD = 1.05f; // meshopt_optimizeOverdraw: how much vertex-cache efficiency it may give up
constexpr double MAX_TEXELS_PER_METER = 1024.0;
constexpr int64_t MAX_LIGHTMAP_PADDING = 16;
constexpr float SIMPLIFY_ERROR_LIMIT = 1.0f; // relative to the mesh extent: the target index count decides, not the error

bool fail(std::string *error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
    return false;
}

// The primitive after import: vertices and the full-resolution triangle list, before optimisation.
struct Primitive {
    std::vector<ModelVertex> vertices;
    std::vector<ModelSkinVertex> skin; // empty, or one per vertex (Task 7.8b)
    std::vector<unsigned int> indices;
    uint32_t materialSlot = MODEL_NO_MATERIAL;
    bool hasTangents = false;
    bool generatedNormals = false;
    bool generatedTangents = false; // Task 5.2: the tangents were computed from the UVs (SUBMESH_TANGENTS_GENERATED)
};

// One simplified level of a primitive.
struct Level {
    std::vector<unsigned int> indices;
    float error = 0.0f;
};

ModelBounds computeBounds(std::span<const ModelVertex> vertices) {
    ModelBounds bounds{};
    if (vertices.empty()) {
        return bounds;
    }
    for (int axis = 0; axis < 3; ++axis) {
        bounds.min[axis] = bounds.max[axis] = vertices[0].position[axis];
    }
    for (const ModelVertex &v : vertices) {
        for (int axis = 0; axis < 3; ++axis) {
            bounds.min[axis] = std::min(bounds.min[axis], v.position[axis]);
            bounds.max[axis] = std::max(bounds.max[axis], v.position[axis]);
        }
    }
    float radiusSquared = 0.0f;
    for (int axis = 0; axis < 3; ++axis) {
        bounds.sphereCenter[axis] = 0.5f * (bounds.min[axis] + bounds.max[axis]);
    }
    for (const ModelVertex &v : vertices) {
        float d2 = 0.0f;
        for (int axis = 0; axis < 3; ++axis) {
            const float d = v.position[axis] - bounds.sphereCenter[axis];
            d2 += d * d;
        }
        radiusSquared = std::max(radiusSquared, d2);
    }
    bounds.sphereRadius = std::sqrt(radiusSquared);
    return bounds;
}

// Union of two bounds; the sphere stays centred on the new AABB and encloses both spheres.
ModelBounds mergeBounds(const ModelBounds &a, const ModelBounds &b) {
    ModelBounds out{};
    for (int axis = 0; axis < 3; ++axis) {
        out.min[axis] = std::min(a.min[axis], b.min[axis]);
        out.max[axis] = std::max(a.max[axis], b.max[axis]);
        out.sphereCenter[axis] = 0.5f * (out.min[axis] + out.max[axis]);
    }
    const auto reach = [&out](const ModelBounds &x) {
        float d2 = 0.0f;
        for (int axis = 0; axis < 3; ++axis) {
            const float d = x.sphereCenter[axis] - out.sphereCenter[axis];
            d2 += d * d;
        }
        return std::sqrt(d2) + x.sphereRadius;
    };
    out.sphereRadius = std::max(reach(a), reach(b));
    return out;
}

void generateNormals(Primitive &p) {
    std::vector<glm::vec3> sum(p.vertices.size(), glm::vec3(0.0f));
    const auto position = [&p](unsigned int i) {
        return glm::vec3(p.vertices[i].position[0], p.vertices[i].position[1], p.vertices[i].position[2]);
    };
    for (size_t t = 0; t + 2 < p.indices.size(); t += 3) {
        const glm::vec3 a = position(p.indices[t]), b = position(p.indices[t + 1]), c = position(p.indices[t + 2]);
        const glm::vec3 faceNormal = glm::cross(b - a, c - a); // length = 2 x area, so larger faces weigh more
        sum[p.indices[t]] += faceNormal;
        sum[p.indices[t + 1]] += faceNormal;
        sum[p.indices[t + 2]] += faceNormal;
    }
    for (size_t i = 0; i < p.vertices.size(); ++i) {
        const float length = glm::length(sum[i]);
        const glm::vec3 n = length > 1e-20f ? sum[i] / length : glm::vec3(0.0f, 1.0f, 0.0f);
        p.vertices[i].normal[0] = n.x;
        p.vertices[i].normal[1] = n.y;
        p.vertices[i].normal[2] = n.z;
    }
}

// Task 5.2: tangents for a primitive whose source has none (the glTF NormalTangentTest model tests exactly this). Per triangle the tangent is
// the direction of increasing u and the bitangent the direction of increasing -v (glTF's v runs down the image, a normal map's green channel
// points up); both are summed per vertex weighted by the triangle's UV area, the tangent is made perpendicular to the normal, and w says
// whether cross(normal, tangent) points the way of the bitangent (the glTF rule: bitangent = cross(normal, tangent.xyz) * w). Vertices
// that no UV-carrying triangle touches keep a zero tangent, which the lit shader reads as "no normal map". Not MikkTSpace (decision 031).
void generateTangents(Primitive &p) {
    std::vector<glm::vec3> tangentSum(p.vertices.size(), glm::vec3(0.0f));
    std::vector<glm::vec3> bitangentSum(p.vertices.size(), glm::vec3(0.0f));
    const auto position = [&p](unsigned int i) {
        return glm::vec3(p.vertices[i].position[0], p.vertices[i].position[1], p.vertices[i].position[2]);
    };
    const auto uv = [&p](unsigned int i) { return glm::vec2(p.vertices[i].uv[0], p.vertices[i].uv[1]); };
    for (size_t t = 0; t + 2 < p.indices.size(); t += 3) {
        const unsigned int i0 = p.indices[t], i1 = p.indices[t + 1], i2 = p.indices[t + 2];
        const glm::vec3 e1 = position(i1) - position(i0), e2 = position(i2) - position(i0);
        const glm::vec2 d1 = uv(i1) - uv(i0), d2 = uv(i2) - uv(i0);
        const float determinant = d1.x * d2.y - d2.x * d1.y; // twice the signed UV area
        if (std::abs(determinant) < 1e-20f) {
            continue; // no usable texture mapping on this triangle
        }
        const float r = 1.0f / determinant;
        const glm::vec3 dPdu = (e1 * d2.y - e2 * d1.y) * r;
        const glm::vec3 dPdv = (e2 * d1.x - e1 * d2.x) * r;
        if (!(glm::dot(dPdu, dPdu) > 1e-30f) || !(glm::dot(dPdv, dPdv) > 1e-30f)) {
            continue; // a sliver: no direction to normalise
        }
        const float weight = std::abs(determinant);
        for (const unsigned int i : {i0, i1, i2}) {
            tangentSum[i] += glm::normalize(dPdu) * weight;
            bitangentSum[i] -= glm::normalize(dPdv) * weight;
        }
    }
    for (size_t i = 0; i < p.vertices.size(); ++i) {
        const glm::vec3 n(p.vertices[i].normal[0], p.vertices[i].normal[1], p.vertices[i].normal[2]);
        glm::vec3 t = tangentSum[i] - n * glm::dot(n, tangentSum[i]);
        if (!(glm::dot(t, t) > 1e-20f)) {
            continue;
        }
        t = glm::normalize(t);
        p.vertices[i].tangent[0] = t.x;
        p.vertices[i].tangent[1] = t.y;
        p.vertices[i].tangent[2] = t.z;
        p.vertices[i].tangent[3] = glm::dot(glm::cross(n, t), bitangentSum[i]) < 0.0f ? -1.0f : 1.0f;
    }
}

const fg::Accessor *findAttribute(const fg::Asset &asset, const fg::Primitive &primitive, std::string_view name) {
    const auto it = primitive.findAttribute(name);
    if (it == primitive.attributes.cend()) {
        return nullptr;
    }
    return &asset.accessors[it->accessorIndex];
}

// `jointRemap` is empty for a mesh without a skin, else the skeleton index of each entry of the glTF skin's joint list.
bool readPrimitive(const fg::Asset &asset, const fg::Primitive &source, size_t meshIndex, size_t primitiveIndex,
                   const std::vector<uint16_t> &jointRemap, Primitive *out, std::string *error) {
    const std::string where = std::format("mesh {} primitive {}", meshIndex, primitiveIndex);
    const fg::Accessor *positions = findAttribute(asset, source, "POSITION");
    if (positions == nullptr) {
        return fail(error, where + " has no POSITION attribute");
    }
    const size_t vertexCount = positions->count;
    if (vertexCount == 0 || vertexCount > 0xFFFFFFFFull) {
        return fail(error, std::format("{} has {} vertices", where, vertexCount));
    }
    Primitive p;
    p.vertices.assign(vertexCount, ModelVertex{});

    fg::iterateAccessorWithIndex<fg::math::fvec3>(asset, *positions, [&p](fg::math::fvec3 v, size_t i) {
        p.vertices[i].position[0] = v[0];
        p.vertices[i].position[1] = v[1];
        p.vertices[i].position[2] = v[2];
    });

    const fg::Accessor *normals = findAttribute(asset, source, "NORMAL");
    const fg::Accessor *uvs = findAttribute(asset, source, "TEXCOORD_0");
    const fg::Accessor *tangents = findAttribute(asset, source, "TANGENT");
    for (const auto &[name, accessor] : {std::pair<const char *, const fg::Accessor *>{"NORMAL", normals},
                                         {"TEXCOORD_0", uvs},
                                         {"TANGENT", tangents}}) {
        if (accessor != nullptr && accessor->count != vertexCount) {
            return fail(error, std::format("{}: {} has {} elements for {} vertices", where, name, accessor->count, vertexCount));
        }
    }
    if (normals != nullptr) {
        fg::iterateAccessorWithIndex<fg::math::fvec3>(asset, *normals, [&p](fg::math::fvec3 v, size_t i) {
            p.vertices[i].normal[0] = v[0];
            p.vertices[i].normal[1] = v[1];
            p.vertices[i].normal[2] = v[2];
        });
    }
    if (uvs != nullptr) {
        fg::iterateAccessorWithIndex<fg::math::fvec2>(asset, *uvs, [&p](fg::math::fvec2 v, size_t i) {
            p.vertices[i].uv[0] = v[0];
            p.vertices[i].uv[1] = v[1];
        });
    }
    if (tangents != nullptr) {
        fg::iterateAccessorWithIndex<fg::math::fvec4>(asset, *tangents, [&p](fg::math::fvec4 v, size_t i) {
            for (int c = 0; c < 4; ++c) {
                p.vertices[i].tangent[c] = v[c];
            }
        });
        p.hasTangents = true;
    }

    const fg::Accessor *joints = findAttribute(asset, source, "JOINTS_0");
    const fg::Accessor *weights = findAttribute(asset, source, "WEIGHTS_0");
    if (!jointRemap.empty() && joints != nullptr && weights != nullptr) {
        if (joints->count != vertexCount || weights->count != vertexCount) {
            return fail(error, std::format("{}: JOINTS_0 / WEIGHTS_0 have {} / {} elements for {} vertices", where, joints->count,
                                           weights->count, vertexCount));
        }
        p.skin.assign(vertexCount, ModelSkinVertex{});
        bool badJoint = false;
        fg::iterateAccessorWithIndex<fg::math::uvec4>(asset, *joints, [&](fg::math::uvec4 v, size_t i) {
            for (int c = 0; c < 4; ++c) {
                if (v[c] >= jointRemap.size()) {
                    badJoint = true;
                } else {
                    p.skin[i].joints[c] = jointRemap[v[c]];
                }
            }
        });
        if (badJoint) {
            return fail(error, where + " has a joint index outside the skin's joint list");
        }
        fg::iterateAccessorWithIndex<fg::math::fvec4>(asset, *weights, [&p](fg::math::fvec4 v, size_t i) {
            float sum = 0.0f;
            for (int c = 0; c < 4; ++c) {
                p.skin[i].weights[c] = std::max(v[c], 0.0f);
                sum += p.skin[i].weights[c];
            }
            for (int c = 0; c < 4 && sum > 0.0f; ++c) {
                p.skin[i].weights[c] /= sum; // exporters round; the shader expects 1
            }
        });
    }

    if (source.indicesAccessor.has_value()) {
        const fg::Accessor &indices = asset.accessors[*source.indicesAccessor];
        p.indices.resize(indices.count);
        fg::iterateAccessorWithIndex<std::uint32_t>(asset, indices, [&p](std::uint32_t v, size_t i) { p.indices[i] = v; });
    } else {
        p.indices.resize(vertexCount);
        for (size_t i = 0; i < vertexCount; ++i) {
            p.indices[i] = static_cast<unsigned int>(i);
        }
    }
    if (p.indices.size() % 3 != 0) {
        return fail(error, std::format("{} has {} indices, not a multiple of 3", where, p.indices.size()));
    }
    for (const unsigned int index : p.indices) {
        if (index >= vertexCount) {
            return fail(error, std::format("{} has index {} for {} vertices", where, index, vertexCount));
        }
    }
    if (source.materialIndex.has_value()) {
        p.materialSlot = static_cast<uint32_t>(*source.materialIndex);
    }
    if (normals == nullptr) {
        generateNormals(p);
        p.generatedNormals = true;
    }
    if (!p.hasTangents && uvs != nullptr) {
        generateTangents(p);
        p.generatedTangents = true;
    }
    *out = std::move(p);
    return true;
}

// Welds identical vertices, runs the meshoptimizer passes and builds the LOD chain. Everything is deterministic.
void optimize(Primitive &p, const ModelImportSettings &settings, std::vector<Level> *levels) {
    STOK_PROFILE_ZONE("optimize primitive");
    // 1. weld
    // (two vertices only weld when their skin entries are equal too)
    std::vector<unsigned int> remap(p.vertices.size());
    const meshopt_Stream streams[2] = {{p.vertices.data(), sizeof(ModelVertex), sizeof(ModelVertex)},
                                       {p.skin.data(), sizeof(ModelSkinVertex), sizeof(ModelSkinVertex)}};
    const size_t unique = meshopt_generateVertexRemapMulti(remap.data(), p.indices.data(), p.indices.size(), p.vertices.size(), streams,
                                                           p.skin.empty() ? 1 : 2);
    std::vector<unsigned int> welded(p.indices.size());
    meshopt_remapIndexBuffer(welded.data(), p.indices.data(), p.indices.size(), remap.data());
    std::vector<ModelVertex> vertices(unique);
    meshopt_remapVertexBuffer(vertices.data(), p.vertices.data(), p.vertices.size(), sizeof(ModelVertex), remap.data());
    std::vector<ModelSkinVertex> skin(p.skin.empty() ? 0 : unique);
    if (!p.skin.empty()) {
        meshopt_remapVertexBuffer(skin.data(), p.skin.data(), p.skin.size(), sizeof(ModelSkinVertex), remap.data());
    }

    const float *positions = vertices[0].position;
    // 2. level 0: vertex cache order, then overdraw order
    std::vector<unsigned int> level0(welded.size());
    meshopt_optimizeVertexCache(level0.data(), welded.data(), welded.size(), vertices.size());
    meshopt_optimizeOverdraw(level0.data(), level0.data(), level0.size(), positions, vertices.size(), sizeof(ModelVertex),
                             OVERDRAW_THRESHOLD);

    levels->clear();
    levels->push_back({level0, 0.0f});

    // 3. the extra levels, each simplified from level 0
    for (const float ratio : settings.lodRatios) {
        const size_t wanted = std::max<size_t>(3, static_cast<size_t>(static_cast<double>(level0.size()) * ratio) / 3 * 3);
        Level level;
        level.indices.resize(level0.size());
        const size_t produced = meshopt_simplify(level.indices.data(), level0.data(), level0.size(), positions, vertices.size(),
                                                 sizeof(ModelVertex), wanted, SIMPLIFY_ERROR_LIMIT, 0, &level.error);
        level.indices.resize(produced);
        std::vector<unsigned int> ordered(produced);
        meshopt_optimizeVertexCache(ordered.data(), level.indices.data(), produced, vertices.size());
        level.indices = std::move(ordered);
        levels->push_back(std::move(level));
    }

    // 4. vertex fetch order from level 0; every other level only uses vertices level 0 uses
    std::vector<unsigned int> fetch(vertices.size());
    const size_t used = meshopt_optimizeVertexFetchRemap(fetch.data(), level0.data(), level0.size(), vertices.size());
    for (Level &level : *levels) {
        meshopt_remapIndexBuffer(level.indices.data(), level.indices.data(), level.indices.size(), fetch.data());
    }
    std::vector<ModelVertex> ordered(used);
    meshopt_remapVertexBuffer(ordered.data(), vertices.data(), vertices.size(), sizeof(ModelVertex), fetch.data());
    p.vertices = std::move(ordered);
    if (!skin.empty()) {
        std::vector<ModelSkinVertex> orderedSkin(used);
        meshopt_remapVertexBuffer(orderedSkin.data(), skin.data(), skin.size(), sizeof(ModelSkinVertex), fetch.data());
        p.skin = std::move(orderedSkin);
    }
}

glm::mat4 localTransform(const fg::Node &node) {
    if (const auto *matrix = std::get_if<fg::math::fmat4x4>(&node.transform)) {
        glm::mat4 m(1.0f);
        for (int column = 0; column < 4; ++column) {
            for (int row = 0; row < 4; ++row) {
                m[column][row] = (*matrix)[column][row];
            }
        }
        return m;
    }
    const fg::TRS &trs = std::get<fg::TRS>(node.transform);
    const glm::vec3 t(trs.translation[0], trs.translation[1], trs.translation[2]);
    const glm::vec3 s(trs.scale[0], trs.scale[1], trs.scale[2]);
    const glm::quat r(trs.rotation[3], trs.rotation[0], trs.rotation[1], trs.rotation[2]); // glm: w first
    return glm::translate(glm::mat4(1.0f), t) * glm::mat4_cast(glm::normalize(r)) * glm::scale(glm::mat4(1.0f), s);
}

std::string directoryOf(std::string_view path) {
    const size_t slash = path.find_last_of('/');
    return slash == std::string_view::npos ? std::string() : std::string(path.substr(0, slash));
}

// Gives every external buffer its bytes, read through the Vfs (fastgltf would use the real file system).
bool loadExternalBuffers(const Vfs &vfs, std::string_view sourcePath, fg::Asset &asset,
                         std::vector<std::vector<uint8_t>> &storage, std::string *error) {
    storage.clear();
    storage.reserve(asset.buffers.size());
    const std::string directory = directoryOf(sourcePath);
    for (size_t i = 0; i < asset.buffers.size(); ++i) {
        fg::Buffer &buffer = asset.buffers[i];
        if (const auto *uri = std::get_if<fg::sources::URI>(&buffer.data)) {
            if (!uri->uri.isLocalPath()) {
                return fail(error, std::format("buffer {} uses a non-local URI", i));
            }
            std::string relative(uri->uri.path());
            fg::URI::decodePercents(relative);
            std::string readError;
            auto bytes = vfs.readFile(directory + "/" + relative, &readError);
            if (!bytes) {
                return fail(error, std::format("buffer {}: {}", i, readError));
            }
            if (uri->fileByteOffset + buffer.byteLength > bytes->size()) {
                return fail(error, std::format("buffer {} ({}) is {} bytes but the glTF needs {}", i, relative, bytes->size(),
                                               uri->fileByteOffset + buffer.byteLength));
            }
            storage.push_back(std::move(*bytes));
            const std::vector<uint8_t> &kept = storage.back();
            buffer.data = fg::sources::ByteView{
                fg::span<const std::byte>(reinterpret_cast<const std::byte *>(kept.data()) + uri->fileByteOffset, buffer.byteLength),
                uri->mimeType};
        } else if (std::holds_alternative<std::monostate>(buffer.data) || std::holds_alternative<fg::sources::Fallback>(buffer.data)) {
            return fail(error, std::format("buffer {} has no data", i));
        }
    }
    return true;
}

// The encoded bytes of glTF image `imageIndex`: embedded (data URI, buffer view) or a file next to the glTF, read through the Vfs.
bool imageBytes(const Vfs &vfs, std::string_view sourcePath, const fg::Asset &asset, size_t imageIndex, std::vector<uint8_t> *out,
                std::string *error) {
    const fg::Image &image = asset.images[imageIndex];
    const auto copy = [&](const std::byte *data, size_t size) {
        out->assign(reinterpret_cast<const uint8_t *>(data), reinterpret_cast<const uint8_t *>(data) + size);
    };
    if (const auto *uri = std::get_if<fg::sources::URI>(&image.data)) {
        if (!uri->uri.isLocalPath()) {
            return fail(error, std::format("image {} uses a non-local URI", imageIndex));
        }
        std::string relative(uri->uri.path());
        fg::URI::decodePercents(relative);
        std::string readError;
        auto bytes = vfs.readFile(directoryOf(sourcePath) + "/" + relative, &readError);
        if (!bytes) {
            return fail(error, std::format("image {}: {}", imageIndex, readError));
        }
        if (uri->fileByteOffset > bytes->size()) {
            return fail(error, std::format("image {} ({}) is shorter than its byte offset", imageIndex, relative));
        }
        out->assign(bytes->begin() + static_cast<std::ptrdiff_t>(uri->fileByteOffset), bytes->end());
        return true;
    }
    if (const auto *array = std::get_if<fg::sources::Array>(&image.data)) {
        copy(array->bytes.data(), array->bytes.size());
        return true;
    }
    if (const auto *vector = std::get_if<fg::sources::Vector>(&image.data)) {
        copy(vector->bytes.data(), vector->bytes.size());
        return true;
    }
    if (const auto *view = std::get_if<fg::sources::ByteView>(&image.data)) {
        copy(view->bytes.data(), view->bytes.size());
        return true;
    }
    if (const auto *bufferView = std::get_if<fg::sources::BufferView>(&image.data)) {
        if (bufferView->bufferViewIndex >= asset.bufferViews.size()) {
            return fail(error, std::format("image {} uses buffer view {} of {}", imageIndex, bufferView->bufferViewIndex, asset.bufferViews.size()));
        }
        const fg::BufferView &range = asset.bufferViews[bufferView->bufferViewIndex];
        if (range.bufferIndex >= asset.buffers.size()) {
            return fail(error, std::format("image {}: buffer view {} uses buffer {} of {}", imageIndex, bufferView->bufferViewIndex,
                                           range.bufferIndex, asset.buffers.size()));
        }
        const std::byte *base = nullptr;
        size_t size = 0;
        const fg::DataSource &source = asset.buffers[range.bufferIndex].data;
        if (const auto *a = std::get_if<fg::sources::Array>(&source)) {
            base = a->bytes.data();
            size = a->bytes.size();
        } else if (const auto *v = std::get_if<fg::sources::Vector>(&source)) {
            base = v->bytes.data();
            size = v->bytes.size();
        } else if (const auto *b = std::get_if<fg::sources::ByteView>(&source)) {
            base = b->bytes.data();
            size = b->bytes.size();
        }
        if (base == nullptr || range.byteOffset > size || range.byteLength > size - range.byteOffset) {
            return fail(error, std::format("image {}: buffer view {} is outside its buffer", imageIndex, bufferView->bufferViewIndex));
        }
        copy(base + range.byteOffset, range.byteLength);
        return true;
    }
    return fail(error, std::format("image {} has no data", imageIndex));
}

// glTF materials -> MaterialData, and the images they use -> texture jobs (Task 3.5).
bool convertMaterials(const Vfs &vfs, std::string_view sourcePath, const fg::Asset &asset, Guid modelGuid, ModelMaterials *out,
                      std::string *error) {
    ModelMaterials result;
    const auto reference = [&](const auto &info, MaterialTexture slot, const char *role, TextureKind kind, size_t materialIndex,
                               MaterialData &material) {
        if (info.textureIndex >= asset.textures.size()) {
            return fail(error, std::format("material {} refers to texture {} of {}", materialIndex, info.textureIndex, asset.textures.size()));
        }
        const fg::Texture &texture = asset.textures[info.textureIndex];
        if (!texture.imageIndex.has_value() || *texture.imageIndex >= asset.images.size()) {
            STOK_LOG_WARN(Cooker, "{}: material {} uses texture {} without a usable image; the texture is dropped", sourcePath, materialIndex,
                          info.textureIndex);
            return true;
        }
        const Guid guid = modelImageGuid(modelGuid, role, static_cast<uint32_t>(*texture.imageIndex));
        material.textures[static_cast<size_t>(slot)] = guid;
        for (const ModelImageJob &job : result.images) {
            if (job.guid == guid) {
                return true;
            }
        }
        ModelImageJob job;
        job.guid = guid;
        job.kind = kind;
        job.name = std::format("{}#image {}", sourcePath, *texture.imageIndex);
        if (!imageBytes(vfs, sourcePath, asset, *texture.imageIndex, &job.bytes, error)) {
            return false;
        }
        result.images.push_back(std::move(job));
        return true;
    };

    for (size_t i = 0; i < asset.materials.size(); ++i) {
        const fg::Material &source = asset.materials[i];
        MaterialData material;
        for (size_t c = 0; c < 4; ++c) {
            material.baseColorFactor[c] = source.pbrData.baseColorFactor[c];
        }
        for (size_t c = 0; c < 3; ++c) {
            material.emissiveFactor[c] = source.emissiveFactor[c];
        }
        material.metallicFactor = source.pbrData.metallicFactor;
        material.roughnessFactor = source.pbrData.roughnessFactor;
        material.alphaMode = source.alphaMode == fg::AlphaMode::Mask    ? AlphaMode::Mask
                             : source.alphaMode == fg::AlphaMode::Blend ? AlphaMode::Blend
                                                                         : AlphaMode::Opaque;
        material.alphaCutoff = std::clamp(static_cast<float>(source.alphaCutoff), 0.0f, 1.0f);
        material.doubleSided = source.doubleSided;
        if (source.pbrData.baseColorTexture.has_value() &&
            !reference(*source.pbrData.baseColorTexture, MaterialTexture::BaseColor, "color", TextureKind::Color, i, material)) {
            return false;
        }
        if (source.normalTexture.has_value() &&
            !reference(*source.normalTexture, MaterialTexture::Normal, "normal", TextureKind::Normal, i, material)) {
            return false;
        }
        if (source.pbrData.metallicRoughnessTexture.has_value() &&
            !reference(*source.pbrData.metallicRoughnessTexture, MaterialTexture::MetallicRoughness, "data", TextureKind::Data, i,
                       material)) {
            return false;
        }
        if (source.occlusionTexture.has_value() &&
            !reference(*source.occlusionTexture, MaterialTexture::Occlusion, "mask", TextureKind::Mask, i, material)) {
            return false;
        }
        if (source.emissiveTexture.has_value() &&
            !reference(*source.emissiveTexture, MaterialTexture::Emissive, "color", TextureKind::Color, i, material)) {
            return false;
        }
        result.materials.push_back(material);
    }
    *out = std::move(result);
    return true;
}

// ---- skin and animation (Task 7.8b, decision 054) -------------------------------------------------------------------------------------

struct Trs {
    glm::vec3 t{0.0f};
    glm::quat r{1.0f, 0.0f, 0.0f, 0.0f};
    glm::vec3 s{1.0f};
};

Trs decompose(const glm::mat4 &m) {
    Trs out;
    out.t = glm::vec3(m[3]);
    glm::vec3 x(m[0]), y(m[1]), z(m[2]);
    out.s = glm::vec3(glm::length(x), glm::length(y), glm::length(z));
    if (glm::determinant(glm::mat3(m)) < 0.0f) {
        out.s.x = -out.s.x; // a mirrored node: the sign goes on x
    }
    if (out.s.x != 0.0f && out.s.y != 0.0f && out.s.z != 0.0f) {
        out.r = glm::normalize(glm::quat_cast(glm::mat3(x / out.s.x, y / out.s.y, z / out.s.z)));
    }
    return out;
}

Trs nodeTrs(const fg::Node &node) {
    if (const auto *trs = std::get_if<fg::TRS>(&node.transform)) {
        Trs out;
        out.t = glm::vec3(trs->translation[0], trs->translation[1], trs->translation[2]);
        out.r = glm::normalize(glm::quat(trs->rotation[3], trs->rotation[0], trs->rotation[1], trs->rotation[2]));
        out.s = glm::vec3(trs->scale[0], trs->scale[1], trs->scale[2]);
        return out;
    }
    return decompose(localTransform(node));
}

glm::mat4 toMatrix(const Trs &t) {
    return glm::translate(glm::mat4(1.0f), t.t) * glm::mat4_cast(t.r) * glm::scale(glm::mat4(1.0f), t.s);
}

// The first glTF skin as a skeleton: joints sorted parent before child (stable by depth in the joint hierarchy), the bind pose from the
// joint nodes' local transforms (a root joint under non-joint nodes takes their accumulated transform with it, because glTF ignores the
// skinned mesh node's own transform). `jointRemap[i]` is the skeleton index of the skin's joint i; `nodeToJoint` maps node -> skeleton index
// (-1 = not a joint).
bool buildSkeleton(const fg::Asset &asset, std::string_view sourcePath, ModelData *model, std::vector<uint16_t> *jointRemap,
                   std::vector<int32_t> *nodeToJoint, std::string *error) {
    const fg::Skin &skin = asset.skins[0];
    if (skin.joints.empty() || skin.joints.size() > MODEL_MAX_JOINTS) {
        return fail(error, std::format("skin 0 has {} joints (1 to {} are supported)", skin.joints.size(), MODEL_MAX_JOINTS));
    }
    if (asset.skins.size() > 1) {
        STOK_LOG_WARN(Cooker, "{}: {} skins; only skin 0 is imported", sourcePath, asset.skins.size());
    }
    const size_t nodeCount = asset.nodes.size();
    std::vector<int64_t> parentOf(nodeCount, -1);
    for (size_t n = 0; n < nodeCount; ++n) {
        for (const size_t child : asset.nodes[n].children) {
            if (child < nodeCount) {
                parentOf[child] = static_cast<int64_t>(n);
            }
        }
    }
    std::vector<int32_t> slotOfNode(nodeCount, -1); // node -> index in the skin's joint list
    for (size_t i = 0; i < skin.joints.size(); ++i) {
        if (skin.joints[i] >= nodeCount || slotOfNode[skin.joints[i]] >= 0) {
            return fail(error, std::format("skin 0 joint {} is not a node or is listed twice", i));
        }
        slotOfNode[skin.joints[i]] = static_cast<int32_t>(i);
    }
    const auto depth = [&](size_t slot) {
        size_t d = 0;
        for (int64_t n = parentOf[skin.joints[slot]]; n >= 0 && d <= nodeCount; n = parentOf[static_cast<size_t>(n)]) {
            d += slotOfNode[static_cast<size_t>(n)] >= 0 ? 1 : 0;
        }
        return d;
    };
    std::vector<size_t> order(skin.joints.size());
    for (size_t i = 0; i < order.size(); ++i) {
        order[i] = i;
    }
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return depth(a) < depth(b); });

    jointRemap->assign(skin.joints.size(), 0);
    nodeToJoint->assign(nodeCount, -1);
    for (size_t k = 0; k < order.size(); ++k) {
        (*jointRemap)[order[k]] = static_cast<uint16_t>(k);
        (*nodeToJoint)[skin.joints[order[k]]] = static_cast<int32_t>(k);
    }
    const auto worldOfParent = [&](size_t node) {
        std::vector<size_t> chain;
        for (int64_t n = parentOf[node]; n >= 0 && chain.size() <= nodeCount; n = parentOf[static_cast<size_t>(n)]) {
            chain.push_back(static_cast<size_t>(n));
        }
        glm::mat4 world(1.0f);
        for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
            world = world * localTransform(asset.nodes[*it]);
        }
        return world;
    };

    std::vector<glm::mat4> modelSpace(order.size());
    std::vector<std::string> used;
    for (size_t k = 0; k < order.size(); ++k) {
        const size_t node = skin.joints[order[k]];
        ModelJoint joint;
        joint.name = std::string(asset.nodes[node].name);
        if (joint.name.empty()) {
            joint.name = std::format("joint_{}", k);
        }
        while (std::find(used.begin(), used.end(), joint.name) != used.end()) {
            joint.name += std::format("#{}", k);
        }
        used.push_back(joint.name);
        int64_t jointParent = -1; // the nearest joint ancestor
        for (int64_t n = parentOf[node]; n >= 0; n = parentOf[static_cast<size_t>(n)]) {
            if ((*nodeToJoint)[static_cast<size_t>(n)] >= 0) {
                jointParent = n;
                break;
            }
        }
        glm::mat4 local = localTransform(asset.nodes[node]);
        if (jointParent < 0) {
            local = worldOfParent(node) * local;
            joint.parent = -1;
            modelSpace[k] = local;
        } else {
            joint.parent = (*nodeToJoint)[static_cast<size_t>(jointParent)];
            // nodes between the two joints (rare) fold into this joint's local transform
            glm::mat4 between(1.0f);
            std::vector<size_t> chain;
            for (int64_t n = parentOf[node]; n != jointParent; n = parentOf[static_cast<size_t>(n)]) {
                chain.push_back(static_cast<size_t>(n));
            }
            for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
                between = between * localTransform(asset.nodes[*it]);
            }
            local = between * local;
            modelSpace[k] = modelSpace[static_cast<size_t>(joint.parent)] * local;
        }
        const Trs trs = decompose(local);
        std::copy_n(&trs.t[0], 3, joint.translation);
        joint.rotation[0] = trs.r.x;
        joint.rotation[1] = trs.r.y;
        joint.rotation[2] = trs.r.z;
        joint.rotation[3] = trs.r.w;
        std::copy_n(&trs.s[0], 3, joint.scale);
        model->joints.push_back(std::move(joint));
    }

    // The runtime derives the inverse bind matrices from the pose above; say so when the file's own matrices disagree.
    if (skin.inverseBindMatrices.has_value()) {
        const fg::Accessor &accessor = asset.accessors[*skin.inverseBindMatrices];
        if (accessor.count == skin.joints.size()) {
            float worst = 0.0f;
            fg::iterateAccessorWithIndex<fg::math::fmat4x4>(asset, accessor, [&](fg::math::fmat4x4 m, size_t slot) {
                glm::mat4 file;
                for (int c = 0; c < 4; ++c) {
                    for (int r = 0; r < 4; ++r) {
                        file[c][r] = m[c][r];
                    }
                }
                const glm::mat4 derived = glm::inverse(modelSpace[(*jointRemap)[slot]]);
                for (int c = 0; c < 4; ++c) {
                    for (int r = 0; r < 4; ++r) {
                        worst = std::max(worst, std::abs(file[c][r] - derived[c][r]));
                    }
                }
            });
            if (worst > 1e-3f) {
                STOK_LOG_WARN(Cooker,
                              "{}: the skin's inverse bind matrices differ from its joint node pose by {:.4f}; the node pose is used",
                              sourcePath, worst);
            }
        }
    }
    return true;
}

// Reads a sampler's input times and output values; CubicSpline outputs keep the spline vertex of each key, Step is treated as linear.
bool readSampler(const fg::Asset &asset, const fg::AnimationSampler &sampler, size_t components, std::string_view where,
                 std::vector<float> *times, std::vector<float> *values, std::string *error) {
    const fg::Accessor &input = asset.accessors[sampler.inputAccessor];
    const fg::Accessor &output = asset.accessors[sampler.outputAccessor];
    const bool cubic = sampler.interpolation == fg::AnimationInterpolation::CubicSpline;
    if (sampler.interpolation == fg::AnimationInterpolation::Step) {
        STOK_LOG_WARN(Cooker, "{}: step interpolation is played as linear", where);
    } else if (cubic) {
        STOK_LOG_WARN(Cooker, "{}: cubic spline tangents are dropped; the keys are played as linear", where);
    }
    if (input.count == 0 || output.count != input.count * (cubic ? 3 : 1)) {
        return fail(error, std::format("{}: {} key times but {} values", where, input.count, output.count));
    }
    times->resize(input.count);
    fg::iterateAccessorWithIndex<float>(asset, input, [&](float v, size_t i) { (*times)[i] = v; });
    values->resize(input.count * components);
    const auto store = [&](const auto &v, size_t i) {
        const size_t key = cubic ? i / 3 : i;
        if (cubic && i % 3 != 1) {
            return;
        }
        for (size_t c = 0; c < components; ++c) {
            (*values)[key * components + c] = v[c];
        }
    };
    if (components == 3) {
        fg::iterateAccessorWithIndex<fg::math::fvec3>(asset, output, [&](fg::math::fvec3 v, size_t i) { store(v, i); });
    } else {
        fg::iterateAccessorWithIndex<fg::math::fvec4>(asset, output, [&](fg::math::fvec4 v, size_t i) { store(v, i); });
    }
    return true;
}

bool buildClips(const fg::Asset &asset, std::string_view sourcePath, const std::vector<int32_t> &nodeToJoint, ModelData *model,
                std::string *error) {
    std::vector<std::string> usedNames;
    for (size_t a = 0; a < asset.animations.size(); ++a) {
        const fg::Animation &animation = asset.animations[a];
        ModelClip clip;
        clip.name = std::string(animation.name);
        if (clip.name.empty()) {
            clip.name = std::format("animation_{}", a);
        }
        while (std::find(usedNames.begin(), usedNames.end(), clip.name) != usedNames.end()) {
            clip.name += std::format("#{}", a);
        }
        std::vector<int32_t> trackOfJoint(model->joints.size(), -1);
        size_t ignored = 0;
        for (size_t c = 0; c < animation.channels.size(); ++c) {
            const fg::AnimationChannel &channel = animation.channels[c];
            const std::string where = std::format("{}: animation \"{}\" channel {}", sourcePath, clip.name, c);
            if (!channel.nodeIndex.has_value() || *channel.nodeIndex >= nodeToJoint.size() || nodeToJoint[*channel.nodeIndex] < 0 ||
                channel.path == fg::AnimationPath::Weights) {
                ++ignored;
                continue;
            }
            if (channel.samplerIndex >= animation.samplers.size()) {
                return fail(error, where + " refers to a missing sampler");
            }
            const int32_t joint = nodeToJoint[*channel.nodeIndex];
            if (trackOfJoint[static_cast<size_t>(joint)] < 0) {
                trackOfJoint[static_cast<size_t>(joint)] = static_cast<int32_t>(clip.tracks.size());
                clip.tracks.emplace_back();
                clip.tracks.back().joint = static_cast<uint32_t>(joint);
            }
            ModelClipTrack &track = clip.tracks[static_cast<size_t>(trackOfJoint[static_cast<size_t>(joint)])];
            std::vector<float> *times = nullptr, *values = nullptr;
            size_t components = 3;
            switch (channel.path) {
            case fg::AnimationPath::Translation:
                times = &track.translationTimes, values = &track.translations;
                break;
            case fg::AnimationPath::Rotation:
                times = &track.rotationTimes, values = &track.rotations;
                components = 4;
                break;
            default:
                times = &track.scaleTimes, values = &track.scales;
                break;
            }
            if (!times->empty()) {
                return fail(error, where + " animates the same property of a joint twice");
            }
            if (!readSampler(asset, animation.samplers[channel.samplerIndex], components, where, times, values, error)) {
                return false;
            }
            for (size_t k = 0; k < times->size(); ++k) {
                if (!std::isfinite((*times)[k]) || (*times)[k] < 0.0f || (k > 0 && (*times)[k] <= (*times)[k - 1])) {
                    return fail(error, where + " has key times that are negative, not finite or not strictly increasing");
                }
                clip.duration = std::max(clip.duration, (*times)[k]);
            }
        }
        if (ignored > 0) {
            STOK_LOG_WARN(Cooker, "{}: animation \"{}\": {} channels target nodes outside the skin or morph weights and are ignored", sourcePath,
                          clip.name, ignored);
        }
        if (clip.tracks.empty() || !(clip.duration > 0.0f)) {
            STOK_LOG_WARN(Cooker, "{}: animation \"{}\" has no joint keys or lasts 0 seconds and is skipped", sourcePath, clip.name);
            continue;
        }
        usedNames.push_back(clip.name);
        model->clips.push_back(std::move(clip));
    }
    return true;
}

// ---- lightmap UVs (Task 11.9a, decision 103) ------------------------------------------------------------------------------------------

struct AtlasDeleter {
    void operator()(xatlas::Atlas *atlas) const { xatlas::Destroy(atlas); }
};

constexpr uint32_t MAX_LIGHTMAP_SIZE = 8192; // texels; a bigger atlas gets a lower texel density instead

// Unwraps every submesh of a static model into ONE atlas with xatlas and stores the result as the model's lightmap UV stream. xatlas splits
// vertices along chart borders, so the vertex arrays grow: every stream is remapped (the skin never exists here), the LOD 0 triangles keep
// their order and corners (checked, so the picture of the model cannot change), the coarser LODs pick the split copy that fits their triangle.
bool generateLightmapUvs(ModelData &model, const ModelImportSettings &settings, ModelImportStats &stats, std::string *error) {
    STOK_PROFILE_ZONE("lightmap uvs");
    const auto started = std::chrono::steady_clock::now();
    const size_t submeshCount = model.submeshes.size();

    // texels per metre are meant in the scene, so positions go through the (first) instance's uniform scale
    std::vector<float> meshScale(model.meshes.size(), 1.0f);
    std::vector<bool> scaleSeen(model.meshes.size(), false);
    for (const ModelInstance &instance : model.instances) {
        if (!scaleSeen[instance.meshIndex]) {
            scaleSeen[instance.meshIndex] = true;
            const float *w = instance.world;
            const double det = double(w[0]) * (double(w[5]) * w[10] - double(w[6]) * w[9])
                               - double(w[4]) * (double(w[1]) * w[10] - double(w[2]) * w[9])
                               + double(w[8]) * (double(w[1]) * w[6] - double(w[2]) * w[5]);
            const double scale = std::cbrt(std::fabs(det));
            if (scale > 1e-6 && std::isfinite(scale)) {
                meshScale[instance.meshIndex] = static_cast<float>(scale);
            }
        }
    }
    std::vector<float> submeshScale(submeshCount, 1.0f);
    for (size_t m = 0; m < model.meshes.size(); ++m) {
        for (uint32_t s = 0; s < model.meshes[m].submeshCount; ++s) {
            submeshScale[model.meshes[m].firstSubmesh + s] = meshScale[m];
        }
    }

    std::unique_ptr<xatlas::Atlas, AtlasDeleter> atlas(xatlas::Create());
    std::vector<std::vector<float>> positions(submeshCount);
    for (size_t s = 0; s < submeshCount; ++s) {
        const ModelSubmesh &sub = model.submeshes[s];
        const ModelLod &lod0 = model.lod(s, 0);
        std::vector<float> &p = positions[s];
        p.resize(size_t(sub.vertexCount) * 3);
        for (uint32_t v = 0; v < sub.vertexCount; ++v) {
            for (int k = 0; k < 3; ++k) {
                p[size_t(v) * 3 + k] = model.vertices[size_t(sub.vertexOffset) + v].position[k] * submeshScale[s];
            }
        }
        xatlas::MeshDecl decl;
        decl.vertexPositionData = p.data();
        decl.vertexPositionStride = 3 * sizeof(float);
        decl.vertexNormalData = model.vertices[sub.vertexOffset].normal;
        decl.vertexNormalStride = sizeof(ModelVertex);
        decl.vertexCount = sub.vertexCount;
        decl.indexData = model.indices.data() + lod0.firstIndex;
        decl.indexCount = lod0.indexCount;
        decl.indexFormat = xatlas::IndexFormat::UInt32;
        const xatlas::AddMeshError added = xatlas::AddMesh(atlas.get(), decl);
        if (added != xatlas::AddMeshError::Success) {
            return fail(error, std::format("xatlas rejected submesh {}: {}", s, xatlas::StringForEnum(added)));
        }
    }
    xatlas::AddMeshJoin(atlas.get());
    xatlas::ComputeCharts(atlas.get(), xatlas::ChartOptions{});
    xatlas::PackOptions pack;
    pack.padding = settings.lightmapPadding;
    pack.bilinear = true;
    pack.texelsPerUnit = settings.lightmapTexelsPerMeter;
    for (int attempt = 0;; ++attempt) {
        xatlas::PackCharts(atlas.get(), pack);
        const uint32_t largest = std::max(atlas->width, atlas->height);
        if (largest <= MAX_LIGHTMAP_SIZE) {
            break;
        }
        if (attempt >= 8) {
            return fail(error, std::format("the lightmap atlas would be {}x{} texels (limit {}); lower lightmapTexelsPerMeter", atlas->width,
                                           atlas->height, MAX_LIGHTMAP_SIZE));
        }
        pack.texelsPerUnit = atlas->texelsPerUnit * 0.97f * static_cast<float>(MAX_LIGHTMAP_SIZE) / static_cast<float>(largest);
    }
    if (atlas->width == 0 || atlas->height == 0 || atlas->atlasCount > 1 || atlas->meshCount != submeshCount) {
        STOK_LOG_WARN(Cooker, "xatlas produced no usable atlas ({}x{}, {} atlases): the model has no lightmap UVs", atlas->width, atlas->height,
                      atlas->atlasCount);
        return true;
    }
    const float invWidth = 1.0f / static_cast<float>(atlas->width), invHeight = 1.0f / static_cast<float>(atlas->height);

    std::vector<ModelVertex> vertices;
    std::vector<ModelLightmapUv> uvs;
    vertices.reserve(model.vertices.size() + model.vertices.size() / 4);
    uvs.reserve(vertices.capacity());
    int64_t sourceVertices = 0;
    for (size_t s = 0; s < submeshCount; ++s) {
        ModelSubmesh &sub = model.submeshes[s];
        const xatlas::Mesh &out = atlas->meshes[s];
        const ModelVertex *old = model.vertices.data() + sub.vertexOffset;
        const ModelLod &lod0 = model.lod(s, 0);
        if (out.indexCount != lod0.indexCount) {
            return fail(error, std::format("xatlas returned {} indices for submesh {}, expected {}", out.indexCount, s, lod0.indexCount));
        }
        for (uint32_t i = 0; i < out.indexCount; ++i) {
            if (out.indexArray[i] >= out.vertexCount || out.vertexArray[out.indexArray[i]].xref != model.indices[size_t(lod0.firstIndex) + i]) {
                return fail(error, std::format("xatlas changed the corners of triangle {} of submesh {}", i / 3, s));
            }
        }

        // the split copies of every old vertex (CSR: first[v] .. first[v + 1])
        std::vector<uint32_t> first(size_t(sub.vertexCount) + 1, 0);
        for (uint32_t j = 0; j < out.vertexCount; ++j) {
            ++first[size_t(out.vertexArray[j].xref) + 1];
        }
        for (size_t v = 0; v < sub.vertexCount; ++v) {
            first[v + 1] += first[v];
        }
        std::vector<uint32_t> copies(out.vertexCount), fill(first.begin(), first.end() - 1);
        for (uint32_t j = 0; j < out.vertexCount; ++j) {
            copies[fill[out.vertexArray[j].xref]++] = j;
        }
        const auto copyIn = [&](uint32_t oldVertex, int32_t chart) -> uint32_t {
            for (uint32_t k = first[oldVertex]; k < first[size_t(oldVertex) + 1]; ++k) {
                if (out.vertexArray[copies[k]].chartIndex == chart) {
                    return copies[k];
                }
            }
            return UINT32_MAX;
        };

        // the new index lists: level 0 straight from xatlas, the others through the copy that fits all three corners
        const uint32_t lodCount = model.lodCount;
        std::vector<std::vector<unsigned int>> levels(lodCount);
        levels[0].assign(out.indexArray, out.indexArray + out.indexCount);
        for (uint32_t level = 1; level < lodCount; ++level) {
            const ModelLod &lod = model.lod(s, level);
            std::vector<unsigned int> &mapped = levels[level];
            mapped.resize(lod.indexCount);
            for (uint32_t i = 0; i < lod.indexCount; i += 3) {
                const uint32_t corner[3] = {model.indices[size_t(lod.firstIndex) + i], model.indices[size_t(lod.firstIndex) + i + 1],
                                            model.indices[size_t(lod.firstIndex) + i + 2]};
                uint32_t pick[3] = {copies[first[corner[0]]], copies[first[corner[1]]], copies[first[corner[2]]]};
                for (uint32_t k = first[corner[0]]; k < first[size_t(corner[0]) + 1]; ++k) {
                    const int32_t chart = out.vertexArray[copies[k]].chartIndex;
                    const uint32_t b = copyIn(corner[1], chart), c = copyIn(corner[2], chart);
                    if (b != UINT32_MAX && c != UINT32_MAX) {
                        pick[0] = copies[k];
                        pick[1] = b;
                        pick[2] = c;
                        break;
                    }
                }
                for (int k = 0; k < 3; ++k) {
                    mapped[i + k] = pick[k];
                }
            }
        }

        // vertex fetch order from level 0, as optimize() did before the split
        std::vector<unsigned int> fetch(out.vertexCount);
        const size_t used = meshopt_optimizeVertexFetchRemap(fetch.data(), levels[0].data(), levels[0].size(), out.vertexCount);
        std::vector<ModelVertex> splitVertices(out.vertexCount);
        std::vector<ModelLightmapUv> splitUvs(out.vertexCount);
        for (uint32_t j = 0; j < out.vertexCount; ++j) {
            const xatlas::Vertex &v = out.vertexArray[j];
            splitVertices[j] = old[v.xref];
            const float u = v.atlasIndex < 0 ? 0.0f : v.uv[0] * invWidth, w = v.atlasIndex < 0 ? 0.0f : v.uv[1] * invHeight;
            splitUvs[j].uv[0] = std::clamp(u, 0.0f, 1.0f);
            splitUvs[j].uv[1] = std::clamp(w, 0.0f, 1.0f);
        }
        std::vector<ModelVertex> orderedVertices(used);
        std::vector<ModelLightmapUv> orderedUvs(used);
        meshopt_remapVertexBuffer(orderedVertices.data(), splitVertices.data(), splitVertices.size(), sizeof(ModelVertex), fetch.data());
        meshopt_remapVertexBuffer(orderedUvs.data(), splitUvs.data(), splitUvs.size(), sizeof(ModelLightmapUv), fetch.data());
        for (uint32_t level = 0; level < lodCount; ++level) {
            std::vector<unsigned int> &indices = levels[level];
            meshopt_remapIndexBuffer(indices.data(), indices.data(), indices.size(), fetch.data());
            const ModelLod &lod = model.lod(s, level);
            std::copy(indices.begin(), indices.end(), model.indices.begin() + lod.firstIndex);
        }
        sourceVertices += sub.vertexCount;
        sub.vertexOffset = static_cast<uint32_t>(vertices.size());
        sub.vertexCount = static_cast<uint32_t>(used);
        vertices.insert(vertices.end(), orderedVertices.begin(), orderedVertices.end());
        uvs.insert(uvs.end(), orderedUvs.begin(), orderedUvs.end());
    }
    stats.lightmapSplitVertices = static_cast<int64_t>(vertices.size()) - sourceVertices;
    model.vertices = std::move(vertices);
    model.lightmapUvs = std::move(uvs);
    model.lightmapWidth = atlas->width;
    model.lightmapHeight = atlas->height;
    model.lightmapPadding = settings.lightmapPadding;
    stats.lightmapCharts = atlas->chartCount;
    stats.lightmapWidth = atlas->width;
    stats.lightmapHeight = atlas->height;
    stats.lightmapMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
    STOK_LOG_INFO(Cooker, "lightmap UVs: {} charts in a {}x{} atlas ({:.1f} texels/m), {} vertices added by splitting, {:.0f} ms", atlas->chartCount,
                  atlas->width, atlas->height, atlas->texelsPerUnit, stats.lightmapSplitVertices, stats.lightmapMs);
    return true;
}

} // namespace

bool ModelImportSettings::parse(std::string_view settingsJson, ModelImportSettings *out, std::string *error) {
    ModelImportSettings settings;
    if (settingsJson.empty()) {
        *out = settings;
        return true;
    }
    const nlohmann::json json = nlohmann::json::parse(settingsJson, nullptr, false);
    if (!json.is_object()) {
        return fail(error, "model settings are not a JSON object");
    }
    for (const auto &[key, value] : json.items()) {
        if (key == "lightmapTexelsPerMeter") {
            if (!value.is_number() || !(value.get<double>() >= 0.0 && value.get<double>() <= MAX_TEXELS_PER_METER)) {
                return fail(error, std::format("lightmapTexelsPerMeter must be a number from 0 (no lightmap UVs) to {}", MAX_TEXELS_PER_METER));
            }
            settings.lightmapTexelsPerMeter = value.get<float>();
            continue;
        }
        if (key == "lightmapPadding") {
            if (!value.is_number_integer() || value.get<int64_t>() < 0 || value.get<int64_t>() > MAX_LIGHTMAP_PADDING) {
                return fail(error, std::format("lightmapPadding must be an integer from 0 to {} (texels)", MAX_LIGHTMAP_PADDING));
            }
            settings.lightmapPadding = value.get<uint32_t>();
            continue;
        }
        if (key != "lodRatios") {
            return fail(error, std::format("unknown model setting '{}'", key));
        }
        if (!value.is_array() || value.size() > MODEL_MAX_LODS - 1) {
            return fail(error, std::format("lodRatios must be an array of at most {} numbers", MODEL_MAX_LODS - 1));
        }
        settings.lodRatios.clear();
        for (const auto &entry : value) {
            if (!entry.is_number()) {
                return fail(error, "lodRatios must contain only numbers");
            }
            const float ratio = entry.get<float>();
            if (!(ratio > 0.0f && ratio < 1.0f) || (!settings.lodRatios.empty() && ratio >= settings.lodRatios.back())) {
                return fail(error, "lodRatios must be strictly decreasing, each between 0 and 1 (exclusive)");
            }
            settings.lodRatios.push_back(ratio);
        }
    }
    *out = std::move(settings);
    return true;
}

bool importModel(const Vfs &vfs, std::string_view sourcePath, const ModelImportSettings &settings, ModelData *out,
                 ModelImportStats *stats, std::string *error, ModelMaterials *materials, Guid modelGuid) {
    STOK_PROFILE_ZONE("import model");
    const auto started = std::chrono::steady_clock::now();
    ModelImportStats localStats;

    std::string readError;
    const auto bytes = vfs.readFile(sourcePath, &readError);
    if (!bytes) {
        return fail(error, readError);
    }
    auto data = fg::GltfDataBuffer::FromBytes(reinterpret_cast<const std::byte *>(bytes->data()), bytes->size());
    if (data.error() != fg::Error::None) {
        return fail(error, std::format("cannot read the glTF data: {}", fg::getErrorMessage(data.error())));
    }
    // Material extensions our PBR model does not use: accepted (a file may mark them required) and
    // ignored, so such a material imports as plain metallic-roughness.
    fg::Parser parser(fg::Extensions::KHR_materials_transmission | fg::Extensions::KHR_materials_clearcoat |
                      fg::Extensions::KHR_materials_ior | fg::Extensions::KHR_materials_volume);
    auto parsed = parser.loadGltf(data.get(), std::filesystem::path(), fg::Options::None);
    if (parsed.error() != fg::Error::None) {
        return fail(error, std::format("invalid glTF: {}", fg::getErrorMessage(parsed.error())));
    }
    fg::Asset &asset = parsed.get();
    std::vector<std::vector<uint8_t>> bufferStorage;
    if (!loadExternalBuffers(vfs, sourcePath, asset, bufferStorage, error)) {
        return false;
    }

    ModelData model;
    model.lodCount = static_cast<uint32_t>(1 + settings.lodRatios.size());
    std::vector<size_t> meshFirstSubmesh;

    // Skin 0 (Task 7.8b): the skeleton first, because the primitives' JOINTS_0 refer to it.
    std::vector<uint16_t> jointRemap;
    std::vector<int32_t> nodeToJoint;
    std::vector<bool> meshIsSkinned(asset.meshes.size(), false);
    if (!asset.skins.empty()) {
        if (!buildSkeleton(asset, sourcePath, &model, &jointRemap, &nodeToJoint, error)) {
            return false;
        }
        for (const fg::Node &node : asset.nodes) {
            if (node.skinIndex.has_value() && *node.skinIndex == 0 && node.meshIndex.has_value() && *node.meshIndex < meshIsSkinned.size()) {
                meshIsSkinned[*node.meshIndex] = true;
            }
        }
    }
    const std::vector<uint16_t> noJoints;

    for (size_t m = 0; m < asset.meshes.size(); ++m) {
        ModelMesh mesh{};
        mesh.firstSubmesh = static_cast<uint32_t>(model.submeshes.size());
        bool haveBounds = false;
        const auto &primitives = asset.meshes[m].primitives;
        for (size_t pi = 0; pi < primitives.size(); ++pi) {
            if (primitives[pi].type != fg::PrimitiveType::Triangles) {
                STOK_LOG_WARN(Cooker, "{}: mesh {} primitive {} is not a triangle list and is skipped", sourcePath, m, pi);
                continue;
            }
            Primitive primitive;
            if (!readPrimitive(asset, primitives[pi], m, pi, meshIsSkinned[m] ? jointRemap : noJoints, &primitive, error)) {
                return false;
            }
            if (primitive.indices.empty()) {
                STOK_LOG_WARN(Cooker, "{}: mesh {} primitive {} has no triangles and is skipped", sourcePath, m, pi);
                continue;
            }
            localStats.sourceVertices += static_cast<int64_t>(primitive.vertices.size());
            std::vector<Level> levels;
            optimize(primitive, settings, &levels);

            ModelSubmesh submesh{};
            submesh.vertexOffset = static_cast<uint32_t>(model.vertices.size());
            submesh.vertexCount = static_cast<uint32_t>(primitive.vertices.size());
            submesh.materialSlot = primitive.materialSlot;
            submesh.flags = (primitive.hasTangents ? SUBMESH_HAS_TANGENTS : 0u) | (primitive.generatedTangents ? SUBMESH_TANGENTS_GENERATED : 0u);
            submesh.bounds = computeBounds(primitive.vertices);
            model.vertices.insert(model.vertices.end(), primitive.vertices.begin(), primitive.vertices.end());
            if (model.skinned()) {
                if (primitive.skin.empty()) {
                    primitive.skin.assign(primitive.vertices.size(), ModelSkinVertex{}); // zero weights: not driven by the skin
                }
                model.skin.insert(model.skin.end(), primitive.skin.begin(), primitive.skin.end());
            }
            for (size_t li = 0; li < levels.size(); ++li) {
                const Level &level = levels[li];
                ModelLod lod{};
                lod.firstIndex = static_cast<uint32_t>(model.indices.size());
                lod.indexCount = static_cast<uint32_t>(level.indices.size());
                lod.error = level.error;
                model.indices.insert(model.indices.end(), level.indices.begin(), level.indices.end());
                model.lods.push_back(lod);
                localStats.trianglesPerLod[li] += static_cast<int64_t>(level.indices.size() / 3);
            }
            mesh.bounds = haveBounds ? mergeBounds(mesh.bounds, submesh.bounds) : submesh.bounds;
            haveBounds = true;
            model.submeshes.push_back(submesh);
            ++mesh.submeshCount;
            localStats.generatedNormals += primitive.generatedNormals ? 1 : 0;
            localStats.missingTangents += primitive.hasTangents ? 0 : 1;
        }
        model.meshes.push_back(mesh);
    }
    if (model.submeshes.empty()) {
        return fail(error, "the glTF has no triangle geometry");
    }

    // Instances: walk the default scene (or scene 0, or every root node) depth first, children in file order.
    std::vector<size_t> roots;
    if (!asset.scenes.empty()) {
        const size_t sceneIndex = asset.defaultScene.has_value() ? *asset.defaultScene : 0;
        if (sceneIndex >= asset.scenes.size()) {
            return fail(error, std::format("default scene {} does not exist", sceneIndex));
        }
        roots.assign(asset.scenes[sceneIndex].nodeIndices.begin(), asset.scenes[sceneIndex].nodeIndices.end());
    } else {
        std::vector<bool> isChild(asset.nodes.size(), false);
        for (const fg::Node &node : asset.nodes) {
            for (const size_t child : node.children) {
                if (child < isChild.size()) {
                    isChild[child] = true;
                }
            }
        }
        for (size_t n = 0; n < asset.nodes.size(); ++n) {
            if (!isChild[n]) {
                roots.push_back(n);
            }
        }
    }
    struct Pending {
        size_t node;
        glm::mat4 parent;
    };
    std::vector<Pending> stack;
    std::vector<bool> visited(asset.nodes.size(), false);
    for (auto it = roots.rbegin(); it != roots.rend(); ++it) {
        stack.push_back({*it, glm::mat4(1.0f)});
    }
    while (!stack.empty()) {
        const Pending item = stack.back();
        stack.pop_back();
        if (item.node >= asset.nodes.size()) {
            return fail(error, std::format("a scene refers to node {} of {}", item.node, asset.nodes.size()));
        }
        if (visited[item.node]) {
            return fail(error, std::format("node {} is reached twice (a cycle or a shared child)", item.node));
        }
        visited[item.node] = true;
        const fg::Node &node = asset.nodes[item.node];
        const glm::mat4 world = item.parent * localTransform(node);
        if (node.meshIndex.has_value()) {
            if (*node.meshIndex >= model.meshes.size()) {
                return fail(error, std::format("node {} refers to mesh {} of {}", item.node, *node.meshIndex, model.meshes.size()));
            }
            if (model.meshes[*node.meshIndex].submeshCount > 0) {
                ModelInstance instance{};
                // glTF: the node transform of a skinned mesh is ignored, the joints place it
                const glm::mat4 placed = node.skinIndex.has_value() && *node.skinIndex == 0 && model.skinned() ? glm::mat4(1.0f) : world;
                std::memcpy(instance.world, &placed[0][0], sizeof(instance.world));
                instance.meshIndex = static_cast<uint32_t>(*node.meshIndex);
                model.instances.push_back(instance);
            }
        }
        for (auto child = node.children.rbegin(); child != node.children.rend(); ++child) {
            stack.push_back({*child, world});
        }
    }
    if (model.instances.empty()) {
        return fail(error, "no node of the scene uses a mesh");
    }

    if (model.skinned() && !buildClips(asset, sourcePath, nodeToJoint, &model, error)) {
        return false;
    }
    if (!asset.animations.empty() && !model.skinned()) {
        STOK_LOG_WARN(Cooker, "{}: {} animations but no skin; they are ignored", sourcePath, asset.animations.size());
    }

    if (!model.skinned() && settings.lightmapTexelsPerMeter > 0.0f && !generateLightmapUvs(model, settings, localStats, error)) {
        return false;
    }

    if (materials != nullptr && !convertMaterials(vfs, sourcePath, asset, modelGuid, materials, error)) {
        return false;
    }

    localStats.meshes = static_cast<int64_t>(model.meshes.size());
    localStats.submeshes = static_cast<int64_t>(model.submeshes.size());
    localStats.instances = static_cast<int64_t>(model.instances.size());
    localStats.vertices = static_cast<int64_t>(model.vertices.size());
    localStats.importMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
    STOK_LOG_INFO(Cooker, "imported {}: {} meshes, {} submeshes, {} instances, {} vertices, {} triangles, {} joints, {} clips ({:.1f} ms)",
                  sourcePath, localStats.meshes, localStats.submeshes, localStats.instances, localStats.vertices, model.triangleCount(0),
                  model.joints.size(), model.clips.size(), localStats.importMs);
    if (stats != nullptr) {
        *stats = localStats;
    }
    *out = std::move(model);
    return true;
}

} // namespace stok
