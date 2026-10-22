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
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <span>

namespace stok {

namespace fg = fastgltf;

namespace {

constexpr float OVERDRAW_THRESHOLD = 1.05f; // meshopt_optimizeOverdraw: how much vertex-cache efficiency it may give up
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

bool readPrimitive(const fg::Asset &asset, const fg::Primitive &source, size_t meshIndex, size_t primitiveIndex, Primitive *out,
                   std::string *error) {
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
    std::vector<unsigned int> remap(p.vertices.size());
    const size_t unique = meshopt_generateVertexRemap(remap.data(), p.indices.data(), p.indices.size(), p.vertices.data(),
                                                      p.vertices.size(), sizeof(ModelVertex));
    std::vector<unsigned int> welded(p.indices.size());
    meshopt_remapIndexBuffer(welded.data(), p.indices.data(), p.indices.size(), remap.data());
    std::vector<ModelVertex> vertices(unique);
    meshopt_remapVertexBuffer(vertices.data(), p.vertices.data(), p.vertices.size(), sizeof(ModelVertex), remap.data());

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
    fg::Parser parser;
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
            if (!readPrimitive(asset, primitives[pi], m, pi, &primitive, error)) {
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
                std::memcpy(instance.world, &world[0][0], sizeof(instance.world));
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

    if (materials != nullptr && !convertMaterials(vfs, sourcePath, asset, modelGuid, materials, error)) {
        return false;
    }

    localStats.meshes = static_cast<int64_t>(model.meshes.size());
    localStats.submeshes = static_cast<int64_t>(model.submeshes.size());
    localStats.instances = static_cast<int64_t>(model.instances.size());
    localStats.vertices = static_cast<int64_t>(model.vertices.size());
    localStats.importMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
    STOK_LOG_INFO(Cooker, "imported {}: {} meshes, {} submeshes, {} instances, {} vertices, {} triangles ({:.1f} ms)", sourcePath,
                  localStats.meshes, localStats.submeshes, localStats.instances, localStats.vertices, model.triangleCount(0),
                  localStats.importMs);
    if (stats != nullptr) {
        *stats = localStats;
    }
    *out = std::move(model);
    return true;
}

} // namespace stok
