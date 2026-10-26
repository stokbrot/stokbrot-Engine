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
    tools_.setPlayControls({[this] { return static_cast<int>(playState_); }, [this] { play(); }, [this] { pause(); }, [this] { stop(); }});
}

bool EditorScene::useGameModule(GameModule &module, std::string *error) {
    return module.registerTypes(types_, error) && module.registerSystems(world_, error);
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

bool EditorScene::save(const std::filesystem::path &sceneFile, std::string *error) {
    STOK_PROFILE_ZONE("editor scene save");
    if (playState_ != PlayState::Stopped) {
        *error = "stop Play first: the world is the running simulation";
        return false;
    }
    if (!saveSceneToFile(world_, types_, sceneFile, error)) {
        return false;
    }
    ++saves_;
    savedRevision_ = editing_.revision();
    STOK_LOG_INFO(Editor, "saved scene {}", sceneFile.string());
    return true;
}

void EditorScene::update(double deltaSeconds, float aspect) {
    STOK_PROFILE_ZONE("editor scene update");
    assets_.update();
    runtime_.setAspect(aspect);
    updateTransforms(world_);
    double alpha = 1.0;
    if (playState_ == PlayState::Playing) {
        STOK_PROFILE_ZONE("play simulation");
        const FrameStep step = clock_.advance(static_cast<int64_t>(deltaSeconds * 1e9));
        for (int i = 0; i < step.ticks; ++i) {
            world_.runFixedTick(clock_.tickSeconds());
        }
        playTicks_ += step.ticks;
        playSeconds_ += static_cast<double>(step.deltaNanoseconds) * 1e-9;
        alpha = step.alpha;
    }
    world_.runFrame(deltaSeconds, alpha);
}

bool EditorScene::play() {
    if (playState_ == PlayState::Playing) {
        return true;
    }
    if (playState_ == PlayState::Stopped) {
        playSnapshot_ = saveSceneToString(world_, types_);
        playSelection_ = editing_.selectedId();
        clock_ = FrameClock();
        playSeconds_ = 0.0;
        editing_.setRecording(false);
        ++playStarts_;
        STOK_LOG_INFO(Editor, "play: scene stored ({} bytes)", playSnapshot_.size());
    }
    playState_ = PlayState::Playing;
    return true;
}

void EditorScene::pause() {
    if (playState_ == PlayState::Playing) {
        playState_ = PlayState::Paused;
    }
}

void EditorScene::stop() {
    if (playState_ == PlayState::Stopped) {
        return;
    }
    STOK_PROFILE_ZONE("play stop restore");
    editing_.restore(playSnapshot_, playSelection_);
    editing_.setRecording(true);
    updateTransforms(world_);
    stopIdentical_ = saveSceneToString(world_, types_) == playSnapshot_ ? 1 : 0;
    playSnapshot_.clear();
    playSeconds_ = 0.0;
    playState_ = PlayState::Stopped;
    ++playStops_;
    STOK_LOG_INFO(Editor, "play: stopped, scene restored ({} entities)", entityCount());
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
    stats.setCounter("editor.scene.saves", saves_);
    stats.setCounter("editor.scene.dirty", dirty() ? 1 : 0);
    stats.setCounter("editor.play.state", static_cast<int64_t>(playState_));
    stats.setCounter("editor.play.starts", playStarts_);
    stats.setCounter("editor.play.stops", playStops_);
    stats.setCounter("editor.play.ticks", playTicks_);
    stats.setCounter("editor.play.stop_identical", stopIdentical_);
}

} // namespace stok::editor
