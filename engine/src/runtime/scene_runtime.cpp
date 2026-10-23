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

uint32_t pickIdOf(Entity entity) { return static_cast<uint32_t>(entt::entt_traits<Entity>::to_entity(entity)) + 1u; }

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

// The runtime side of a MeshRenderer: the handle that keeps the model loaded. Lives in the registry next to the MeshRenderer.
struct ModelBinding {
    Guid guid;
    ModelRef ref;
};

void copyMatrix(const glm::mat4 &m, float out[16]) {
    std::memcpy(out, &m[0][0], 16 * sizeof(float));
}

uint32_t drawFlags(const MeshRenderer &r) {
    return (r.castsShadow ? DRAW_CASTS_SHADOW : 0u) | (r.shadowOnly ? DRAW_SHADOW_ONLY : 0u) | (r.ownerOnly ? DRAW_OWNER_ONLY : 0u) |
           (r.hiddenFromOwner ? DRAW_HIDDEN_FROM_OWNER : 0u);
}

} // namespace

SceneRuntime::SceneRuntime(World &world, AssetManager &assets) : world_(world), assets_(assets) {
    std::fill(std::begin(lastViewProjection_), std::end(lastViewProjection_), 0.0f);
    std::fill(std::begin(lastViewModelViewProjection_), std::end(lastViewModelViewProjection_), 0.0f);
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
    world_.addSystem(Stage::Presentation, "resolve_models", [this](World &, const StageContext &) { resolveModels(); });
    world_.addSystem(Stage::Extraction, "build_render_list", [this](World &, const StageContext &context) { buildRenderList(context.alpha); });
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
    for (auto [entity, renderer, binding, wt] : reg.view<MeshRenderer, ModelBinding, WorldTransform>().each()) {
        ++renderers;
        const glm::mat4 world = interpolateWorld(wt, a);
        const uint32_t flags = drawFlags(renderer);
        const SkinPose *pose = reg.try_get<SkinPose>(entity); // Task 9.4: the animation runtime's skin matrices of this entity
        const bool skinned = pose && pose->matrices && !pose->matrices->empty();
        for (const MeshDraw &source : binding.ref.draws()) {
            MeshDraw draw = source;
            glm::mat4 local;
            std::memcpy(&local[0][0], source.model, sizeof(source.model));
            copyMatrix(world * local, draw.model);
            copyMatrix(wt.previous * local, draw.previousModel);
            draw.flags = flags;
            draw.owner = static_cast<uint32_t>(std::max(renderer.owner, 0));
            draw.pickId = pickIdOf(entity);
            if (skinned) {
                draw.skinMatrices = &(*pose->matrices)[0][0][0];
                draw.skinJointCount = static_cast<uint32_t>(pose->matrices->size());
            }
            draws_.push_back(draw);
        }
    }

    RenderCamera camera;
    ViewModelCamera viewModel;
    uint32_t owner = 0;
    bool haveCamera = false;
    for (auto [entity, component, wt] : reg.view<CameraComponent, WorldTransform>().each()) {
        if (!component.active) {
            continue;
        }
        // the view is the inverse of the camera's rigid transform; a scale on the camera would only distort the picture
        const Transform rigid = fromMatrix(wt.world);
        const glm::mat4 view = glm::inverse(toMatrix({.position = rigid.position, .rotation = rigid.rotation, .scale = glm::vec3(1.0f)}));
        const glm::mat4 viewProjection = makePerspective(component.fovY, aspect_, component.nearPlane, component.farPlane) * view;
        copyMatrix(viewProjection, camera.viewProjection);
        std::memcpy(camera.position, &rigid.position[0], sizeof(camera.position));
        // Task 5.9: the view-model pass sees the same view through its own field of view
        const float viewModelFov = component.viewModelFovY > 0.0f ? component.viewModelFovY : component.fovY;
        copyMatrix(makePerspective(viewModelFov, aspect_, component.nearPlane, component.farPlane) * view, viewModel.viewProjection);
        owner = static_cast<uint32_t>(std::max(component.owner, 0));
        haveCamera = true;
        break;
    }
    if (haveCamera && haveLast_) {
        std::memcpy(camera.previousViewProjection, lastViewProjection_, sizeof(lastViewProjection_));
        std::memcpy(viewModel.previousViewProjection, lastViewModelViewProjection_, sizeof(lastViewModelViewProjection_));
    } else if (haveCamera) {
        std::memcpy(camera.previousViewProjection, camera.viewProjection, sizeof(camera.viewProjection));
        std::memcpy(viewModel.previousViewProjection, viewModel.viewProjection, sizeof(viewModel.viewProjection));
    }
    if (haveCamera) {
        std::memcpy(lastViewProjection_, camera.viewProjection, sizeof(lastViewProjection_));
        std::memcpy(lastViewModelViewProjection_, viewModel.viewProjection, sizeof(lastViewModelViewProjection_));
        haveLast_ = true;
    }

    for (auto [entity, component, wt] : reg.view<LightComponent, WorldTransform>().each()) {
        const glm::mat4 world = interpolateWorld(wt, a);
        RenderLight light;
        light.type = component.kind == LightKind::Directional ? LightType::Directional
                     : component.kind == LightKind::Spot      ? LightType::Spot
                                                              : LightType::Point;
        const glm::vec3 position(world[3]);
        const glm::vec3 direction = glm::normalize(glm::vec3(world * glm::vec4(0.0f, 0.0f, -1.0f, 0.0f)));
        std::memcpy(light.position, &position[0], sizeof(light.position));
        std::memcpy(light.direction, &direction[0], sizeof(light.direction));
        std::memcpy(light.color, &component.color[0], sizeof(light.color));
        light.intensity = component.intensity;
        light.range = component.range;
        light.castsShadows = component.castsShadows;
        lights_.push_back(light);
    }

    list_.camera = camera;
    list_.viewModel = viewModel;
    list_.owner = owner;
    list_.draws = draws_;
    list_.lights = lights_;
    stats_.draws = static_cast<int64_t>(draws_.size());
    stats_.lights = static_cast<int64_t>(lights_.size());
    stats_.renderers = renderers;
    stats_.extractMicroseconds +=
        std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - started).count();
}

void SceneRuntime::publishStats(FrameStats &out) const {
    out.setCounter("runtime.extract.draws", stats_.draws);
    out.setCounter("runtime.extract.lights", stats_.lights);
    out.setCounter("runtime.extract.us", stats_.extractMicroseconds);
    out.setCounter("runtime.renderers", stats_.renderers);
    out.setCounter("runtime.models.resolved", stats_.resolved);
}

} // namespace stok
