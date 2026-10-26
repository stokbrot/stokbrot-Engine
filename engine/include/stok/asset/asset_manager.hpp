#pragma once

#include "stok/asset/cooked_asset.hpp"
#include "stok/core/guid.hpp"
#include "stok/asset/material_asset.hpp"
#include "stok/asset/model_asset.hpp"
#include "stok/core/export.hpp"
#include "stok/render/renderer.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// Runtime asset manager (Task 3.6a): loads cooked assets (cache://cooked/<guid>.stok) by GUID and hands out typed, reference-counted
// handles. An asset is loaded once however many handles ask for it, and unloaded (its GPU resources destroyed) when the last handle goes.
//
//   stok::AssetManager assets(renderer, vfs);
//   stok::ModelRef model = assets.loadModel(guid);   // never null; check state(), or just draw model.draws()
//   for (const stok::MeshDraw &draw : model.draws()) { ... }
//
// States: Queued (asked for, not started), Loading, Ready, Failed. While an asset is not Ready, and when it Failed, the accessors return
// a fallback made in code (a checker texture, a cube, the default material), so the caller never needs a null check. A GUID that
// cannot be loaded (unknown, damaged, wrong type) is Failed with one warning in the log; the message is in error().
//
// Async loading (Task 3.6b): with a JobSystem in the config, load calls return at once with the asset Queued. File reads and payload
// validation run as jobs; update(), once per frame on the main thread, takes the finished ones and does the GPU uploads, at most
// asset.upload_budget_kb of texture and mesh data per call (at least one asset per call, so nothing starves), in the order the loads
// were asked for. Nothing in update() or in the load calls waits for a job. Queued = asked for and being read; Loading = read, waiting
// for its upload. The final state does not depend on the thread count or on timing; finishLoading() blocks until nothing is pending
// (for start-up and tests). Without a JobSystem every load is finished inside the load call (Task 3.6a behaviour) and update() has nothing to do.
//
// Threading: the manager and every handle belong to the main thread (the one that owns the Renderer). A handle that outlives the
// manager is harmless: it reads as Failed and releases nothing.

namespace stok {

class CVarRegistry;
class FrameStats;
class JobSystem;
class Vfs;

// asset.async (bool, player: load on the job system), asset.upload_budget_kb (int, per-frame upload budget of AssetManager::update).
STOK_API void registerAssetCVars(CVarRegistry &registry);

enum class AssetState { Queued, Loading, Ready, Failed };
STOK_API const char *assetStateName(AssetState state);

struct AssetEntry; // internal
struct AssetCore;  // internal

// Shared part of the typed handles. Copying adds a reference, destroying removes one.
class STOK_API AssetRef {
  public:
    AssetRef() = default;
    AssetRef(const AssetRef &other);
    AssetRef(AssetRef &&other) noexcept;
    AssetRef &operator=(const AssetRef &other);
    AssetRef &operator=(AssetRef &&other) noexcept;
    ~AssetRef();

    bool valid() const { return entry_ != nullptr; } // false for a default-constructed handle (and after reset)
    explicit operator bool() const { return valid(); }
    Guid guid() const;
    AssetState state() const; // Failed for an invalid handle
    bool ready() const { return state() == AssetState::Ready; }
    const std::string &error() const; // why it Failed; empty otherwise
    int64_t useCount() const;         // handles to this asset (all types of handle), 0 for an invalid one
    void reset();

  protected:
    explicit AssetRef(std::shared_ptr<AssetEntry> entry);
    std::shared_ptr<AssetEntry> entry_;
    friend class AssetManager;
    friend struct AssetCore;
    friend struct AssetCore;
};

class STOK_API TextureRef : public AssetRef {
  public:
    TextureRef() = default;
    // The texture, or the checker texture while it is not Ready and when it Failed. Null only for an invalid handle or after shutdown.
    TextureHandle gpu() const;

  private:
    using AssetRef::AssetRef;
    friend class AssetManager;
    friend struct AssetCore;
};

class STOK_API MaterialRef : public AssetRef {
  public:
    MaterialRef() = default;
    // The material, or the default one (white, opaque, single sided) while it is not Ready and when it Failed.
    const MaterialData &data() const;
    // The base colour texture once the material and that texture are Ready (the material keeps its textures loaded); null otherwise.
    TextureHandle baseColor() const;
    // Task 5.1: the renderer material once this asset is Ready (null before and after Failed). It follows the textures: one that is not
    // Ready yet reads as none (white, or a flat normal), and the material is updated in place when it arrives, so the handle stays valid
    // (until the next hot reload or unload of this asset) and a draw that holds it never needs to be rebuilt.
    MaterialHandle gpu() const;

