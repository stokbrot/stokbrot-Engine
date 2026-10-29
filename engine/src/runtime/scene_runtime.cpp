#include "stok/runtime/scene_runtime.hpp"

#include "stok/core/frame_stats.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/render/camera.hpp"
#include "stok/scene/components.hpp"
#include "stok/scene/transform.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>

STOK_DEFINE_LOG_CATEGORY(Runtime, "runtime")

namespace stok {

uint32_t pickIdOf(Entity entity) {
    return static_cast<uint32_t>(entt::entt_traits<Entity>::to_entity(entity)) + 1u;
}

Entity entityFromPickId(const World &world, uint32_t pickId) {
    if (pickId == 0) {
        return entt::null;
    }
    for (const Entity entity : world.registry().view<entt::entity>()) {
        if (pickIdOf(entity) == pickId) {
            return entity;
        }
    }
    return entt::null;
}

namespace {

// The runtime side of a MeshRenderer: the handle that keeps the model loaded. Lives in the registry
// next to the MeshRenderer.
struct ModelBinding {
    Guid guid;
    ModelRef ref;
};

void copyMatrix(const glm::mat4 &m, float out[16]) {
    std::memcpy(out, &m[0][0], 16 * sizeof(float));
}

uint32_t drawFlags(const MeshRenderer &r) {
    return (r.castsShadow ? DRAW_CASTS_SHADOW : 0u) | (r.shadowOnly ? DRAW_SHADOW_ONLY : 0u) |
           (r.ownerOnly ? DRAW_OWNER_ONLY : 0u) | (r.hiddenFromOwner ? DRAW_HIDDEN_FROM_OWNER : 0u);
}

} // namespace

SceneRuntime::SceneRuntime(World &world, AssetManager &assets) : world_(world), assets_(assets) {
    std::fill(std::begin(lastViewProjection_), std::end(lastViewProjection_), 0.0f);
    std::fill(std::begin(lastViewModelViewProjection_), std::end(lastViewModelViewProjection_),
              0.0f);
}

SceneRuntime::~SceneRuntime() {
    world_.registry().clear<ModelBinding>();
}

void SceneRuntime::install() {
    if (installed_) {
        return;
    }
    installed_ = true;
    registerTransformSystems(world_);
    world_.addSystem(Stage::Presentation, "resolve_models",
                     [this](World &, const StageContext &) { resolveModels(); });
    world_.addSystem(
        Stage::Extraction, "build_render_list",
        [this](World &, const StageContext &context) { buildRenderList(context.alpha); });
}

void SceneRuntime::resolveModels() {
    STOK_PROFILE_ZONE("resolveModels");
    entt::registry &reg = world_.registry();
    std::vector<Entity> todo;
    for (auto [entity, renderer] : reg.view<MeshRenderer>().each()) {
        const ModelBinding *binding = reg.try_get<ModelBinding>(entity);
        if (!binding || binding->guid != renderer.model) {
            todo.push_back(entity);
        }
    }
    for (const Entity entity : todo) {
        const Guid guid = reg.get<MeshRenderer>(entity).model;
        reg.emplace_or_replace<ModelBinding>(entity, ModelBinding{guid, assets_.loadModel(guid)});
        ++stats_.resolved;
    }
    // a MeshRenderer that was removed releases its model
    std::vector<Entity> orphans;
    for (const Entity entity : reg.view<ModelBinding>(entt::exclude<MeshRenderer>)) {
        orphans.push_back(entity);
    }
    for (const Entity entity : orphans) {
        reg.remove<ModelBinding>(entity);
    }
}

void SceneRuntime::buildRenderList(double alpha) {
    STOK_PROFILE_ZONE("buildRenderList");
    const auto started = std::chrono::steady_clock::now();
    entt::registry &reg = world_.registry();
    const float a = static_cast<float>(alpha);

    draws_.clear();
    lights_.clear();
    int64_t renderers = 0;
    std::vector<Guid> usedOverrides;
    const auto overrideFor = [&](const Guid &guid) -> MaterialHandle {
        auto known = std::find_if(overrideMaterials_.begin(), overrideMaterials_.end(), [&](const auto &entry) { return entry.first == guid; });
        if (known == overrideMaterials_.end()) {
            overrideMaterials_.emplace_back(guid, assets_.loadMaterial(guid));
            known = overrideMaterials_.end() - 1;
        }
        usedOverrides.push_back(guid);
        return known->second.gpu();
    };
    for (auto [entity, renderer, binding, wt] :
         reg.view<MeshRenderer, ModelBinding, WorldTransform>().each()) {
        ++renderers;
        const glm::mat4 world = interpolateWorld(wt, a);
        const uint32_t flags = drawFlags(renderer);
        const SkinPose *pose = reg.try_get<SkinPose>(
            entity); // Task 9.4: the animation runtime's skin matrices of this entity
        const bool skinned = pose && pose->matrices && !pose->matrices->empty();
        for (const MeshDraw &source : binding.ref.draws()) {
            MeshDraw draw = source;
            glm::mat4 local;
            std::memcpy(&local[0][0], source.model, sizeof(source.model));
            copyMatrix(world * local, draw.model);
            copyMatrix(wt.previous * local, draw.previousModel);
            draw.flags = flags;
            if (!renderer.material.isNull()) {
                draw.material = overrideFor(renderer.material);
            }
            draw.owner = static_cast<uint32_t>(std::max(renderer.owner, 0));
            draw.pickId = pickIdOf(entity);
            draw.lightmap = renderer.lightmap;
            std::memcpy(draw.lightmapScaleOffset, &renderer.lightmapScaleOffset[0],
                        sizeof(draw.lightmapScaleOffset));
            if (skinned) {
                draw.skinMatrices = &(*pose->matrices)[0][0][0];
                draw.skinJointCount = static_cast<uint32_t>(pose->matrices->size());
            }
            draws_.push_back(draw);
        }
    }

    std::erase_if(overrideMaterials_, [&](const auto &entry) { return std::find(usedOverrides.begin(), usedOverrides.end(), entry.first) == usedOverrides.end(); });

    RenderCamera camera;
    ViewModelCamera viewModel;
    uint32_t owner = 0;
    bool haveCamera = false;
    for (auto [entity, component, wt] : reg.view<CameraComponent, WorldTransform>().each()) {
        if (!component.active) {
            continue;
        }
        // the view is the inverse of the camera's rigid transform; a scale on the camera would only
        // distort the picture
        const Transform rigid = fromMatrix(wt.world);
        const glm::mat4 view = glm::inverse(toMatrix(
            {.position = rigid.position, .rotation = rigid.rotation, .scale = glm::vec3(1.0f)}));
        const glm::mat4 viewProjection =
            makePerspective(component.fovY, aspect_, component.nearPlane, component.farPlane) *
            view;
        copyMatrix(viewProjection, camera.viewProjection);
        std::memcpy(camera.position, &rigid.position[0], sizeof(camera.position));
        camera.nearPlane = component.nearPlane; // Task 13.2b: the lens
        camera.farPlane = component.farPlane;
        camera.fovY = component.fovY;
        camera.focusDistance = component.focusDistance;
        camera.focalLength = component.focalLength;
        camera.aperture = component.aperture;
        // Task 5.9: the view-model pass sees the same view through its own field of view
        const float viewModelFov =
            component.viewModelFovY > 0.0f ? component.viewModelFovY : component.fovY;
        copyMatrix(makePerspective(viewModelFov, aspect_, component.nearPlane, component.farPlane) *
                       view,
                   viewModel.viewProjection);
        owner = static_cast<uint32_t>(std::max(component.owner, 0));
        haveCamera = true;
        break;
    }
    if (haveCamera && haveLast_) {
        std::memcpy(camera.previousViewProjection, lastViewProjection_,
                    sizeof(lastViewProjection_));
        std::memcpy(viewModel.previousViewProjection, lastViewModelViewProjection_,
                    sizeof(lastViewModelViewProjection_));
    } else if (haveCamera) {
        std::memcpy(camera.previousViewProjection, camera.viewProjection,
                    sizeof(camera.viewProjection));
        std::memcpy(viewModel.previousViewProjection, viewModel.viewProjection,
                    sizeof(viewModel.viewProjection));
    }
    if (haveCamera) {
        std::memcpy(lastViewProjection_, camera.viewProjection, sizeof(lastViewProjection_));
        std::memcpy(lastViewModelViewProjection_, viewModel.viewProjection,
                    sizeof(lastViewModelViewProjection_));
        haveLast_ = true;
    }

    for (auto [entity, component, wt] : reg.view<LightComponent, WorldTransform>().each()) {
        const glm::mat4 world = interpolateWorld(wt, a);
        RenderLight light;
        light.type = component.kind == LightKind::Directional ? LightType::Directional
                     : component.kind == LightKind::Spot      ? LightType::Spot
                                                              : LightType::Point;
        const glm::vec3 position(world[3]);
        const glm::vec3 direction =
            glm::normalize(glm::vec3(world * glm::vec4(0.0f, 0.0f, -1.0f, 0.0f)));
        std::memcpy(light.position, &position[0], sizeof(light.position));
        std::memcpy(light.direction, &direction[0], sizeof(light.direction));
        std::memcpy(light.color, &component.color[0], sizeof(light.color));
        light.intensity = component.intensity;
        light.range = component.range;
        light.castsShadows = component.castsShadows;
        lights_.push_back(light);
    }

    // Task 11.5: the decals, oldest first (spawn serial, then entity id); a material that is not
    // ready yet draws as the built-in bullet hole until it is. The renderer keeps the newest
    // `render.decals.max` of them.
    decals_.clear();
    {
        struct Item {
            int64_t serial;
            Entity entity;
        };
        std::vector<Item> items;
        for (auto [entity, component, wt] : reg.view<Decal, WorldTransform>().each()) {
            items.push_back({component.serial, entity});
        }
        std::sort(items.begin(), items.end(), [](const Item &x, const Item &y) {
            return x.serial != y.serial ? x.serial < y.serial
                                        : static_cast<uint32_t>(entt::to_integral(x.entity)) <
                                              static_cast<uint32_t>(entt::to_integral(y.entity));
        });
        decalMaterials_.clear();
        decalMaterialGuids_.clear();
        for (const Item &item : items) {
            const Decal &component = reg.get<Decal>(item.entity);
            const WorldTransform &wt = reg.get<WorldTransform>(item.entity);
            RenderDecal decal;
            const glm::mat4 model =
                wt.world * glm::scale(glm::mat4(1.0f), glm::max(component.size, glm::vec3(0.001f)));
            copyMatrix(model, decal.model);
            if (!component.material.isNull()) {
                const auto known = std::find(decalMaterialGuids_.begin(), decalMaterialGuids_.end(),
                                             component.material);
                size_t index = static_cast<size_t>(known - decalMaterialGuids_.begin());
                if (known == decalMaterialGuids_.end()) {
                    decalMaterialGuids_.push_back(component.material);
                    decalMaterials_.push_back(assets_.loadMaterial(component.material));
                    index = decalMaterials_.size() - 1;
                }
                decal.material = decalMaterials_[index].gpu();
            }
            std::memcpy(decal.color, &component.color[0], sizeof(decal.color));
            decal.fadeAngle = component.fadeAngle;
            decal.fadeDistance = component.fadeDistance;
            decal.normalStrength = component.normalStrength;
            decals_.push_back(decal);
        }
    }

    // Task 11.8a: the reflection probes (the first MAX_REFLECTION_PROBES, by entity id). The
    // version is a hash of the fields: the renderer bakes the probe again when it changes.
    reflectionProbes_.clear();
    for (auto [entity, component, wt] : reg.view<ReflectionProbe, WorldTransform>().each()) {
        RenderReflectionProbe probe;
        probe.id = static_cast<uint32_t>(entt::to_integral(entity)) + 1u;
        uint32_t hash = 2166136261u;
        const auto mix = [&hash](float value) {
            uint32_t bits;
            std::memcpy(&bits, &value, sizeof(bits));
            hash = (hash ^ bits) * 16777619u;
        };
        mix(component.extents.x);
        mix(component.extents.y);
        mix(component.extents.z);
        mix(component.blendDistance);
        mix(static_cast<float>(component.resolution));
        mix(static_cast<float>(component.importance));
        probe.version = hash;
        probe.position[0] = wt.world[3].x;
        probe.position[1] = wt.world[3].y;
        probe.position[2] = wt.world[3].z;
        probe.extents[0] = std::max(component.extents.x, 0.01f);
        probe.extents[1] = std::max(component.extents.y, 0.01f);
        probe.extents[2] = std::max(component.extents.z, 0.01f);
        probe.blendDistance = component.blendDistance;
        probe.resolution = static_cast<uint32_t>(std::clamp(component.resolution, 32, 512));
        probe.importance = component.importance;
        reflectionProbes_.push_back(probe);
    }
    std::sort(
        reflectionProbes_.begin(), reflectionProbes_.end(),
        [](const RenderReflectionProbe &a, const RenderReflectionProbe &b) { return a.id < b.id; });
    if (reflectionProbes_.size() > MAX_REFLECTION_PROBES) {
        reflectionProbes_.resize(MAX_REFLECTION_PROBES);
    }

    // Task 11.10: the fog volumes (the first MAX_FOG_VOLUMES, by entity id): the unit cube of the
    // model is the box
    fogVolumes_.clear();
    for (auto [entity, component, wt] : reg.view<FogVolume, WorldTransform>().each()) {
        if (fogVolumes_.size() >= MAX_FOG_VOLUMES) {
            break;
        }
        RenderFogVolume volume;
        copyMatrix(wt.world *
                       glm::scale(glm::mat4(1.0f), glm::max(component.size, glm::vec3(0.01f))),
                   volume.model);
        volume.color[0] = component.color.x;
        volume.color[1] = component.color.y;
        volume.color[2] = component.color.z;
        volume.density = std::max(component.density, 0.0f);
        volume.blendDistance = std::max(component.blendDistance, 0.0f);
        fogVolumes_.push_back(volume);
    }

    // Task 13.2a: the post volumes (the first MAX_POST_VOLUMES, sorted by priority then entity id)
    postVolumes_.clear();
    {
        std::vector<std::pair<int, RenderPostVolume>> found;
        for (auto [entity, component, wt] : reg.view<PostVolume, WorldTransform>().each()) {
            if (found.size() >= MAX_POST_VOLUMES) {
                break;
            }
            RenderPostVolume volume;
            copyMatrix(wt.world * glm::scale(glm::mat4(1.0f), glm::max(component.size, glm::vec3(0.01f))), volume.model);
            volume.blendDistance = std::max(component.blendDistance, 0.0f);
            volume.grading.enabled = true;
            volume.grading.temperature = component.temperature;
            volume.grading.tint = component.tint;
            volume.grading.lift = component.lift;
            volume.grading.gamma = component.gamma;
            volume.grading.gain = component.gain;
            volume.grading.contrast = component.contrast;
            volume.grading.saturation = component.saturation;
            found.emplace_back(component.priority, volume);
        }
        std::stable_sort(found.begin(), found.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
        for (auto &entry : found) {
            postVolumes_.push_back(entry.second);
        }
    }

    // Task 11.6: the particle emitters. The id says "the same emitter as last frame"; a spawned
    // effect has its own serial (bit 31 clear), any other emitter takes the entity (bit 31 set), so
    // an entity slot that is reused never looks like the emitter that was there before.
    particles_.clear();
    for (auto [entity, component, wt] : reg.view<ParticleEmitter, WorldTransform>().each()) {
        const auto found =
            std::find(particleNames_.begin(), particleNames_.end(), component.effect);
        if (found == particleNames_.end() || particles_.size() >= MAX_PARTICLE_EMITTERS) {
            continue;
        }
        RenderParticleEmitter emitter;
        emitter.id = component.serial > 0
                         ? static_cast<uint32_t>(component.serial) & 0x7fffffffu
                         : (static_cast<uint32_t>(entt::to_integral(entity)) | 0x80000000u);
        emitter.effect = static_cast<uint32_t>(found - particleNames_.begin());
        copyMatrix(wt.world, emitter.model);
        emitter.rateScale = component.rateScale;
        particles_.push_back(emitter);
    }
    std::sort(
        particles_.begin(), particles_.end(),
        [](const RenderParticleEmitter &a, const RenderParticleEmitter &b) { return a.id < b.id; });

    list_.camera = camera;
    list_.viewModel = viewModel;
    list_.owner = owner;
    list_.draws = draws_;
    list_.lights = lights_;
    list_.decals = decals_;
    list_.particles = particles_;
    list_.reflectionProbes = reflectionProbes_;
    list_.fogVolumes = fogVolumes_;
    list_.postVolumes = postVolumes_;
    stats_.postVolumes = static_cast<int64_t>(postVolumes_.size());
    stats_.fogVolumes = static_cast<int64_t>(fogVolumes_.size());
    stats_.reflectionProbes = static_cast<int64_t>(reflectionProbes_.size());
    stats_.particles = static_cast<int64_t>(particles_.size());
    stats_.decals = static_cast<int64_t>(decals_.size());
    stats_.draws = static_cast<int64_t>(draws_.size());
    stats_.lights = static_cast<int64_t>(lights_.size());
    stats_.renderers = renderers;
    stats_.extractMicroseconds += std::chrono::duration_cast<std::chrono::microseconds>(
                                      std::chrono::steady_clock::now() - started)
                                      .count();
}

void SceneRuntime::publishStats(FrameStats &out) const {
    out.setCounter("runtime.extract.draws", stats_.draws);
    out.setCounter("runtime.extract.lights", stats_.lights);
    out.setCounter("runtime.extract.decals", stats_.decals);
    out.setCounter("runtime.extract.reflectionProbes", stats_.reflectionProbes);
    out.setCounter("runtime.extract.fogVolumes", stats_.fogVolumes);
    out.setCounter("runtime.extract.postVolumes", stats_.postVolumes);
    out.setCounter("runtime.extract.particles", stats_.particles);
    out.setCounter("runtime.extract.us", stats_.extractMicroseconds);
    out.setCounter("runtime.renderers", stats_.renderers);
    out.setCounter("runtime.models.resolved", stats_.resolved);
}

} // namespace stok
