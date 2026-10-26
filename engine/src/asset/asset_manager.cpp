#include "stok/asset/asset_manager.hpp"

#include "asset/asset_log.hpp"
#include "stok/asset/material_loader.hpp"
#include "stok/asset/model_loader.hpp"
#include "stok/asset/texture_loader.hpp"
#include "stok/core/cvar.hpp"
#include "stok/core/frame_stats.hpp"
#include "stok/core/jobs.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/vfs.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <tuple>

namespace stok {

struct AssetCore;

namespace {

const std::string EMPTY_STRING;
const std::vector<MeshDraw> NO_DRAWS;
const MaterialData DEFAULT_MATERIAL;

using Key = std::tuple<uint8_t, uint64_t, uint64_t>;

Key keyOf(AssetType type, Guid guid) {
    return {static_cast<uint8_t>(type), guid.high, guid.low};
}

// An 8x8 magenta and black checker, 64x64 pixels.
TextureData checkerTexture() {
    TextureData data;
    data.width = data.height = 64;
    data.format = GpuFormat::Rgba8Srgb;
    data.pixels.resize(64 * 64 * 4);
    for (uint32_t y = 0; y < 64; ++y) {
        for (uint32_t x = 0; x < 64; ++x) {
            const bool on = ((x / 8) + (y / 8)) % 2 == 0;
            uint8_t *p = &data.pixels[(y * 64 + x) * 4];
            p[0] = on ? 255 : 20;
            p[1] = on ? 0 : 20;
            p[2] = on ? 255 : 20;
            p[3] = 255;
        }
    }
    return data;
}

// A unit cube (side 1, centred) with one uv square per face; counter-clockwise seen from outside.
MeshData cubeMesh() {
    struct Face {
        float normal[3], u[3], v[3]; // the face's plane is spanned by u and v, u x v = normal
    };
    static const Face FACES[6] = {
        {{1, 0, 0}, {0, 0, -1}, {0, 1, 0}}, {{-1, 0, 0}, {0, 0, 1}, {0, 1, 0}}, {{0, 1, 0}, {1, 0, 0}, {0, 0, -1}},
        {{0, -1, 0}, {1, 0, 0}, {0, 0, 1}}, {{0, 0, 1}, {1, 0, 0}, {0, 1, 0}},  {{0, 0, -1}, {-1, 0, 0}, {0, 1, 0}},
    };
    MeshData mesh;
    for (const Face &face : FACES) {
        const uint32_t base = static_cast<uint32_t>(mesh.vertices.size());
        for (int corner = 0; corner < 4; ++corner) {
            const float a = (corner == 1 || corner == 2) ? 0.5f : -0.5f; // along u
            const float b = (corner >= 2) ? 0.5f : -0.5f;                // along v
            MeshVertex vertex{};
            for (int i = 0; i < 3; ++i) {
                vertex.position[i] = face.normal[i] * 0.5f + face.u[i] * a + face.v[i] * b;
                vertex.normal[i] = face.normal[i];
                vertex.tangent[i] = face.u[i];
            }
            vertex.tangent[3] = 1.0f;
            vertex.uv[0] = a + 0.5f;
            vertex.uv[1] = 0.5f - b;
            mesh.vertices.push_back(vertex);
        }
        for (const uint32_t i : {0u, 1u, 2u, 0u, 2u, 3u}) {
            mesh.indices.push_back(base + i);
        }
    }
    return mesh;
}

} // namespace

const char *assetStateName(AssetState state) {
    switch (state) {
    case AssetState::Queued: return "queued";
    case AssetState::Loading: return "loading";
    case AssetState::Ready: return "ready";
    case AssetState::Failed: return "failed";
    }
    return "failed";
}

// ---------------------------------------------------------------------------------------------------------------------------------
// Entries and the core

struct AssetCore {
    Renderer *renderer = nullptr; // null after shutdown
    Vfs *vfs = nullptr;
    std::map<Key, std::shared_ptr<AssetEntry>> entries; // only assets with at least one handle
    uint64_t generation = 1;                             // bumped whenever an asset changes state
    TextureHandle checker;
    MaterialHandle checkerMaterial; // base colour: the checker
    MeshHandle cube;
    std::vector<MeshDraw> fallbackDraws;
    AssetManagerStats stats;
    bool lightmapUvs = false; // Task 11.9c: upload the models' lightmap UVs (AssetManager::setLightmapUvs)