  private:
    using AssetRef::AssetRef;
    friend class AssetManager;
    friend struct AssetCore;
};

class STOK_API ModelRef : public AssetRef {
  public:
    ModelRef() = default;
    // The draws of the model with the renderer material of each slot as far as the material asset is Ready (the other draws keep the debug
    // colour of their slot). While the model is not Ready and when it Failed: one draw of a cube with the checker texture.
    // The reference stays valid until the next call after any asset changed state.
    const std::vector<MeshDraw> &draws() const;
    // Task 9.4: the joints and clips of a Ready skinned model (a ModelData with only those two filled), else null. Its draws point at a mesh with a skin
    // stream; give a draw MeshDraw::skinMatrices to deform it.
    std::shared_ptr<const ModelData> skinModel() const;

  private:
    using AssetRef::AssetRef;
    friend class AssetManager;
    friend struct AssetCore;
};

struct AssetTypeStats {
    // Assets per state (a Failed one counts while a handle to it exists).
    std::array<int64_t, 4> perState{};
    int64_t gpuBytes = 0;      // vertex + index bytes, or the mip chain, of the Ready assets
    int64_t loadedTotal = 0;   // loads that reached Ready since the manager was created
    int64_t failedTotal = 0;   // loads that ended Failed
    int64_t unloadedTotal = 0; // assets unloaded because the last handle went
};

struct AssetManagerConfig {
    JobSystem *jobs = nullptr;               // null: synchronous loading. Must outlive the manager.
    int64_t uploadBudgetBytes = 16ll << 20; // per update(); see setUploadBudget
};

struct AssetManagerStats {
    AssetTypeStats textures;
    AssetTypeStats materials;
    AssetTypeStats models;
    int64_t cacheHits = 0; // load calls answered by an asset that was already there
    int64_t lastUpdateUploadedBytes = 0; // what the latest update() uploaded
    int64_t lastUpdateDeferred = 0;      // assets that were read but had to wait for the next update because of the budget
    int64_t updates = 0;
    int64_t reloadedTotal = 0;     // reloads (Task 3.7) that replaced an asset
    int64_t reloadFailedTotal = 0; // reloads that kept the old version because the new one could not be read or uploaded
};

class STOK_API AssetManager {
  public:
    // `renderer` and `vfs` must outlive the manager. Makes the fallbacks (checker texture, cube mesh).
    AssetManager(Renderer &renderer, Vfs &vfs, const AssetManagerConfig &config = {});
    ~AssetManager(); // unloads everything; handles that are still around read as Failed afterwards
    AssetManager(const AssetManager &) = delete;
    AssetManager &operator=(const AssetManager &) = delete;

    TextureRef loadTexture(Guid guid);
    MaterialRef loadMaterial(Guid guid);
    // Loads the model, and the material sub-assets (and through them the base colour textures) of the slots its draws use.
    ModelRef loadModel(Guid guid);

    // Once per frame: uploads what the jobs have read, within the budget. Never blocks.
    void update();
    // Blocks until every load asked for so far, and the dependencies they bring, is Ready or Failed (ignores the budget).
    void finishLoading();
    // Any asset still Queued or Loading, or being reloaded?
    bool busy() const;

    // Hot reload (Task 3.7): reads the cooked file of `guid` again, for every loaded asset with that GUID (and, for a model, the
    // materials and base colour textures it uses; for a material, its texture), and replaces it in the same entry, so every handle sees
    // the new version after a later update(). The old GPU resource is retired through the renderer's deletion queue. An asset that is
    // Ready stays Ready with its old content until the new one is read and uploaded; if that fails, it keeps the old content and the
    // failure is logged (category asset) and counted. A Failed asset is loaded again. Does nothing for a GUID nobody has loaded.
    // Handles' `gpu()` results (and the draws of a model) are valid until the next update().
    void reload(Guid guid);
    void setUploadBudget(int64_t bytes);
    // Task 11.9c: models loaded from now on also upload their lightmap UVs (8 bytes per vertex, needed by baked lightmaps; default off, so a scene
    // without lightmaps pays nothing). Call before the scene's models are asked for.
    void setLightmapUvs(bool enabled);

    AssetManagerStats stats() const;
    // Sets the counters asset.<type>.<state>, asset.<type>.gpu_bytes, asset.<type>.loaded/failed/unloaded and asset.cache_hits.
    void publishStats(FrameStats &out) const;

  private:
    std::shared_ptr<AssetCore> core_;
};

} // namespace stok
