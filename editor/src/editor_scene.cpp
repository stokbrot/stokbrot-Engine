#include "editor_scene.hpp"

#include "stok/core/frame_stats.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/core/vfs.hpp"
#include "stok/platform/input.hpp"
#include "stok/render/renderer.hpp"
#include "stok/scene/components.hpp"
#include "stok/scene/serialization.hpp"
#include "stok/scene/transform.hpp"

STOK_DECLARE_LOG_CATEGORY(Editor)

namespace stok::editor {

EditorScene::EditorScene(Renderer &renderer, Vfs &vfs)
    : assets_(renderer, vfs), browser_(renderer, vfs, assets_, editing_), materials_(renderer, vfs, assets_), runtime_(world_, assets_),
      vfs_(vfs), physics_(world_, gameplayPhysicsConfig()), nav_(world_), player_(world_, physics_),
      gameplay_(world_) {
    registerBuiltinComponents(types_);
    runtime_.install();
    // Task 13.1: the systems Play needs, in the order the player installs them (physics,
    // navigation, player, gameplay timers, then the module's)
    physics_.install();
    nav_.install();
    player_.install();
    gameplay_.registerSystems();
    game::attachGameplay(world_, &gameplay_);
    connectGameplay(gameplay_, &physics_, &player_, &nav_);
    connectGameplayPrefabs(gameplay_, world_, vfs_, [this] { return &types_; });
    triggers_ = forwardPhysicsTriggers(world_, gameplay_);
    gameplay_.setUiBackend(overlay_.backend());
    tools_.setPlayControls({[this] { return static_cast<int>(playState_); }, [this] { play(); },
                            [this] { pause(); }, [this] { stop(); }});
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
    assets_.finishLoading(); // the first picture of a project should have its meshes, not the
                             // fallback cubes
    for (auto [entity, camera, transform] :
         world_.registry().view<CameraComponent, WorldTransform>().each()) {
        if (camera.active) {
            Camera pose;
            pose.position = glm::vec3(transform.world[3]);
            pose.target =
                pose.position +
                glm::normalize(glm::vec3(transform.world * glm::vec4(0.0f, 0.0f, -1.0f, 0.0f)));
            pose.fovY = camera.fovY;
            sceneCamera_ = pose;
            break;
        }
    }
    STOK_LOG_INFO(Editor, "loaded scene {} ({} entities)", sceneFile.string(), entityCount());
    return true;
}

bool EditorScene::newScene(std::string *error) {
    STOK_PROFILE_ZONE("editor scene new");
    if (playState_ != PlayState::Stopped) {
        *error = "stop Play first";
        return false;
    }
    editing_.clearAll();
    savedRevision_ = editing_.revision();
    ++newScenes_;
    STOK_LOG_INFO(Editor, "new scene");
    return true;
}

bool EditorScene::openScene(const std::filesystem::path &sceneFile, std::string *error) {
    STOK_PROFILE_ZONE("editor scene open");
    if (playState_ != PlayState::Stopped) {
        *error = "stop Play first";
        return false;
    }
    const std::string before = saveSceneToString(world_, types_);
    const Guid selected = editing_.selectedId();
    editing_.clearAll();
    if (!load(sceneFile, error)) {
        editing_.restore(before, selected); // the old scene stays
        editing_.clearHistory();
        return false;
    }
    savedRevision_ = editing_.revision();
    ++opens_;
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

// The input map, the sounds and the audio mixer: made when Play is first pressed (a project that is
// only edited never opens a sound device).
void EditorScene::ensureGameServices() {
    if (gameServices_) {
        return;
    }
    gameServices_ = true;
    STOK_PROFILE_ZONE("editor game services");
    if (vfs_.exists("project://config/input.json")) {
        std::string error;
        const std::optional<std::string> text =
            vfs_.readText("project://config/input.json", &error);
        actionMap_ =
            text ? ActionMap::parse(*text, "project://config/input.json", &error) : std::nullopt;
        if (actionMap_) {
            actionState_.emplace(*actionMap_);
            player_.setActions(&*actionState_);
            gameplay_.setActions(&*actionState_);
        } else {
            STOK_LOG_ERROR(Editor, "play: input map: {}", error);
        }
    } else {
        STOK_LOG_INFO(Editor,
                      "play: the project has no config/input.json, so the game gets no input");
    }
    std::string error;
    audio_ = AudioRuntime::create(world_, vfs_, 1, &error);
    if (!audio_) {
        STOK_LOG_ERROR(Editor, "play: audio: {}", error);
        return;
    }
    if (!audio_->loadSounds("project://sounds/sounds.json", &error)) {
        STOK_LOG_ERROR(Editor, "play: sounds: {}", error);
    }
    audio_->install();
    if (audioDevice_ && !audio_->openDevice(&error)) {
        STOK_LOG_WARN(Editor, "play: no audio device, Play is silent: {}", error);
    }
    AudioRuntime *raw = audio_.get();
    player_.setFootsteps([raw](const std::string &surface, const glm::vec3 &feet,
                               bool) { raw->footstep(surface, feet); },
                         audio_->footstepStride(false), audio_->footstepStride(true));
    connectGameplayAudio(gameplay_, *audio_);
}

void EditorScene::update(double deltaSeconds, float aspect, InputState *input) {
    STOK_PROFILE_ZONE("editor scene update");
    assets_.update();
    runtime_.setAspect(aspect);
    updateTransforms(world_);
    double alpha = 1.0;
    if (playState_ == PlayState::Playing) {
        STOK_PROFILE_ZONE("play simulation");
        const FrameStep step = clock_.advance(static_cast<int64_t>(deltaSeconds * 1e9));
        InputState idle;
        if (actionState_) {
            actionState_->update(
                input ? *input : idle); // the actions of this frame (pressed() is frame-level)
        }
        for (int i = 0; i < step.ticks; ++i) {
            player_.setTickInput(input ? input->consumeForTick() : TickInput{});
            world_.runFixedTick(clock_.tickSeconds());
        }
        playTicks_ += step.ticks;
        playSeconds_ += static_cast<double>(step.deltaNanoseconds) * 1e-9;
        alpha = step.alpha;
    }
    world_.runFrame(deltaSeconds, alpha);
    if (playState_ == PlayState::Playing) { // decision 121: game::loadLevel runs between frames; Stop brings the edited scene back
        const auto onDisk = [&](const std::string &path) {
            std::string error;
            const std::optional<std::filesystem::path> real = vfs_.resolveToDisk(path, false, &error);
            std::error_code ec;
            return real && std::filesystem::exists(*real, ec) ? real : std::nullopt;
        };
        game::applyLevelRequest(world_, {.exists = [&](const std::string &path) { return onDisk(path).has_value(); },
                                         .load = [&](const std::string &path) {
                                             std::string error;
                                             const bool ok = load(*onDisk(path), &error);
                                             if (!ok) {
                                                 STOK_LOG_ERROR(Editor, "level {}: {}", path, error);
                                             }
                                             return ok;
                                         }});
    }
    playCamera_.reset();
    if (playState_ != PlayState::Stopped) {
        if (audio_ && !audio_->hasDevice() && playState_ == PlayState::Playing) {
            audio_->renderOffline(deltaSeconds); // headless: the stream follows the frame clock
        }
        updateTransforms(world_); // the rig moved the camera entity in Presentation
        for (auto [entity, camera, transform] :
             world_.registry().view<CameraComponent, WorldTransform>().each()) {
            if (camera.active) {
                Camera pose;
                pose.position = glm::vec3(transform.world[3]);
                pose.target =
                    pose.position +
                    glm::normalize(glm::vec3(transform.world * glm::vec4(0.0f, 0.0f, -1.0f, 0.0f)));
                pose.fovY = camera.fovY;
                playCamera_ = pose;
                break;
            }
        }
    }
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
        ensureGameServices();
        gameplay_.clearCallbacks(); // the module's handlers of an earlier Play are gone
        overlay_.clear();
        player_.resetRig();
        if (actionState_) {
            InputState idle;
            actionState_->update(idle);
        }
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
    gameplay_.clearCallbacks();
    overlay_.clear();
    playCamera_.reset();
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

int64_t EditorScene::entityCount() const {
    return world_.stats().entities;
}

void EditorScene::publishStats(FrameStats &stats) const {
    world_.publishStats(stats);
    assets_.publishStats(stats);
    runtime_.publishStats(stats);
    editing_.publishStats(stats);
    tools_.publishStats(stats);
    browser_.publishStats(stats);
    materials_.publishStats(stats);
    stats.setCounter("editor.inspector.widgets", panels_.inspectorWidgets());
    stats.setCounter("editor.scene.saves", saves_);
    stats.setCounter("editor.scene.dirty", dirty() ? 1 : 0);
    overlay_.publishStats(stats);
    stats.setCounter("editor.scene.new", newScenes_);
    stats.setCounter("editor.scene.opens", opens_);
    stats.setCounter("editor.play.state", static_cast<int64_t>(playState_));
    stats.setCounter("editor.play.starts", playStarts_);
    stats.setCounter("editor.play.stops", playStops_);
    stats.setCounter("editor.play.ticks", playTicks_);
    stats.setCounter("editor.play.stop_identical", stopIdentical_);
}

} // namespace stok::editor
