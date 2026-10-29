#include "stok/runtime/player_runtime.hpp"

#include "stok/core/frame_stats.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/scene/transform.hpp"

#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

STOK_DEFINE_LOG_CATEGORY(Player, "player")

namespace stok {

namespace {

uint32_t idOf(Entity entity) {
    return static_cast<uint32_t>(entt::to_integral(entity));
}

float yawOf(const glm::quat &rotation) {
    const glm::vec3 forward = rotation * glm::vec3(0.0f, 0.0f, -1.0f);
    return std::atan2(-forward.x, -forward.z);
}

// The entity a rig follows: the one named `follow`, else the first playerControlled CharacterController, else the first CharacterController
// (enemies are characters too, Task 9.9: they must not steal the camera).
Entity followedEntity(entt::registry &registry, const PlayerCamera &rig) {
    if (!rig.follow.empty()) {
        for (auto [entity, name] : registry.view<Name>().each()) {
            if (name.value == rig.follow && registry.all_of<CharacterController>(entity)) {
                return entity;
            }
        }
        return entt::null;
    }
    const auto view = registry.view<CharacterController>();
    for (auto [entity, controller] : view.each()) {
        if (controller.playerControlled) {
            return entity;
        }
    }
    return view.empty() ? Entity(entt::null) : *view.begin();
}

CVarValidator range(double low, double high) {
    return [low, high](const CVarValue &value) -> std::string {
        const double v = std::get<double>(value);
        return (v >= low && v <= high) ? std::string() : "must be between " + std::to_string(low) + " and " + std::to_string(high);
    };
}

} // namespace

void registerPlayerCVars(CVarRegistry &registry) {
    if (registry.exists("input.mouse_sensitivity")) {
        return;
    }
    registry.add<double>("input.mouse_sensitivity", 1.0, "Mouse look multiplier on the input map's Look scale (Task 9.2)", CVAR_SAVED,
                         range(0.01, 20.0));
    registry.add<bool>("input.invert_y", false, "Moving the mouse up looks down (Task 9.2)", CVAR_SAVED);
    registry.add<double>("camera.fov", 75.0, "Vertical field of view of the player camera in degrees; the view model keeps its own (Task 9.2)",
                         CVAR_SAVED, range(30.0, 130.0));
}

PlayerSettings readPlayerSettings(const CVarRegistry &registry) {
    PlayerSettings settings;
    settings.mouseSensitivity = static_cast<float>(std::get<double>(registry.info("input.mouse_sensitivity")->value));
    settings.invertY = std::get<bool>(registry.info("input.invert_y")->value);
    settings.fovDegrees = static_cast<float>(std::get<double>(registry.info("camera.fov")->value));
    return settings;
}

PlayerRuntime::PlayerRuntime(World &world, PhysicsRuntime &physics) : world_(world), physics_(physics) {
    destroyed_ = world.events().subscribe<EntityDestroyed>([this](const EntityDestroyed &event) { destroyCharacter(event.entity); });
}

PlayerRuntime::~PlayerRuntime() {
    destroyed_.reset();
}

void PlayerRuntime::install() {
    if (installed_) {
        return;
    }
    installed_ = true;
    world_.addSystem(Stage::PreSimulation, "player_create", [this](World &, const StageContext &) { createCharacters(); });
    world_.addSystem(Stage::Physics, "player_move", [this](World &, const StageContext &context) { move(context.dt); });
    world_.addSystem(Stage::Presentation, "player_camera", [this](World &, const StageContext &context) { updateCamera(context.dt); });
}

bool PlayerRuntime::hasRig() const {
    return !world_.registry().view<PlayerCamera>().empty();
}

void PlayerRuntime::destroyCharacter(Entity entity) {
    const auto it = characters_.find(idOf(entity));
    if (it == characters_.end()) {
        return;
    }
    if (PhysicsWorld *physics = physics_.physics()) {
        physics->destroyCharacter(it->second);
    }
    characters_.erase(it);
    velocities_.erase(idOf(entity));
    ++stats_.charactersDestroyed;
}

PhysicsBodyId PlayerRuntime::characterBodyOf(Entity entity) const {
    PhysicsWorld *physics = physics_.physics();
    const auto it = characters_.find(idOf(entity));
    return physics && it != characters_.end() ? physics->characterBody(it->second) : PhysicsBodyId{};
}

bool PlayerRuntime::setCharacterVelocity(Entity entity, const glm::vec3 &velocity) {
    const auto it = characters_.find(idOf(entity));
    if (it == characters_.end() || !it->second.valid() || !std::isfinite(velocity.x + velocity.y + velocity.z)) {
        return false;
    }
    velocities_[idOf(entity)] = velocity;
    return true;
}

std::optional<PhysicsCharacterState> PlayerRuntime::characterStateOf(Entity entity) const {
    PhysicsWorld *physics = physics_.physics();
    const auto it = characters_.find(idOf(entity));
    if (!physics || it == characters_.end() || !it->second.valid()) {
        return std::nullopt;
    }
    return physics->characterState(it->second);
}

bool PlayerRuntime::teleportCharacter(Entity entity, const glm::vec3 &feet) {
    PhysicsWorld *physics = physics_.physics();
    const auto it = characters_.find(idOf(entity));
    if (!physics || it == characters_.end() || !it->second.valid() || !physics->teleportCharacter(it->second, feet)) {
        return false;
    }
    velocities_[idOf(entity)] = glm::vec3(0.0f);
    if (Transform *transform = world_.registry().try_get<Transform>(entity)) {
        transform->position = feet;
    }
    return true;
}

void PlayerRuntime::createCharacters() {
    PhysicsWorld *physics = physics_.physics();
    if (!physics) {
        return;
    }
    STOK_PROFILE_ZONE("PlayerRuntime::createCharacters");
    entt::registry &registry = world_.registry();
    std::vector<Entity> orphans;
    for (const auto &[id, character] : characters_) {
        const Entity entity = static_cast<Entity>(id);
        if (!registry.valid(entity) || !registry.all_of<CharacterController>(entity)) {
            orphans.push_back(entity);
        }
    }
    for (const Entity entity : orphans) {
        destroyCharacter(entity);
    }
    for (auto [entity, controller] : registry.view<CharacterController>().each()) {
        if (characters_.contains(idOf(entity))) {
            continue;
        }
        const Transform *transform = registry.try_get<Transform>(entity);
        PhysicsCharacterDesc desc;
        desc.position = transform ? transform->position : glm::vec3(0.0f);
        desc.radius = controller.radius;
        desc.height = controller.height;
        desc.crouchHeight = controller.crouchHeight;
        desc.maxSlopeDegrees = controller.maxSlopeDegrees;
        desc.stepHeight = controller.stepHeight;
        desc.jumpHeight = controller.jumpHeight;
        desc.userData = idOf(entity);
        std::string error;
        const PhysicsCharacterId id = physics->createCharacter(desc, &error);
        if (!id.valid()) {
            STOK_LOG_ERROR(Player, "entity {}: no character: {}", idOf(entity), error);
        }
        characters_[idOf(entity)] = id; // an invalid id is kept so that a bad controller is not retried every tick
        if (id.valid()) {
            ++stats_.charactersCreated;
        }
    }
}

void PlayerRuntime::move(double dt) {
    PhysicsWorld *physics = physics_.physics();
    if (!physics) {
        return;
    }
    STOK_PROFILE_ZONE("PlayerRuntime::move");
    entt::registry &registry = world_.registry();
    const bool haveActions = actions_ && actions_->map().find("Move") != NO_ACTION;
    for (auto [entity, controller] : registry.view<CharacterController>().each()) {
        const auto it = characters_.find(idOf(entity));
        Transform *transform = registry.try_get<Transform>(entity);
        if (it == characters_.end() || !it->second.valid() || !transform) {
            continue;
        }
        PhysicsCharacterInput input;
        bool running = false;
        if (controller.customMovement) { // game code owns the velocity (decision 124)
            input.fullVelocity = true;
            input.velocity = velocities_[idOf(entity)];
            physics->updateCharacter(it->second, input, static_cast<float>(dt));
            ++stats_.customUpdates;
            if (const auto state = physics->characterState(it->second)) {
                velocities_[idOf(entity)] = state->velocity;
                transform->position = state->position;
            }
            continue;
        }
        if (controller.playerControlled && haveActions) {
            const StickValue wish = actions_->vec2("Move");
            const bool crouch = actions_->down("Crouch");
            running = !crouch && actions_->down("Run");
            const float speed = crouch ? controller.crouchSpeed : (running ? controller.runSpeed : controller.walkSpeed);
            const float yaw = rigBound_ ? rig_.yaw() : yawOf(transform->rotation);
            const glm::vec3 forward(-std::sin(yaw), 0.0f, -std::cos(yaw));
            const glm::vec3 right(std::cos(yaw), 0.0f, -std::sin(yaw));
            input.velocity = (forward * wish.y + right * wish.x) * speed;
            input.crouch = crouch;
            input.jump = actions_->tickPressed("Jump", tick_);
            stats_.jumps += input.jump ? 1 : 0;
            ++stats_.moveUpdates;
        }
        if (!controller.playerControlled) { // driven by the navigation (Task 9.9): the crowd wants a velocity
            if (const NavAgent *nav = registry.try_get<NavAgent>(entity)) {
                input.velocity = nav->velocity;
            }
        }
        if (RootMotion *root = registry.try_get<RootMotion>(entity)) { // an animation with rootMotion walks the character (Task 13.3b)
            if (dt > 0.0 && glm::dot(root->pending, root->pending) > 0.0f) {
                input.velocity.x = root->pending.x / static_cast<float>(dt);
                input.velocity.z = root->pending.z / static_cast<float>(dt);
                root->pending = glm::vec3(0.0f);
            }
        }
        if (controller.groundAcceleration > 0.0f || controller.airAcceleration > 0.0f || controller.friction > 0.0f) {
            // accelerate towards the wanted horizontal velocity instead of jumping to it
            glm::vec3 &current = velocities_[idOf(entity)];
            const auto previous = physics->characterState(it->second);
            const bool onGround = previous && previous->grounded();
            const glm::vec3 wanted(input.velocity.x, 0.0f, input.velocity.z);
            const bool wantsMove = glm::dot(wanted, wanted) > 1e-6f;
            const float rate = onGround ? (wantsMove ? controller.groundAcceleration : controller.friction) : controller.airAcceleration;
            if (rate > 0.0f) {
                const glm::vec3 delta = wanted - current;
                const float length = glm::length(delta);
                const float step = rate * static_cast<float>(dt);
                current = length <= step ? wanted : current + delta * (step / length);
            } else {
                current = wanted;
            }
            input.velocity = current;
        }
        physics->updateCharacter(it->second, input, static_cast<float>(dt));
        if (const auto state = physics->characterState(it->second)) {
            if (footstep_ && controller.playerControlled && state->grounded() && !state->crouched) {
                const glm::vec3 moved = state->position - transform->position;
                stepDistance_ += std::sqrt(moved.x * moved.x + moved.z * moved.z);
                const bool stepNow = stepDistance_ >= (running ? runStride_ : stride_);
                if (stepNow) {
                    stepDistance_ = 0.0f;
                    ++stats_.footsteps;
                }
                const std::string surface = stepNow ? physics->surfaceName(state->groundSurface) : std::string();
                if (stepNow) {
                    footstep_(surface, state->position, running);
                }
            }
            transform->position = state->position;
        }
    }
}

void PlayerRuntime::updateCamera(double dt) {
    PhysicsWorld *physics = physics_.physics();
    entt::registry &registry = world_.registry();
    const auto cameras = registry.view<PlayerCamera>();
    const Entity cameraEntity = cameras.empty() ? Entity(entt::null) : *cameras.begin();
    if (cameraEntity == entt::null || !physics) {
        return;
    }
    STOK_PROFILE_ZONE("PlayerRuntime::updateCamera");
    const PlayerCamera &config = registry.get<PlayerCamera>(cameraEntity);
    const Entity followed = followedEntity(registry, config);
    const auto character = followed == entt::null ? characters_.end() : characters_.find(idOf(followed));
    if (character == characters_.end() || !character->second.valid()) {
        return;
    }
    const auto state = physics->characterState(character->second);
    Transform *followedTransform = registry.try_get<Transform>(followed);
    Transform *cameraTransform = registry.try_get<Transform>(cameraEntity);
    if (!state || !followedTransform || !cameraTransform) {
        return;
    }
    if (!rigBound_) { // start looking where the character's entity faces
        rig_.setLook(yawOf(followedTransform->rotation), 0.0f);
        rigBound_ = true;
    }
    if (config.armLength != armLength_ || config.shoulderOffset != shoulderOffset_) {
        CameraRigConfig rigConfig = rig_.config();
        rigConfig.armLength = config.armLength;
        rigConfig.shoulderOffset = config.shoulderOffset;
        if (rig_.setConfig(rigConfig)) {
            armLength_ = config.armLength;
            shoulderOffset_ = config.shoulderOffset;
        }
    }
    rig_.setMode(config.mode == PlayerCameraMode::ThirdPerson ? CameraMode::ThirdPerson : CameraMode::FirstPerson);

    glm::vec2 look(0.0f);
    if (actions_ && actions_->map().find("Look") != NO_ACTION) {
        const StickValue raw = actions_->vec2("Look");
        look = {-raw.x * settings_.mouseSensitivity, (settings_.invertY ? raw.y : -raw.y) * settings_.mouseSensitivity};
    }
    CameraProbe probe;
    if (config.mode == PlayerCameraMode::ThirdPerson) {
        PhysicsQueryFilter filter;
        filter.ignore = physics->characterBody(character->second);
        if (const auto mask = physics->layerMask({"static", "dynamic"})) {
            filter.layerMask = *mask;
        }
        probe = physics->cameraProbe(filter);
    }
    const CameraRigPose &pose = rig_.update({state->position, std::max(state->height - 0.2f, 0.1f)}, look, static_cast<float>(dt), probe);
    cameraTransform->position = pose.position;
    cameraTransform->rotation = pose.orientation;
    followedTransform->rotation = glm::angleAxis(rig_.yaw(), glm::vec3(0.0f, 1.0f, 0.0f));
    if (CameraComponent *camera = registry.try_get<CameraComponent>(cameraEntity)) {
        camera->fovY = glm::radians(settings_.fovDegrees);
    }
    ++stats_.cameraUpdates;
}

void PlayerRuntime::publishStats(FrameStats &out) const {
    int64_t alive = 0;
    for (const auto &[id, character] : characters_) {
        alive += character.valid() ? 1 : 0;
    }
    out.setCounter("player.characters", alive);
    out.setCounter("player.charactersCreated", stats_.charactersCreated);
    out.setCounter("player.charactersDestroyed", stats_.charactersDestroyed);
    out.setCounter("player.moveUpdates", stats_.moveUpdates);
    out.setCounter("player.jumps", stats_.jumps);
    out.setCounter("player.cameraUpdates", stats_.cameraUpdates);
    out.setCounter("player.footsteps", stats_.footsteps);
    out.setCounter("physics.characters.custom", stats_.customUpdates);
    rig_.reportStats(out);
}

} // namespace stok