    // Async loading (Task 3.6b); group == null: everything is finished inside acquire().
    std::unique_ptr<JobGroup> group;
    int64_t uploadBudget = 16ll << 20;
    uint64_t nextSeq = 1;
    std::mutex doneMutex;
    std::vector<std::shared_ptr<AssetEntry>> done;            // read by a job, not yet taken by update() (guarded by doneMutex)
    std::map<uint64_t, std::shared_ptr<AssetEntry>> awaiting; // taken, waiting for their upload, in request order (main thread)

    std::shared_ptr<AssetEntry> acquire(AssetType type, Guid guid);
    void decode(AssetEntry &entry);   // reads and validates the cooked file; any thread; touches only the entry's decoded* members
    void finalize(AssetEntry &entry); // the GPU upload and the dependencies; main thread
    void update(bool ignoreBudget);
    bool busy() const;
    void submit(const std::shared_ptr<AssetEntry> &entry); // starts reading (a job, or inline without a JobSystem)
    void complete(AssetEntry &entry);                      // finalize or finalizeReload, then a pending reload request
    void finalizeReload(AssetEntry &entry);
    void requestReload(const std::shared_ptr<AssetEntry> &entry);
    void reloadTree(const std::shared_ptr<AssetEntry> &entry, std::set<AssetEntry *> &visited);
    void fail(AssetEntry &entry, std::string message);
    void unload(AssetEntry &entry);
    void destroyPayload(AssetEntry &entry);
    // Task 5.1: the renderer material of a Material asset follows its textures: the ones that are Ready are in it, the others read as none.
    void refreshMaterialTextures(AssetEntry &entry);
    MaterialDesc describeMaterial(const AssetEntry &entry) const;
    void syncMaterial(AssetEntry &entry); // updates the renderer material if a texture changed state since the last sync
    void syncMaterials();
    void shutdown();
    AssetTypeStats &typeStats(AssetType type);
};

struct AssetEntry {
    AssetType type = AssetType::Texture;
    Guid guid;
    AssetState state = AssetState::Queued;
    std::string error;
    int64_t refs = 0;
    int64_t gpuBytes = 0;
    AssetCore *core = nullptr; // null after shutdown
    uint64_t seq = 0;
    bool reloading = false;    // a Ready asset being read again (hot reload); the old content stays in use until the new one is uploaded
    bool reloadAgain = false;  // a reload was asked for while the asset was loading or reloading

    // written by the job that reads the file, read by the main thread after the job finished
    std::optional<TextureData> decodedTexture;
    std::optional<ModelData> decodedModel;
    MaterialData decodedMaterial;
    std::string decodeError;

