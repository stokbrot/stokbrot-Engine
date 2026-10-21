#include "stok/asset/model_asset.hpp"

#include "stok/core/assert.hpp"
#include "stok/core/profile.hpp"

#include <bit>
#include <cstring>
#include <format>
#include <limits>

namespace stok {

static_assert(std::endian::native == std::endian::little, "the cooked model payload is written as raw little-endian memory");

namespace {

constexpr size_t HEADER_SIZE = 64;
constexpr size_t SECTION_ALIGNMENT = 16;

// The byte layout of one payload: where each section starts, for counts that fit.
struct Layout {
    size_t vertices = 0, indices = 0, meshes = 0, submeshes = 0, lods = 0, instances = 0, total = 0;
};

// nullopt when a size computation would overflow (a corrupt header can ask for absurd counts).
std::optional<Layout> computeLayout(uint64_t vertexCount, uint64_t indexCount, uint64_t meshCount, uint64_t submeshCount,
                                    uint64_t lodCount, uint64_t instanceCount) {
    constexpr uint64_t LIMIT = std::numeric_limits<uint32_t>::max();
    if (vertexCount > LIMIT || indexCount > LIMIT || meshCount > LIMIT || submeshCount > LIMIT || instanceCount > LIMIT
        || lodCount > MODEL_MAX_LODS) {
        return std::nullopt;
    }
    // every count is below 2^32 and every element is at most 80 bytes, so these products fit in 64 bits
    uint64_t offset = HEADER_SIZE;
    Layout layout;
    const auto place = [&offset](size_t &slot, uint64_t bytes) {
        slot = static_cast<size_t>(offset);
        offset = (offset + bytes + SECTION_ALIGNMENT - 1) & ~uint64_t(SECTION_ALIGNMENT - 1);
    };
    place(layout.vertices, vertexCount * sizeof(ModelVertex));
    place(layout.indices, indexCount * sizeof(uint32_t));
    place(layout.meshes, meshCount * sizeof(ModelMesh));
    place(layout.submeshes, submeshCount * sizeof(ModelSubmesh));
    place(layout.lods, submeshCount * lodCount * sizeof(ModelLod));
    place(layout.instances, instanceCount * sizeof(ModelInstance));
    layout.total = static_cast<size_t>(offset);
    return layout;
}

void put32(uint8_t *out, uint32_t value) {
    std::memcpy(out, &value, sizeof(value));
}

uint32_t get32(const uint8_t *in) {
    uint32_t value = 0;
    std::memcpy(&value, in, sizeof(value));
    return value;
}

template <typename T>
void putArray(std::vector<uint8_t> &out, size_t offset, const std::vector<T> &items) {
    if (!items.empty()) {
        std::memcpy(out.data() + offset, items.data(), items.size() * sizeof(T));
    }
}

template <typename T>
void getArray(std::vector<T> &items, std::span<const uint8_t> payload, size_t offset, uint32_t count) {
    items.resize(count);
    if (count != 0) {
        std::memcpy(items.data(), payload.data() + offset, size_t(count) * sizeof(T));
    }
}

std::optional<ModelData> reject(std::string *error, std::string message) {
    if (error != nullptr) {
        *error = std::move(message);
    }
    return std::nullopt;
}

} // namespace

int64_t ModelData::triangleCount(uint32_t level) const {
    int64_t triangles = 0;
    for (size_t i = 0; i < submeshes.size(); ++i) {
        triangles += lod(i, level).indexCount / 3;
    }
    return triangles;
}

std::vector<uint8_t> writeModelPayload(const ModelData &model) {
    STOK_PROFILE_ZONE("write model payload");
    const auto layout = computeLayout(model.vertices.size(), model.indices.size(), model.meshes.size(), model.submeshes.size(),
                                      model.lodCount, model.instances.size());
    STOK_ASSERT(layout.has_value() && model.lods.size() == model.submeshes.size() * model.lodCount,
                "model has {} lods for {} submeshes x {} levels", model.lods.size(), model.submeshes.size(), model.lodCount);
    std::vector<uint8_t> out(layout->total, 0); // padding stays zero, so the output is deterministic
    put32(out.data() + 0, static_cast<uint32_t>(model.vertices.size()));
    put32(out.data() + 4, static_cast<uint32_t>(model.indices.size()));
    put32(out.data() + 8, static_cast<uint32_t>(model.meshes.size()));
    put32(out.data() + 12, static_cast<uint32_t>(model.submeshes.size()));
    put32(out.data() + 16, model.lodCount);
    put32(out.data() + 20, static_cast<uint32_t>(model.instances.size()));
    putArray(out, layout->vertices, model.vertices);
    putArray(out, layout->indices, model.indices);
    putArray(out, layout->meshes, model.meshes);
    putArray(out, layout->submeshes, model.submeshes);
    putArray(out, layout->lods, model.lods);
    putArray(out, layout->instances, model.instances);
    return out;
}

std::optional<ModelData> readModelPayload(std::span<const uint8_t> payload, std::string *error) {
    STOK_PROFILE_ZONE("read model payload");
    if (payload.size() < HEADER_SIZE) {
        return reject(error, std::format("model payload is {} bytes, shorter than its {}-byte header", payload.size(), HEADER_SIZE));
    }
    const uint8_t *in = payload.data();
    const uint32_t vertexCount = get32(in + 0), indexCount = get32(in + 4), meshCount = get32(in + 8);
    const uint32_t submeshCount = get32(in + 12), lodCount = get32(in + 16), instanceCount = get32(in + 20);
    for (size_t i = 24; i < HEADER_SIZE; ++i) {
        if (in[i] != 0) {
            return reject(error, "model payload header has non-zero reserved bytes");
        }
    }
    if (lodCount < 1 || lodCount > MODEL_MAX_LODS) {
        return reject(error, std::format("model payload has {} lod levels (1 to {} are valid)", lodCount, MODEL_MAX_LODS));
    }
    const auto layout = computeLayout(vertexCount, indexCount, meshCount, submeshCount, lodCount, instanceCount);
    if (!layout) {
        return reject(error, "model payload header has impossible counts");
    }
    if (payload.size() != layout->total) {
        return reject(error, std::format("model payload is {} bytes but its header describes {}", payload.size(), layout->total));
    }

    ModelData model;
    model.lodCount = lodCount;
    getArray(model.vertices, payload, layout->vertices, vertexCount);
    getArray(model.indices, payload, layout->indices, indexCount);
    getArray(model.meshes, payload, layout->meshes, meshCount);
    getArray(model.submeshes, payload, layout->submeshes, submeshCount);
    model.lods.resize(size_t(submeshCount) * lodCount);
    if (!model.lods.empty()) {
        std::memcpy(model.lods.data(), in + layout->lods, model.lods.size() * sizeof(ModelLod));
    }
    getArray(model.instances, payload, layout->instances, instanceCount);

    for (size_t s = 0; s < model.submeshes.size(); ++s) {
        const ModelSubmesh &sub = model.submeshes[s];
        if (uint64_t(sub.vertexOffset) + sub.vertexCount > vertexCount) {
            return reject(error, std::format("submesh {} reaches past the vertex array", s));
        }
        for (uint32_t level = 0; level < lodCount; ++level) {
            const ModelLod &lod = model.lod(s, level);
            if (lod.indexCount % 3 != 0 || uint64_t(lod.firstIndex) + lod.indexCount > indexCount) {
                return reject(error, std::format("submesh {} lod {} has an invalid index range", s, level));
            }
            for (uint32_t i = 0; i < lod.indexCount; ++i) {
                if (model.indices[size_t(lod.firstIndex) + i] >= sub.vertexCount) {
                    return reject(error, std::format("submesh {} lod {} has an index outside its {} vertices", s, level, sub.vertexCount));
                }
            }
        }
    }
    for (size_t m = 0; m < model.meshes.size(); ++m) {
        const ModelMesh &mesh = model.meshes[m];
        if (uint64_t(mesh.firstSubmesh) + mesh.submeshCount > submeshCount) {
            return reject(error, std::format("mesh {} reaches past the submesh array", m));
        }
    }
    for (size_t i = 0; i < model.instances.size(); ++i) {
        if (model.instances[i].meshIndex >= meshCount) {
            return reject(error, std::format("instance {} refers to mesh {} of {}", i, model.instances[i].meshIndex, meshCount));
        }
    }
    return model;
}

} // namespace stok
