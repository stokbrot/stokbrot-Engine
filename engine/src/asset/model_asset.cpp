#include "stok/asset/model_asset.hpp"

#include "stok/core/assert.hpp"
#include "stok/core/profile.hpp"

#include <bit>
#include <cstring>
#include <format>
#include <limits>
#include <string>

namespace stok {

static_assert(std::endian::native == std::endian::little, "the cooked model payload is written as raw little-endian memory");

namespace {

constexpr size_t HEADER_SIZE = 64;
constexpr size_t SECTION_ALIGNMENT = 16;

// The byte layout of one payload: where each section starts, for counts that fit.
struct Layout {
    size_t vertices = 0, indices = 0, meshes = 0, submeshes = 0, lods = 0, instances = 0, skin = 0, lightmap = 0, anim = 0, total = 0;
};

// nullopt when a size computation would overflow (a corrupt header can ask for absurd counts).
std::optional<Layout> computeLayout(uint64_t vertexCount, uint64_t indexCount, uint64_t meshCount, uint64_t submeshCount,
                                    uint64_t lodCount, uint64_t instanceCount, uint64_t skinCount, uint64_t lightmapCount,
                                    uint64_t animSize) {
    constexpr uint64_t LIMIT = std::numeric_limits<uint32_t>::max();
    if (vertexCount > LIMIT || indexCount > LIMIT || meshCount > LIMIT || submeshCount > LIMIT || instanceCount > LIMIT
        || lodCount > MODEL_MAX_LODS || skinCount > LIMIT || lightmapCount > LIMIT || animSize > LIMIT) {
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
    place(layout.skin, skinCount * sizeof(ModelSkinVertex));
    place(layout.lightmap, lightmapCount * sizeof(ModelLightmapUv));
    place(layout.anim, animSize);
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

// The animation section: a flat byte stream of little-endian values.
struct ByteWriter {
    std::vector<uint8_t> bytes;
    void u32(uint32_t v) { raw(&v, sizeof(v)); }
    void i32(int32_t v) { raw(&v, sizeof(v)); }
    void f32(float v) { raw(&v, sizeof(v)); }
    void floats(const std::vector<float> &v) {
        if (!v.empty()) {
            raw(v.data(), v.size() * sizeof(float));
        }
    }
    void str(const std::string &v) {
        u32(static_cast<uint32_t>(v.size()));
        raw(v.data(), v.size());
    }
    void raw(const void *data, size_t size) {
        const auto *p = static_cast<const uint8_t *>(data);
        bytes.insert(bytes.end(), p, p + size);
    }
};

struct ByteReader {
    std::span<const uint8_t> bytes;
    size_t at = 0;
    bool ok = true;
    bool take(void *out, size_t size) {
        if (!ok || size > bytes.size() - at) {
            ok = false;
            return false;
        }
        if (size != 0) {
            std::memcpy(out, bytes.data() + at, size);
        }
        at += size;
        return true;
    }
    uint32_t u32() {
        uint32_t v = 0;
        take(&v, sizeof(v));
        return v;
    }
    int32_t i32() {
        int32_t v = 0;
        take(&v, sizeof(v));
        return v;
    }
    float f32() {
        float v = 0;
        take(&v, sizeof(v));
        return v;
    }
    bool floats(std::vector<float> &out, uint64_t count) {
        if (!ok || count > (bytes.size() - at) / sizeof(float)) {
            ok = false;
            return false;
        }
        out.resize(static_cast<size_t>(count));
        return take(out.data(), out.size() * sizeof(float));
    }
    std::string str() {
        const uint32_t n = u32();
        if (!ok || n > bytes.size() - at) {
            ok = false;
            return {};
        }
        std::string out(reinterpret_cast<const char *>(bytes.data() + at), n);
        at += n;
        return out;
    }
};

std::vector<uint8_t> writeAnimation(const ModelData &model) {
    if (model.joints.empty()) {
        return {};
    }
    ByteWriter w;
    w.u32(static_cast<uint32_t>(model.joints.size()));
    for (const ModelJoint &j : model.joints) {
        w.str(j.name);
        w.i32(j.parent);
        w.raw(j.translation, sizeof(j.translation));
        w.raw(j.rotation, sizeof(j.rotation));
        w.raw(j.scale, sizeof(j.scale));
    }
    w.u32(static_cast<uint32_t>(model.clips.size()));
    for (const ModelClip &c : model.clips) {
        w.str(c.name);
        w.f32(c.duration);
        w.u32(static_cast<uint32_t>(c.tracks.size()));
        for (const ModelClipTrack &t : c.tracks) {
            w.u32(t.joint);
            w.u32(static_cast<uint32_t>(t.translationTimes.size()));
            w.u32(static_cast<uint32_t>(t.rotationTimes.size()));
            w.u32(static_cast<uint32_t>(t.scaleTimes.size()));
            w.floats(t.translationTimes);
            w.floats(t.translations);
            w.floats(t.rotationTimes);
            w.floats(t.rotations);
            w.floats(t.scaleTimes);
            w.floats(t.scales);
        }
    }
    return std::move(w.bytes);
}

// false (and `error`) for a truncated or inconsistent section.
bool readAnimation(std::span<const uint8_t> bytes, ModelData &model, std::string *error) {
    const auto fail = [error](std::string message) {
        if (error != nullptr) {
            *error = std::move(message);
        }
        return false;
    };
    ByteReader r{bytes};
    const uint32_t jointCount = r.u32();
    if (!r.ok || jointCount == 0 || jointCount > MODEL_MAX_JOINTS) {
        return fail(std::format("model has {} joints (1 to {} are valid)", jointCount, MODEL_MAX_JOINTS));
    }
    model.joints.resize(jointCount);
    for (uint32_t i = 0; i < jointCount && r.ok; ++i) {
        ModelJoint &j = model.joints[i];
        j.name = r.str();
        j.parent = r.i32();
        r.take(j.translation, sizeof(j.translation));
        r.take(j.rotation, sizeof(j.rotation));
        r.take(j.scale, sizeof(j.scale));
        if (r.ok && (j.parent < -1 || j.parent >= static_cast<int32_t>(i))) {
            return fail(std::format("joint {} has parent {}, which is not an earlier joint", i, j.parent));
        }
    }
    const uint32_t clipCount = r.u32();
    if (r.ok && clipCount > (bytes.size() - r.at) / 12) { // a clip takes at least 12 bytes
        r.ok = false;
    }
    if (r.ok) {
        model.clips.resize(clipCount);
    }
    for (uint32_t c = 0; c < clipCount && r.ok; ++c) {
        ModelClip &clip = model.clips[c];
        clip.name = r.str();
        clip.duration = r.f32();
        const uint32_t trackCount = r.u32();
        if (r.ok && trackCount > (bytes.size() - r.at) / 16) { // a track takes at least 16 bytes
            r.ok = false;
            break;
        }
        clip.tracks.resize(trackCount);
        for (ModelClipTrack &t : clip.tracks) {
            t.joint = r.u32();
            const uint32_t nt = r.u32(), nr = r.u32(), ns = r.u32();
            r.floats(t.translationTimes, nt);
            r.floats(t.translations, uint64_t(nt) * 3);
            r.floats(t.rotationTimes, nr);
            r.floats(t.rotations, uint64_t(nr) * 4);
            r.floats(t.scaleTimes, ns);
            r.floats(t.scales, uint64_t(ns) * 3);
            if (r.ok && t.joint >= jointCount) {
                return fail(std::format("clip {} has a track for joint {} of {}", c, t.joint, jointCount));
            }
        }
    }
    if (!r.ok || r.at != bytes.size()) {
        return fail("the animation section is truncated or has trailing bytes");
    }
    return true;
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
    STOK_ASSERT(model.skin.empty() || (model.skin.size() == model.vertices.size() && !model.joints.empty()),
                "model has {} skin entries for {} vertices and {} joints", model.skin.size(), model.vertices.size(), model.joints.size());
    const std::vector<uint8_t> animation = writeAnimation(model);
    const auto layout = computeLayout(model.vertices.size(), model.indices.size(), model.meshes.size(), model.submeshes.size(),
                                      model.lodCount, model.instances.size(), model.skin.size(), model.lightmapUvs.size(), animation.size());
    STOK_ASSERT(model.lightmapUvs.empty() || (model.lightmapUvs.size() == model.vertices.size() && model.skin.empty()),
                "model has {} lightmap UVs for {} vertices (and {} skin entries)", model.lightmapUvs.size(), model.vertices.size(),
                model.skin.size());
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
    put32(out.data() + 24, static_cast<uint32_t>(model.skin.size()));
    put32(out.data() + 28, static_cast<uint32_t>(animation.size()));
    putArray(out, layout->skin, model.skin);
    put32(out.data() + 32, static_cast<uint32_t>(model.lightmapUvs.size()));
    put32(out.data() + 36, model.lightmapWidth);
    put32(out.data() + 40, model.lightmapHeight);
    put32(out.data() + 44, model.lightmapPadding);
    putArray(out, layout->lightmap, model.lightmapUvs);
    if (!animation.empty()) {
        std::memcpy(out.data() + layout->anim, animation.data(), animation.size());
    }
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
    const uint32_t skinCount = get32(in + 24), animSize = get32(in + 28);
    const uint32_t lightmapCount = get32(in + 32), lightmapWidth = get32(in + 36), lightmapHeight = get32(in + 40);
    const uint32_t lightmapPadding = get32(in + 44);
    for (size_t i = 48; i < HEADER_SIZE; ++i) {
        if (in[i] != 0) {
            return reject(error, "model payload header has non-zero reserved bytes");
        }
    }
    if (lodCount < 1 || lodCount > MODEL_MAX_LODS) {
        return reject(error, std::format("model payload has {} lod levels (1 to {} are valid)", lodCount, MODEL_MAX_LODS));
    }
    const auto layout = computeLayout(vertexCount, indexCount, meshCount, submeshCount, lodCount, instanceCount, skinCount, lightmapCount, animSize);
    if (!layout) {
        return reject(error, "model payload header has impossible counts");
    }
    if (skinCount != 0 && (skinCount != vertexCount || animSize == 0)) {
        return reject(error, std::format("model payload has {} skin entries for {} vertices", skinCount, vertexCount));
    }
    if (lightmapCount != 0 && (lightmapCount != vertexCount || skinCount != 0 || lightmapWidth == 0 || lightmapHeight == 0)) {
        return reject(error, std::format("model payload has {} lightmap UVs for {} vertices ({} skin entries, atlas {}x{})", lightmapCount,
                                         vertexCount, skinCount, lightmapWidth, lightmapHeight));
    }
    if (lightmapCount == 0 && (lightmapWidth != 0 || lightmapHeight != 0 || lightmapPadding != 0)) {
        return reject(error, "model payload has a lightmap atlas size but no lightmap UVs");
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
    getArray(model.skin, payload, layout->skin, skinCount);
    getArray(model.lightmapUvs, payload, layout->lightmap, lightmapCount);
    model.lightmapWidth = lightmapWidth;
    model.lightmapHeight = lightmapHeight;
    model.lightmapPadding = lightmapPadding;
    if (animSize != 0) {
        std::string message;
        if (!readAnimation(payload.subspan(layout->anim, animSize), model, &message)) {
            return reject(error, std::move(message));
        }
    }
    for (size_t v = 0; v < model.skin.size(); ++v) {
        for (int k = 0; k < 4; ++k) {
            if (model.skin[v].joints[k] >= model.joints.size() || !(model.skin[v].weights[k] >= 0.0f)) {
                return reject(error, std::format("skin vertex {} refers to joint {} of {} or has a negative weight", v,
                                                 model.skin[v].joints[k], model.joints.size()));
            }
        }
    }

    for (size_t v = 0; v < model.lightmapUvs.size(); ++v) {
        for (const float c : model.lightmapUvs[v].uv) {
            if (!(c >= 0.0f && c <= 1.0f)) {
                return reject(error, std::format("lightmap UV of vertex {} is {} (0 to 1 is valid)", v, c));
            }
        }
    }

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
