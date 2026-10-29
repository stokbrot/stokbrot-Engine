#pragma once

#include "stok/asset/asset_manager.hpp"
#include "stok/core/export.hpp"
#include "stok/render/renderer.hpp"
#include "stok/scene/world.hpp"

#include <string>
#include <vector>

// The glue between the world and the renderer (Task 4.3b, decision 026). The scene module knows
// GUIDs, the renderer knows GPU handles; this module turns the one into the other and builds the
// RenderList the renderer draws from.
//
//   stok::SceneRuntime runtime(world, assets);
//   runtime.install();                      // registers the transform systems and "resolve_models"
//   / "build_render_list" runtime.setAspect(width / float(height));
//   ... world.runFixedTick(...); world.runFrame(dt, alpha);           // the Extraction stage
//   builds the list renderView.list = runtime.renderList();
//
// Presentation "resolve_models": every MeshRenderer gets a ModelRef from the AssetManager (loading
// starts at once; while it loads the asset manager's fallback cube is drawn, a GUID that fails to
// load keeps the cube). Extraction "build_render_list": one MeshDraw per draw of each model, model
// matrix = the entity's world matrix interpolated by alpha * the draw's own matrix, previousModel
// from the previous tick; the first active CameraComponent gives the camera (not interpolated),
// LightComponents give the lights. Without an active camera the camera is left as the identity. The
// list stays valid until the next Extraction.

namespace stok {

class FrameStats;

// Task 6.5: what MeshDraw::pickId holds for the draws of an entity (its registry index + 1, so 0
// stays "nothing"; the renderer's id view keeps 24 bits) and the way back: the live entity with
// that id, entt::null if there is none.
STOK_API uint32_t pickIdOf(Entity entity);
STOK_API Entity entityFromPickId(const World &world, uint32_t pickId);

struct SceneRuntimeStats {
    int64_t draws = 0; // in the latest list
    int64_t lights = 0;
    int64_t decals = 0;           // Task 11.5: Decal entities in the latest list
    int64_t reflectionProbes = 0; // Task 11.8a: ReflectionProbe entities in the latest list
    int64_t fogVolumes = 0;       // Task 11.10: FogVolume entities in the latest list
    int64_t postVolumes = 0;      // Task 13.2a: PostVolume entities in the latest list
    int64_t particles = 0; // Task 11.6: ParticleEmitter entities in the latest list (the ones whose
                           // effect is known)
    int64_t renderers = 0; // MeshRenderer entities
    int64_t resolved = 0;  // model references made so far
    int64_t extractMicroseconds = 0; // total time in the extraction system
};

class STOK_API SceneRuntime {
public:
    // `world` and `assets` must outlive the runtime.
    SceneRuntime(World &world, AssetManager &assets);
    ~SceneRuntime(); // releases every model reference it made

    SceneRuntime(const SceneRuntime &) = delete;
    SceneRuntime &operator=(const SceneRuntime &) = delete;

    // Registers the systems (once). Call before adding systems that must run after the extraction's
    // inputs are final.
    void install();

    void setAspect(float aspect) { aspect_ = aspect; }
    float aspect() const { return aspect_; }

    // Task 11.6: the names of the particle effects, in the order of the table given to
    // Renderer::setParticleEffects. A ParticleEmitter whose effect is not among them is left out of
    // the list.
    void setParticleEffectNames(std::vector<std::string> names) {
        particleNames_ = std::move(names);
    }

    const RenderList &renderList() const { return list_; }
    SceneRuntimeStats stats() const { return stats_; }
    void
    publishStats(FrameStats &out) const; // runtime.extract.draws, .lights, .decals, .particles,
                                         // .us, runtime.renderers, runtime.models.resolved

    // The two systems' bodies, public so a test can call them without a schedule.
    void resolveModels();
    void buildRenderList(double alpha);

private:
    World &world_;
    AssetManager &assets_;
    float aspect_ = 16.0f / 9.0f;
    bool installed_ = false;
    std::vector<MeshDraw> draws_;
    std::vector<RenderLight> lights_;
    std::vector<RenderDecal> decals_;
    std::vector<MaterialRef> decalMaterials_; // keeps the materials of the decals loaded
    std::vector<Guid> decalMaterialGuids_;
    std::vector<std::pair<Guid, MaterialRef>> overrideMaterials_; // Task 13.7: MeshRenderer::material overrides in use (kept loaded)
    std::vector<RenderReflectionProbe> reflectionProbes_;
    std::vector<RenderFogVolume> fogVolumes_;
    std::vector<RenderPostVolume> postVolumes_;
    std::vector<RenderParticleEmitter> particles_;
    std::vector<std::string> particleNames_;
    RenderList list_;
    float lastViewProjection_[16];
    float lastViewModelViewProjection_[16];
    bool haveLast_ = false;
    SceneRuntimeStats stats_;
};

} // namespace stok
