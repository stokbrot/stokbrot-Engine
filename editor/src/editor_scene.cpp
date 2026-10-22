#include "editor_scene.hpp"

#include "stok/core/frame_stats.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/render/renderer.hpp"
#include "stok/scene/components.hpp"
#include "stok/scene/serialization.hpp"
#include "stok/scene/transform.hpp"

STOK_DECLARE_LOG_CATEGORY(Editor)

namespace stok::editor {

EditorScene::EditorScene(Renderer &renderer, Vfs &vfs) : assets_(renderer, vfs), browser_(renderer, vfs, assets_, editing_), runtime_(world_, assets_) {
    registerBuiltinComponents(types_);
    runtime_.install();
}

bool EditorScene::load(const std::filesystem::path &sceneFile, std::string *error) {
    STOK_PROFILE_ZONE("editor scene load");
    if (!loadSceneFromFile(world_, types_, sceneFile, {}, nullptr, error)) {
        return false;
    }
    updateTransforms(world_);
    runtime_.resolveModels();
    assets_.finishLoading(); // the first picture of a project should have its meshes, not the fallback cubes
    for (auto [entity, camera, transform] : world_.registry().view<CameraComponent, WorldTransform>().each()) {
        if (camera.active) {
            Camera pose;
            pose.position = glm::vec3(transform.world[3]);
            pose.target = pose.position + glm::normalize(glm::vec3(transform.world * glm::vec4(0.0f, 0.0f, -1.0f, 0.0f)));
            pose.fovY = camera.fovY;
            sceneCamera_ = pose;
            break;
        }
    }
    STOK_LOG_INFO(Editor, "loaded scene {} ({} entities)", sceneFile.string(), entityCount());
    return true;
}

void EditorScene::update(double deltaSeconds, float aspect) {
    STOK_PROFILE_ZONE("editor scene update");
    assets_.update();
    runtime_.setAspect(aspect);
    updateTransforms(world_);
    world_.runFrame(deltaSeconds, 1.0);
}

int64_t EditorScene::entityCount() const { return world_.stats().entities; }

void EditorScene::publishStats(FrameStats &stats) const {
    world_.publishStats(stats);
    assets_.publishStats(stats);
    runtime_.publishStats(stats);
    editing_.publishStats(stats);
    tools_.publishStats(stats);
    browser_.publishStats(stats);
    stats.setCounter("editor.inspector.widgets", panels_.inspectorWidgets());
}

} // namespace stok::editor