    TextureHandle texture;           // Texture
    MaterialData material;           // Material
    TextureRef textures[MATERIAL_TEXTURE_COUNT]; //   its textures (kept loaded)
    MaterialHandle gpuMaterial;      //   the renderer material (null until Ready)
    MaterialDesc gpuDesc;            //   what gpuMaterial holds
    uint64_t materialGeneration = 0; //   core->generation at the last sync
    UploadedModel model;             // Model: the mesh and the draws with debug colours
    std::map<uint32_t, MaterialRef> materials; //   the material of every slot the draws use
    std::vector<MeshDraw> draws;     //   model.draws with the materials applied as far as they are Ready
    uint64_t drawsGeneration = 0;
};

AssetTypeStats &AssetCore::typeStats(AssetType type) {
    return type == AssetType::Texture ? stats.textures : type == AssetType::Material ? stats.materials : stats.models;
}

std::shared_ptr<AssetEntry> AssetCore::acquire(AssetType type, Guid guid) {
    const Key key = keyOf(type, guid);
    if (const auto found = entries.find(key); found != entries.end()) {
        ++stats.cacheHits;
        return found->second;
    }
    auto entry = std::make_shared<AssetEntry>();
    entry->type = type;
    entry->guid = guid;
    entry->core = this;
    entry->seq = nextSeq++;
    entries.emplace(key, entry);
    ++generation;
    // Without a JobSystem the load is finished before returning. The caller holds a handle (refs >= 1) by then, so a dependency cannot unload it.
    entry->refs = 1;
    submit(entry);
    entry->refs = 0;
    return entry;
}

void AssetCore::submit(const std::shared_ptr<AssetEntry> &entry) {
    if (group) {
        group->run([this, entry] {
            decode(*entry);
            std::lock_guard lock(doneMutex);
            done.push_back(entry);
        });
        return;
    }
    decode(*entry);
    complete(*entry);
}

void AssetCore::complete(AssetEntry &entry) {
    if (entry.reloading) {
        finalizeReload(entry);
    } else {
        finalize(entry);
    }
    if (entry.reloadAgain && entry.core != nullptr) {
        entry.reloadAgain = false;
        if (const auto found = entries.find(keyOf(entry.type, entry.guid)); found != entries.end()) {
            requestReload(found->second);
        }
    }
}

void AssetCore::requestReload(const std::shared_ptr<AssetEntry> &entry) {
    if (entry->core == nullptr) {
        return;
    }
    if (entry->reloading || entry->state == AssetState::Queued || entry->state == AssetState::Loading) {
        entry->reloadAgain = true; // read again once the current read is in
        return;
    }
    if (entry->state == AssetState::Ready) {
        entry->reloading = true;
    } else {
        entry->state = AssetState::Queued; // Failed: a fresh load
        entry->error.clear();
    }
    entry->seq = nextSeq++;
    ++generation;
    submit(entry);
}

void AssetCore::reloadTree(const std::shared_ptr<AssetEntry> &entry, std::set<AssetEntry *> &visited) {
    if (!visited.insert(entry.get()).second) {
        return;
    }
    requestReload(entry);
    for (auto &[slot, material] : entry->materials) {
        reloadTree(material.entry_, visited);
    }
    for (TextureRef &texture : entry->textures) {
        if (texture.valid()) {
            reloadTree(texture.entry_, visited);
        }
    }
}

void AssetCore::finalizeReload(AssetEntry &entry) {
    STOK_PROFILE_ZONE("asset reload");
    const auto started = std::chrono::steady_clock::now();
    std::string error = std::move(entry.decodeError);
    bool replaced = false;
    bool texturesChanged = false;
    switch (entry.type) {
    case AssetType::Texture:
        if (entry.decodedTexture) {
            const TextureHandle fresh = renderer->createTexture(*entry.decodedTexture, "asset.texture." + entry.guid.toString(), &error);
            if (!fresh.isNull()) {
                renderer->destroyTexture(entry.texture);
                entry.texture = fresh;
                entry.gpuBytes = static_cast<int64_t>(entry.decodedTexture->pixels.size());
                replaced = true;
                texturesChanged = true;
            }
        }
        break;
    case AssetType::Material:
        if (error.empty()) {
            entry.material = entry.decodedMaterial;
            refreshMaterialTextures(entry);
            entry.materialGeneration = 0; // synced below, once the generation has moved on
            replaced = true;
        }
        break;
    case AssetType::Model:
        if (entry.decodedModel) {
            UploadedModel fresh;
            if (uploadModel(*renderer, *entry.decodedModel, "asset.model." + entry.guid.toString(), &fresh, &error, lightmapUvs)) {
                destroyModel(*renderer, entry.model); // the mesh and the debug materials of the old version
                entry.model = std::move(fresh);
                entry.gpuBytes = static_cast<int64_t>(entry.decodedModel->vertices.size() * sizeof(ModelVertex) +
                                                      entry.decodedModel->indices.size() * sizeof(uint32_t));
                for (const uint32_t slot : entry.model.drawMaterialSlots) {
                    if (slot != MODEL_NO_MATERIAL && !entry.materials.contains(slot)) {
                        entry.materials.emplace(slot, MaterialRef(acquire(AssetType::Material, modelMaterialGuid(entry.guid, slot))));
                    }
                }
                replaced = true;
            }
        }
        break;
    }
    entry.decodedTexture.reset();
    entry.decodedModel.reset();
    entry.decodedMaterial = {};
    entry.reloading = false;
    ++generation;
    if (entry.type == AssetType::Material && replaced) {
        syncMaterial(entry);
    }
    if (texturesChanged) {
        syncMaterials(); // the old texture's slot must not stay in a material another frame could draw with
    }
    const char *kind = entry.type == AssetType::Texture ? "texture" : entry.type == AssetType::Material ? "material" : "model";
    if (replaced) {
        ++stats.reloadedTotal;
        STOK_LOG_INFO(Asset, "reloaded {} {} ({:.1f} ms)", kind, entry.guid.toString(),
                      std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count());
    } else {
        ++stats.reloadFailedTotal;
        STOK_LOG_ERROR(Asset, "reloading {} {} failed, keeping the old version: {}", kind, entry.guid.toString(),
                       error.empty() ? "unknown error" : error);
    }
}

void AssetCore::fail(AssetEntry &entry, std::string message) {
    entry.state = AssetState::Failed;
    entry.error = std::move(message);
    ++typeStats(entry.type).failedTotal;
    ++generation;
    STOK_LOG_WARN(Asset, "{} {} failed to load: {}", entry.type == AssetType::Texture ? "texture" : entry.type == AssetType::Material ? "material" : "model",
                  entry.guid.toString(), entry.error);
}

void AssetCore::decode(AssetEntry &entry) {
    STOK_PROFILE_ZONE("asset read");
    switch (entry.type) {
    case AssetType::Texture: {
        TextureData data;
        if (loadCookedTexture(*vfs, entry.guid, &data, &entry.decodeError)) {
            entry.decodedTexture = std::move(data);
        }
        break;
    }
    case AssetType::Material:
        loadCookedMaterial(*vfs, entry.guid, &entry.decodedMaterial, &entry.decodeError);
        break;
    case AssetType::Model:
        entry.decodedModel = loadCookedModel(*vfs, entry.guid, &entry.decodeError);
        break;
    }
}

void AssetCore::finalize(AssetEntry &entry) {
    STOK_PROFILE_ZONE("asset upload");
    entry.state = AssetState::Loading;
    std::string error = std::move(entry.decodeError);
    switch (entry.type) {
    case AssetType::Texture:
        if (entry.decodedTexture) {
            entry.texture = renderer->createTexture(*entry.decodedTexture, "asset.texture." + entry.guid.toString(), &error);
            if (!entry.texture.isNull()) {
                entry.gpuBytes = static_cast<int64_t>(entry.decodedTexture->pixels.size());
                error.clear();
            }
        }
        break;
    case AssetType::Material:
        if (error.empty()) {
            entry.material = entry.decodedMaterial;
            refreshMaterialTextures(entry); // a texture that fails leaves the material without it
            entry.gpuDesc = describeMaterial(entry);
            entry.gpuMaterial = renderer->createMaterial(entry.gpuDesc, "asset.material." + entry.guid.toString(), &error);
            entry.materialGeneration = generation;
        }
        break;
    case AssetType::Model:
        if (entry.decodedModel) {
            if (uploadModel(*renderer, *entry.decodedModel, "asset.model." + entry.guid.toString(), &entry.model, &error, lightmapUvs)) {
                entry.gpuBytes = static_cast<int64_t>(entry.decodedModel->vertices.size() * sizeof(ModelVertex) +
                                                      entry.decodedModel->indices.size() * sizeof(uint32_t));
                for (const uint32_t slot : entry.model.drawMaterialSlots) {
                    if (slot != MODEL_NO_MATERIAL && !entry.materials.contains(slot)) {
                        entry.materials.emplace(slot, MaterialRef(acquire(AssetType::Material, modelMaterialGuid(entry.guid, slot))));
                    }
                }
            }
        }
        break;
    }
    entry.decodedTexture.reset();
    entry.decodedModel.reset();
    entry.decodedMaterial = {};
    if (!error.empty()) {
        fail(entry, error);
        return;
    }
    entry.state = AssetState::Ready;
    ++typeStats(entry.type).loadedTotal;
    ++generation;
}

bool AssetCore::busy() const {
    for (const auto &[key, entry] : entries) {
        if (entry->state == AssetState::Queued || entry->state == AssetState::Loading || entry->reloading) {
            return true;
        }
    }
    return false;
}

void AssetCore::update(bool ignoreBudget) {
    STOK_PROFILE_ZONE("asset update");
    ++stats.updates;
    stats.lastUpdateUploadedBytes = 0;
    stats.lastUpdateDeferred = 0;
    {
        std::lock_guard lock(doneMutex);
        for (std::shared_ptr<AssetEntry> &entry : done) {
            awaiting.emplace(entry->seq, std::move(entry));
        }
        done.clear();
    }
    for (auto &[seq, entry] : awaiting) {
        if (entry->state == AssetState::Queued && !entry->reloading) {
            entry->state = AssetState::Loading; // read; waiting for its upload
            ++generation;
        }
    }
    int64_t spent = 0;
    for (auto it = awaiting.begin(); it != awaiting.end();) {
        AssetEntry &entry = *it->second;
        if (entry.core == nullptr) { // unloaded (or the manager shut down) while the job ran
            it = awaiting.erase(it);
            continue;
        }
        const int64_t cost = entry.decodedTexture ? static_cast<int64_t>(entry.decodedTexture->pixels.size())
                             : entry.decodedModel ? static_cast<int64_t>(entry.decodedModel->vertices.size() * sizeof(ModelVertex) +
                                                                          entry.decodedModel->indices.size() * sizeof(uint32_t))
                                                  : 0;
        if (!ignoreBudget && spent > 0 && spent + cost > uploadBudget) {
            ++stats.lastUpdateDeferred;
            ++it; // keeps its place for the next update; a cheaper one behind it may still fit this time
            continue;
        }
        spent += cost;
        const std::shared_ptr<AssetEntry> keep = it->second;
        it = awaiting.erase(it);
        complete(*keep);
    }
    stats.lastUpdateUploadedBytes = spent;
    syncMaterials();
}

void AssetCore::refreshMaterialTextures(AssetEntry &entry) {
    for (size_t i = 0; i < MATERIAL_TEXTURE_COUNT; ++i) {
        const Guid textureGuid = entry.material.textures[i];
        if (textureGuid.isNull()) {
            entry.textures[i].reset();
        } else if (!entry.textures[i].valid() || !(entry.textures[i].guid() == textureGuid)) {
            entry.textures[i] = TextureRef(acquire(AssetType::Texture, textureGuid));
        }
    }
}

MaterialDesc AssetCore::describeMaterial(const AssetEntry &entry) const {
    TextureHandle handles[MATERIAL_TEXTURE_COUNT];
    for (size_t i = 0; i < MATERIAL_TEXTURE_COUNT; ++i) {
        if (entry.textures[i].valid() && entry.textures[i].ready()) {
            handles[i] = entry.textures[i].entry_->texture;
        }
    }
    return makeMaterialDesc(entry.material, handles);
}

void AssetCore::syncMaterial(AssetEntry &entry) {
    if (renderer == nullptr || entry.type != AssetType::Material || entry.state != AssetState::Ready || entry.materialGeneration == generation) {
        return;
    }
    entry.materialGeneration = generation;
    const MaterialDesc desc = describeMaterial(entry);
    std::string error;
    if (entry.gpuMaterial.isNull()) {
        entry.gpuMaterial = renderer->createMaterial(desc, "asset.material." + entry.guid.toString(), &error);
    } else if (!(desc == entry.gpuDesc) && !renderer->updateMaterial(entry.gpuMaterial, desc, &error)) {
        STOK_LOG_WARN(Asset, "material {} keeps its old version: {}", entry.guid.toString(), error);
        return;
    }
    entry.gpuDesc = desc;
}

void AssetCore::syncMaterials() {
    for (auto &[key, entry] : entries) {
        syncMaterial(*entry);
    }
}

void AssetCore::destroyPayload(AssetEntry &entry) {
    if (renderer != nullptr) {
        renderer->destroyMaterial(entry.gpuMaterial); // before the textures it uses
        renderer->destroyTexture(entry.texture);
        destroyModel(*renderer, entry.model);
    }
    entry.gpuMaterial = {};
    entry.texture = {};
    entry.model = {};
    entry.gpuBytes = 0;
    entry.draws.clear();
    for (TextureRef &texture : entry.textures) {
        texture.reset();
    }
    entry.materials.clear(); // releases the dependencies, which may unload them
}

void AssetCore::unload(AssetEntry &entry) {
    STOK_PROFILE_ZONE("asset unload");
    entries.erase(keyOf(entry.type, entry.guid)); // the handle being destroyed keeps `entry` alive
    ++typeStats(entry.type).unloadedTotal;
    ++generation;
    destroyPayload(entry);
    entry.state = AssetState::Failed;
    entry.error = "unloaded";
    entry.core = nullptr;
}

void AssetCore::shutdown() {
    std::map<Key, std::shared_ptr<AssetEntry>> all = std::move(entries);
    entries.clear();
    for (auto &[key, entry] : all) {
        entry->core = nullptr; // a handle that outlives the manager releases nothing
    }
    for (auto &[key, entry] : all) {
        destroyPayload(*entry);
        entry->state = AssetState::Failed;
        entry->error = "asset manager shut down";
    }
    if (renderer != nullptr) {
        renderer->destroyMaterial(checkerMaterial);
        renderer->destroyTexture(checker);
        renderer->destroyMesh(cube);
    }
    checkerMaterial = {};
    checker = {};
    cube = {};
    fallbackDraws.clear();
    renderer = nullptr;
}

// ---------------------------------------------------------------------------------------------------------------------------------
// Handles

AssetRef::AssetRef(std::shared_ptr<AssetEntry> entry) : entry_(std::move(entry)) {
    if (entry_) {
        ++entry_->refs;
    }
}

AssetRef::AssetRef(const AssetRef &other) : entry_(other.entry_) {
    if (entry_) {
        ++entry_->refs;
    }
}

AssetRef::AssetRef(AssetRef &&other) noexcept : entry_(std::move(other.entry_)) {}

AssetRef &AssetRef::operator=(const AssetRef &other) {
    if (this != &other) {
        AssetRef copy(other);
        std::swap(entry_, copy.entry_); // the old entry is released when `copy` goes
    }
    return *this;
}

AssetRef &AssetRef::operator=(AssetRef &&other) noexcept {
    if (this != &other) {
        reset();
        entry_ = std::move(other.entry_);
    }
    return *this;
}

AssetRef::~AssetRef() {
    reset();
}

void AssetRef::reset() {
    if (!entry_) {
        return;
    }
    std::shared_ptr<AssetEntry> entry = std::move(entry_);
    entry_.reset();
    if (--entry->refs == 0 && entry->core != nullptr) {
        entry->core->unload(*entry);
    }
}

Guid AssetRef::guid() const {
    return entry_ ? entry_->guid : Guid{};
}

AssetState AssetRef::state() const {
    return entry_ ? entry_->state : AssetState::Failed;
}

const std::string &AssetRef::error() const {
    return entry_ ? entry_->error : EMPTY_STRING;
}

int64_t AssetRef::useCount() const {
    return entry_ ? entry_->refs : 0;
}

TextureHandle TextureRef::gpu() const {
    if (!entry_ || entry_->core == nullptr) {
        return {};
    }
    return entry_->state == AssetState::Ready ? entry_->texture : entry_->core->checker;
}

const MaterialData &MaterialRef::data() const {
    return entry_ && entry_->state == AssetState::Ready ? entry_->material : DEFAULT_MATERIAL;
}

TextureHandle MaterialRef::baseColor() const {
    const TextureRef &texture = entry_ ? entry_->textures[static_cast<size_t>(MaterialTexture::BaseColor)] : TextureRef();
    if (!entry_ || entry_->state != AssetState::Ready || !texture.ready()) {
        return {};
    }
    return texture.gpu();
}

MaterialHandle MaterialRef::gpu() const {
    if (!entry_ || entry_->core == nullptr || entry_->state != AssetState::Ready) {
        return {};
    }
    entry_->core->syncMaterial(*entry_);
    return entry_->gpuMaterial;
}

std::shared_ptr<const ModelData> ModelRef::skinModel() const {
    if (!entry_ || entry_->core == nullptr || entry_->state != AssetState::Ready) {
        return nullptr;
    }
    return entry_->model.skinModel;
}

const std::vector<MeshDraw> &ModelRef::draws() const {
    if (!entry_ || entry_->core == nullptr) {
        return NO_DRAWS;
    }
    AssetEntry &entry = *entry_;
    if (entry.state != AssetState::Ready) {
        return entry.core->fallbackDraws;
    }
    if (entry.drawsGeneration != entry.core->generation) {
        entry.draws = entry.model.draws;
        for (size_t i = 0; i < entry.draws.size(); ++i) {
            const auto found = entry.materials.find(entry.model.drawMaterialSlots[i]);
            if (found == entry.materials.end() || !found->second.ready()) {
                continue;
            }
            if (const MaterialHandle material = found->second.gpu(); !material.isNull()) {
                entry.draws[i].material = material;
            }
        }
        entry.drawsGeneration = entry.core->generation;
    }
    return entry.draws;
}

// ---------------------------------------------------------------------------------------------------------------------------------
// The manager

void registerAssetCVars(CVarRegistry &registry) {
    if (registry.exists("asset.async")) {
        return;
    }
    registry.add<bool>("asset.async", true, "Load assets on the job system and upload them in AssetManager::update (read when the player starts)");
    registry.add<int64_t>("asset.upload_budget_kb", 16384, "Texture and mesh data AssetManager::update uploads per call, in KiB (at least one asset per call)",
                          CVAR_NONE, [](const CVarValue &value) -> std::string {
                              const int64_t v = std::get<int64_t>(value);
                              return (v >= 1 && v <= (1 << 22)) ? std::string() : "must be between 1 and 4194304, got " + std::to_string(v);
                          });
    registry.add<bool>("asset.hot_reload", false, "Watch project://assets, cook changed sources with stok_cooker and reload them while the player runs (Task 3.7; dev builds, read when the player starts)");
    registry.add<int64_t>("asset.watch_interval_ms", 500, "How often the hot reload watcher looks at the asset folder, in milliseconds (read when the player starts)",
                          CVAR_NONE, [](const CVarValue &value) -> std::string {
                              const int64_t v = std::get<int64_t>(value);
                              return (v >= 10 && v <= 60000) ? std::string() : "must be between 10 and 60000, got " + std::to_string(v);
                          });
    registry.add<std::string>("asset.cooker_path", "", "stok_cooker for hot reload; empty = next to the player executable (read when the player starts)");
    registry.add<int64_t>("asset.exit_after_reloads", 0,
                          "Test aid: the player exits (code 0, with --screenshot after that frame) once this many hot reloads happened, successful or not; 0 = never",
                          CVAR_NONE, [](const CVarValue &value) -> std::string {
                              const int64_t v = std::get<int64_t>(value);
                              return v >= 0 ? std::string() : "must not be negative";
                          });
}

AssetManager::AssetManager(Renderer &renderer, Vfs &vfs, const AssetManagerConfig &config) : core_(std::make_shared<AssetCore>()) {
    core_->renderer = &renderer;
    core_->vfs = &vfs;
    core_->uploadBudget = config.uploadBudgetBytes;
    if (config.jobs != nullptr) {
        core_->group = std::make_unique<JobGroup>(*config.jobs);
    }
    std::string error;
    core_->checker = renderer.createTexture(checkerTexture(), "asset.fallback.checker", &error);
    core_->cube = renderer.createMesh(cubeMesh(), "asset.fallback.cube", &error);
    MaterialDesc checkerDesc;
    checkerDesc.textures[static_cast<size_t>(MaterialTexture::BaseColor)] = core_->checker;
    core_->checkerMaterial = renderer.createMaterial(checkerDesc, "asset.fallback.checker", &error);
    MeshDraw draw;
    draw.mesh = core_->cube;
    draw.material = core_->checkerMaterial;
    core_->fallbackDraws.push_back(draw);
}

AssetManager::~AssetManager() {
    if (core_->group) {
        core_->group->wait(); // the jobs use the VFS and their entries
    }
    core_->done.clear();
    core_->awaiting.clear();
    core_->shutdown();
}

void AssetManager::update() {
    core_->update(false);
}

void AssetManager::finishLoading() {
    STOK_PROFILE_ZONE("asset finishLoading");
    if (!core_->group) {
        return;
    }
    do {
        core_->group->wait();
        core_->update(true);
    } while (core_->busy());
}

bool AssetManager::busy() const {
    return core_->busy();
}

void AssetManager::reload(Guid guid) {
    STOK_PROFILE_ZONE("asset reload request");
    std::set<AssetEntry *> visited;
    for (const AssetType type : {AssetType::Model, AssetType::Material, AssetType::Texture}) {
        if (const auto found = core_->entries.find(keyOf(type, guid)); found != core_->entries.end()) {
            const std::shared_ptr<AssetEntry> entry = found->second; // reloading may change the map
            core_->reloadTree(entry, visited);
        }
    }
}

void AssetManager::setLightmapUvs(bool enabled) {
    core_->lightmapUvs = enabled;
}

void AssetManager::setUploadBudget(int64_t bytes) {
    core_->uploadBudget = bytes;
}

TextureRef AssetManager::loadTexture(Guid guid) {
    return TextureRef(core_->acquire(AssetType::Texture, guid));
}

MaterialRef AssetManager::loadMaterial(Guid guid) {
    return MaterialRef(core_->acquire(AssetType::Material, guid));
}

ModelRef AssetManager::loadModel(Guid guid) {
    return ModelRef(core_->acquire(AssetType::Model, guid));
}

AssetManagerStats AssetManager::stats() const {
    AssetManagerStats result = core_->stats;
    for (AssetTypeStats *stats : {&result.textures, &result.materials, &result.models}) {
        stats->perState = {};
        stats->gpuBytes = 0;
    }
    for (const auto &[key, entry] : core_->entries) {
        AssetTypeStats &stats = entry->type == AssetType::Texture    ? result.textures
                                : entry->type == AssetType::Material ? result.materials
                                                                     : result.models;
        ++stats.perState[static_cast<size_t>(entry->state)];
        stats.gpuBytes += entry->gpuBytes;
    }
    return result;
}

void AssetManager::publishStats(FrameStats &out) const {
    const AssetManagerStats s = stats();
    const auto publish = [&out](const char *name, const AssetTypeStats &t) {
        const std::string prefix = std::string("asset.") + name + ".";
        for (size_t i = 0; i < 4; ++i) {
            out.setCounter(prefix + assetStateName(static_cast<AssetState>(i)), t.perState[i]);
        }
        out.setCounter(prefix + "gpu_bytes", t.gpuBytes);
        out.setCounter(prefix + "loaded", t.loadedTotal);
        out.setCounter(prefix + "failed", t.failedTotal);
        out.setCounter(prefix + "unloaded", t.unloadedTotal);
    };
    publish("textures", s.textures);
    publish("materials", s.materials);
    publish("models", s.models);
    out.setCounter("asset.cache_hits", s.cacheHits);
    out.setCounter("asset.updates", s.updates);
    out.setCounter("asset.reloaded", s.reloadedTotal);
    out.setCounter("asset.reload_failed", s.reloadFailedTotal);
    out.setCounter("asset.upload.bytes_last_update", s.lastUpdateUploadedBytes);
    out.setCounter("asset.upload.deferred_last_update", s.lastUpdateDeferred);
}

} // namespace stok
