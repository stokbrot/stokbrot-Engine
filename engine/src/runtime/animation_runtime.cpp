#include "stok/runtime/animation_runtime.hpp"

#include "stok/anim/animator.hpp"
#include "stok/core/frame_stats.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/physics/physics_world.hpp"
#include "stok/runtime/model_animation.hpp"
#include "stok/runtime/ragdoll_builder.hpp"
#include "stok/scene/components.hpp"

#include <nlohmann/json.hpp>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <format>

STOK_DEFINE_LOG_CATEGORY(AnimGlue, "anim.runtime")
STOK_DEFINE_LOG_CATEGORY(RagdollGlue, "anim.ragdoll")

namespace stok {

namespace {

using nlohmann::json;

// The runtime side of an Animator component. Lives in the registry next to it.
struct AnimBinding {
    Guid model;
    ModelRef ref;
    std::shared_ptr<const ModelData> skin; // what the animator was built from: a reloaded model has another pointer
    std::string controller;
    std::unique_ptr<Animator> animator;
    AnimatorStats last;
    bool failed = false; // warned once; retried when the model or controller name changes
    bool primed = false; // the first update gives the pose at t = 0
    FootIKState footState;
    std::vector<JointTransform> ikPose; // the animated pose with IK on top; the animator's own stays clean
    bool ikWarned = false;
};

bool parseCompare(const std::string &text, AnimCompare *out) {
    static const std::pair<const char *, AnimCompare> table[] = {
        {"greater", AnimCompare::Greater},     {"less", AnimCompare::Less},   {"greaterEqual", AnimCompare::GreaterEqual},
        {"lessEqual", AnimCompare::LessEqual}, {"equal", AnimCompare::Equal}, {"notEqual", AnimCompare::NotEqual},
        {"isTrue", AnimCompare::IsTrue},       {"isFalse", AnimCompare::IsFalse}, {"triggered", AnimCompare::Triggered}};
    for (const auto &[name, value] : table) {
        if (text == name) {
            *out = value;
            return true;
        }
    }
    return false;
}

// Fills `desc` and `events` from a controller file.
bool parseController(const json &root, AnimatorDesc *desc, ClipEvents *events, std::string *error) {
    try {
        if (root.contains("parameters")) {
            for (const json &p : root.at("parameters")) {
                AnimParamDesc param;
                param.name = p.at("name").get<std::string>();
                const std::string type = p.value("type", std::string("float"));
                param.type = type == "bool" ? AnimParamType::Bool : type == "trigger" ? AnimParamType::Trigger : AnimParamType::Float;
                param.defaultValue = p.value("default", 0.0f);
                desc->parameters.push_back(std::move(param));
            }
        }
        for (const json &l : root.at("layers")) {
            AnimLayerDesc layer;
            layer.name = l.value("name", std::string("layer"));
            layer.mode = l.value("mode", std::string("override")) == "additive" ? AnimLayerMode::Additive : AnimLayerMode::Override;
            layer.weight = l.value("weight", 1.0f);
            layer.maskRoot = l.value("maskRoot", std::string());
            layer.initialState = l.value("initial", std::string());
            for (const json &s : l.at("states")) {
                AnimStateDesc state;
                state.name = s.at("name").get<std::string>();
                state.clip = s.value("clip", std::string());
                if (s.contains("blend")) {
                    const json &b = s.at("blend");
                    state.blend.paramX = b.at("x").get<std::string>();
                    state.blend.paramY = b.value("y", std::string());
                    for (const json &sample : b.at("samples")) {
                        state.blend.samples.push_back({sample.at("clip").get<std::string>(), sample.value("x", 0.0f), sample.value("y", 0.0f)});
                    }
                } else if (state.clip.empty()) {
                    *error = std::format("state '{}' has neither a clip nor a blend", state.name);
                    return false;
                }
                state.speed = s.value("speed", 1.0f);
                state.loop = s.value("loop", true);
                state.rootMotion = s.value("rootMotion", false);
                layer.states.push_back(std::move(state));
            }
            if (l.contains("transitions")) {
                for (const json &t : l.at("transitions")) {
                    AnimTransitionDesc transition;
                    transition.from = t.value("from", std::string());
                    transition.to = t.at("to").get<std::string>();
                    transition.duration = t.value("duration", 0.2f);
                    transition.exitTime = t.value("exitTime", -1.0f);
                    if (t.contains("conditions")) {
                        for (const json &c : t.at("conditions")) {
                            AnimCondition condition;
                            condition.parameter = c.at("parameter").get<std::string>();
                            const std::string compare = c.value("compare", std::string("greater"));
                            if (!parseCompare(compare, &condition.compare)) {
                                *error = std::format("unknown compare '{}'", compare);
                                return false;
                            }
                            condition.value = c.value("value", 0.0f);
                            transition.conditions.push_back(std::move(condition));
                        }
                    }
                    layer.transitions.push_back(std::move(transition));
                }
            }
            desc->layers.push_back(std::move(layer));
        }
        if (root.contains("events")) {
            for (const json &e : root.at("events")) {
                (*events)[e.at("clip").get<std::string>()].push_back({e.at("time").get<float>(), e.at("name").get<std::string>()});
            }
        }
    } catch (const json::exception &e) {
        *error = e.what();
        return false;
    }
    return true;
}

// Task 13.3b: the animator's root move of this update, from the entity's frame into the world. A character controller walks it later
// (PlayerRuntime::move reads `pending`); anything else is moved here. Game code with customMovement reads `delta` itself.
bool applyRootMotion(entt::registry &reg, entt::entity entity, const Animator &animator) {
    Transform *transform = reg.try_get<Transform>(entity);
    if (transform == nullptr) {
        return false;
    }
    RootMotion &root = reg.get_or_emplace<RootMotion>(entity);
    root.delta = transform->rotation * (animator.rootMotionTranslation() * transform->scale);
    root.yaw = animator.rootMotionYaw();
    root.delta.y = 0.0f;
    if (const CharacterController *controller = reg.try_get<CharacterController>(entity)) {
        if (!controller->customMovement) {
            root.pending += root.delta;
        }
    } else {
        transform->position += root.delta;
    }
    transform->rotation = glm::angleAxis(root.yaw, glm::vec3(0.0f, 1.0f, 0.0f)) * transform->rotation;
    return true;
}

// Task 13.3c: IKTarget and FootIK on a copy of the animator's pose. Returns the number of solves; fills binding.ikPose when it did anything.
int64_t applyIk(entt::registry &reg, entt::entity entity, AnimBinding &binding, const GroundProbe &probe, float dt) {
    const IKTarget *target = reg.try_get<IKTarget>(entity);
    const FootIK *foot = reg.try_get<FootIK>(entity);
    const WorldTransform *world = reg.try_get<WorldTransform>(entity);
    if ((target == nullptr && foot == nullptr) || world == nullptr) {
        return 0;
    }
    const Skeleton &skeleton = binding.animator->skeleton();
    const std::span<const JointTransform> animated = binding.animator->pose();
    binding.ikPose.assign(animated.begin(), animated.end());
    const std::span<JointTransform> pose(binding.ikPose);
    const glm::mat4 worldToModel = glm::inverse(world->world);
    auto joint = [&](const std::string &name, size_t *out) {
        const auto index = skeleton.jointIndex(name);
        if (!index) {
            if (!binding.ikWarned) {
                STOK_LOG_WARN(AnimGlue, "entity {}: IK joint '{}' is not in the skeleton", static_cast<uint32_t>(entity), name);
                binding.ikWarned = true;
            }
            return false;
        }
        *out = *index;
        return true;
    };
    int64_t solves = 0;
    if (foot != nullptr && probe) {
        FootIKConfig config;
        config.weight = foot->weight;
        config.rayUp = foot->rayUp;
        config.maxDrop = foot->maxDrop;
        config.maxRaise = foot->maxRaise;
        config.smooth = foot->smooth;
        config.alignFeet = foot->alignFeet;
        if (joint(foot->pelvis, &config.pelvis) && joint(foot->leftHip, &config.legs[0][0]) && joint(foot->leftKnee, &config.legs[0][1]) &&
            joint(foot->leftAnkle, &config.legs[0][2]) && joint(foot->rightHip, &config.legs[1][0]) && joint(foot->rightKnee, &config.legs[1][1]) &&
            joint(foot->rightAnkle, &config.legs[1][2])) {
            solves += applyFootIK(skeleton, pose, config, binding.footState, world->world, probe, dt);
        }
    }
    if (target != nullptr && target->weight > 0.0f) {
        size_t root = 0;
        size_t mid = 0;
        size_t end = 0;
        const glm::vec3 position = glm::vec3(worldToModel * glm::vec4(target->position, 1.0f));
        if (joint(target->root, &root) && joint(target->end, &end)) {
            if (target->mid.empty()) {
                std::vector<size_t> chain; // end up to root, then turned around: parent first
                for (int32_t j = static_cast<int32_t>(end); j >= 0; j = skeleton.parent(static_cast<size_t>(j))) {
                    chain.push_back(static_cast<size_t>(j));
                    if (static_cast<size_t>(j) == root) {
                        break;
                    }
                }
                if (!chain.empty() && chain.back() == root) {
                    std::reverse(chain.begin(), chain.end());
                    solves += applyLookAt(skeleton, pose, chain, target->forward, position, target->weight) ? 1 : 0;
                }
            } else if (joint(target->mid, &mid)) {
                std::vector<glm::mat4> model(skeleton.jointCount());
                skeleton.localToModel(pose, model);
                const glm::vec3 pole = target->usePole ? glm::vec3(worldToModel * glm::vec4(target->pole, 1.0f)) : glm::vec3(model[mid][3]);
                solves += applyTwoBone(skeleton, pose, root, mid, end, position, pole, target->weight) ? 1 : 0;
            }
        }
    }
    return solves;
}

} // namespace

AnimationRuntime::AnimationRuntime(World &world, AssetManager &assets, Vfs &vfs) : world_(world), assets_(assets), vfs_(vfs) {}

// ---- ragdolls (Task 13.4)

struct RagdollState {
    PhysicsRagdollId id;
    RagdollBuild build;
    std::vector<PhysicsBodyId> bodies;
    std::vector<int32_t> bodyOfJoint; // -1 = the joint follows its parent
};

namespace {

glm::quat rotationOfMatrix(const glm::mat4 &m) {
    glm::mat3 r(m);
    for (int i = 0; i < 3; ++i) {
        const float len = glm::length(r[i]);
        r[i] = len > 1e-8f ? r[i] / len : r[i];
    }
    return glm::normalize(glm::quat_cast(r));
}

glm::vec3 scaleOfMatrix(const glm::mat4 &m) { return glm::vec3(glm::length(glm::vec3(m[0])), glm::length(glm::vec3(m[1])), glm::length(glm::vec3(m[2]))); }

// Position, rotation and scale blended separately (slerp for the rotation); t = 1 gives b.
glm::mat4 blendMatrix(const glm::mat4 &a, const glm::mat4 &b, float t) {
    const glm::vec3 position = glm::mix(glm::vec3(a[3]), glm::vec3(b[3]), t);
    const glm::quat rotation = glm::slerp(rotationOfMatrix(a), rotationOfMatrix(b), t);
    const glm::vec3 scale = glm::mix(scaleOfMatrix(a), scaleOfMatrix(b), t);
    return glm::translate(glm::mat4(1.0f), position) * glm::mat4_cast(rotation) * glm::scale(glm::mat4(1.0f), scale);
}

} // namespace

void AnimationRuntime::dropRagdoll(Entity entity) {
    const auto found = ragdolls_.find(entity);
    if (found == ragdolls_.end()) {
        return;
    }
    PhysicsWorld *physics = physics_ ? physics_() : nullptr;
    if (physics != nullptr) {
        physics->destroyRagdoll(found->second->id);
    }
    ragdolls_.erase(found);
}

bool AnimationRuntime::updateRagdoll(Entity entity, Ragdoll &component, Animator &animator, std::vector<glm::mat4> &skin, float dt) {
    STOK_PROFILE_ZONE("AnimationRuntime::ragdoll");
    entt::registry &reg = world_.registry();
    PhysicsWorld *physics = physics_ ? physics_() : nullptr;
    const WorldTransform *worldTransform = reg.try_get<WorldTransform>(entity);
    const Skeleton &skeleton = animator.skeleton();
    const size_t joints = skeleton.jointCount();
    std::vector<glm::mat4> animated(joints);
    if (worldTransform == nullptr || !skeleton.localToModel(animator.pose(), animated)) {
        return false;
    }
    const glm::mat4 &entityWorld = worldTransform->world;

    if (ragdolls_.find(entity) == ragdolls_.end()) {
        if (!component.requested) {
            component.active = false;
            return false;
        }
        component.requested = false;
        const uint32_t id = static_cast<uint32_t>(entt::to_integral(entity));
        std::string error;
        RagdollOverrides overrides;
        if (!component.config.empty()) {
            const auto text = vfs_.readText("project://ragdoll/" + component.config + ".ragdoll", &error);
            if (!text || !parseRagdollOverrides(*text, &overrides, &error)) {
                STOK_LOG_WARN(RagdollGlue, "entity {}: ragdoll config '{}': {}", id, component.config, error);
                ++stats_.ragdollsFailed;
                return false;
            }
        }
        auto state = std::make_shared<RagdollState>();
        if (physics == nullptr || !buildRagdoll(skeleton, animated, entityWorld, overrides, &state->build, &error)) {
            STOK_LOG_WARN(RagdollGlue, "entity {}: no ragdoll: {}", id, physics == nullptr ? std::string("no physics world") : error);
            ++stats_.ragdollsFailed;
            return false;
        }
        state->build.desc.userData = id;
        state->id = physics->createRagdoll(state->build.desc, &error);
        if (!state->id.valid()) {
            STOK_LOG_WARN(RagdollGlue, "entity {}: no ragdoll: {}", id, error);
            ++stats_.ragdollsFailed;
            return false;
        }
        state->bodies = physics->ragdollBodies(state->id);
        state->bodyOfJoint.assign(joints, -1);
        for (size_t b = 0; b < state->build.jointOfBody.size(); ++b) {
            state->bodyOfJoint[state->build.jointOfBody[b]] = static_cast<int32_t>(b);
        }
        if (glm::dot(component.impulse, component.impulse) > 0.0f) {
            physics->addRagdollImpulse(state->id, component.impulse);
        }
        component.impulse = glm::vec3(0.0f);
        component.active = true;
        component.blend = 1.0f;
        ragdolls_[entity] = std::move(state);
        ++stats_.ragdollsCreated;
        STOK_LOG_INFO(RagdollGlue, "entity {}: ragdoll with {} bodies", id, ragdolls_[entity]->bodies.size());
    }

    RagdollState &state = *ragdolls_[entity];
    if (physics == nullptr || !physics->ragdollAlive(state.id)) {
        ragdolls_.erase(entity);
        component.active = false;
        return false;
    }
    if (component.endRequested) {
        component.blend -= dt / std::max(component.blendTime, 1e-3f);
        if (component.blend <= 0.0f) {
            dropRagdoll(entity);
            component.active = false;
            component.endRequested = false;
            component.blend = 0.0f;
            return false;
        }
    }

    // drive the joints towards the animated pose: each body's target is the animated joint rotation turned back by the rest offset
    const glm::quat entityRotation = rotationOfMatrix(entityWorld);
    std::vector<glm::quat> targets(state.bodies.size());
    for (size_t b = 0; b < targets.size(); ++b) {
        targets[b] = entityRotation * rotationOfMatrix(animated[state.build.jointOfBody[b]]) * glm::conjugate(state.build.restOffset[b]);
    }
    physics->driveRagdoll(state.id, std::clamp(component.drive, 0.0f, 1.0f), targets);

    // the simulated pose in the world: joints with a body follow it, the others hang on their parent with the animated local transform
    const glm::vec3 entityScale = scaleOfMatrix(entityWorld);
    const glm::mat4 worldToModel = glm::inverse(entityWorld);
    const std::span<const JointTransform> local = animator.pose();
    std::vector<glm::mat4> world(joints);
    const float blend = std::clamp(component.blend, 0.0f, 1.0f);
    for (size_t j = 0; j < joints; ++j) {
        const int32_t b = state.bodyOfJoint[j];
        if (b >= 0) {
            const size_t body = static_cast<size_t>(b);
            const glm::vec3 position = physics->position(state.bodies[body]);
            const glm::quat rotation = physics->rotation(state.bodies[body]);
            const glm::vec3 joint = position + rotation * state.build.jointInBody[body];
            world[j] = glm::translate(glm::mat4(1.0f), joint) * glm::mat4_cast(rotation * state.build.restOffset[body]) * glm::scale(glm::mat4(1.0f), local[j].scale * entityScale);
        } else {
            const int32_t parent = skeleton.parent(j);
            world[j] = (parent >= 0 ? world[static_cast<size_t>(parent)] : entityWorld) * toMatrix(local[j]);
        }
    }
    const std::span<const glm::mat4> inverseBind = skeleton.inverseBind();
    for (size_t j = 0; j < joints; ++j) {
        glm::mat4 model = worldToModel * world[j];
        if (blend < 1.0f) {
            model = blendMatrix(animated[j], model, blend);
        }
        skin[j] = model * inverseBind[j];
    }
    ++stats_.ragdollPoses;
    return true;
}

AnimationRuntime::~AnimationRuntime() {
    while (!ragdolls_.empty()) {
        dropRagdoll(ragdolls_.begin()->first);
    }
    world_.registry().clear<AnimBinding>();
    world_.registry().clear<SkinPose>();
}

void AnimationRuntime::install() {
    if (installed_) {
        return;
    }
    installed_ = true;
    world_.addSystem(Stage::Presentation, "animate", [this](World &, const StageContext &context) { update(context.dt); });
}

Animator *AnimationRuntime::animatorOf(Entity entity) {
    AnimBinding *binding = world_.registry().valid(entity) ? world_.registry().try_get<AnimBinding>(entity) : nullptr;
    return binding ? binding->animator.get() : nullptr;
}

void AnimationRuntime::update(double dt) {
    STOK_PROFILE_ZONE("AnimationRuntime::update");
    entt::registry &reg = world_.registry();

    // 1. bind: an Animator next to a MeshRenderer, a (new) model or controller
    std::vector<Entity> todo;
    for (auto [entity, animator, renderer] : reg.view<AnimatorComponent, MeshRenderer>().each()) {
        const AnimBinding *binding = reg.try_get<AnimBinding>(entity);
        if (!binding || binding->model != renderer.model || binding->controller != animator.controller ||
            (!binding->failed && binding->ref.skinModel() != binding->skin)) {
            todo.push_back(entity);
        }
    }
    for (const Entity entity : todo) {
        const MeshRenderer &renderer = reg.get<MeshRenderer>(entity);
        const AnimatorComponent &component = reg.get<AnimatorComponent>(entity);
        AnimBinding fresh;
        fresh.model = renderer.model;
        fresh.controller = component.controller;
        fresh.ref = assets_.loadModel(renderer.model);
        fresh.skin = fresh.ref.skinModel();
        const AnimBinding *old = reg.try_get<AnimBinding>(entity);
        if (!fresh.skin) {
            // not Ready yet (keep waiting), or Ready without a skin (a mistake of the scene: warn once)
            if (fresh.ref.state() == AssetState::Ready || fresh.ref.state() == AssetState::Failed) {
                if (!old || old->model != fresh.model || !old->failed) {
                    STOK_LOG_WARN(AnimGlue, "entity {}: the model {} has no skin, the Animator does nothing", static_cast<uint32_t>(entity),
                                  renderer.model.toString());
                    ++stats_.failed;
                }
                fresh.failed = true;
            }
            reg.emplace_or_replace<AnimBinding>(entity, std::move(fresh));
            reg.remove<SkinPose>(entity);
            continue;
        }
        std::string error;
        AnimatorDesc desc;
        ClipEvents events;
        bool ok = true;
        if (!component.controller.empty()) {
            const std::string path = "project://anim/" + component.controller + ".json";
            const auto text = vfs_.readText(path, &error);
            json root;
            if (text) {
                root = json::parse(text->begin(), text->end(), nullptr, false);
            }
            ok = text && root.is_object();
            if (text && !root.is_object()) {
                error = "not a JSON object";
            }
            if (ok) {
                ok = parseController(root, &desc, &events, &error);
            }
            if (!ok) {
                error = path + ": " + error;
            }
        }
        std::shared_ptr<const Skeleton> skeleton = ok ? makeSkeleton(*fresh.skin, &error) : nullptr;
        std::vector<std::shared_ptr<const AnimationClip>> clips;
        if (skeleton && !makeClips(*fresh.skin, *skeleton, &clips, &error, &events)) {
            skeleton.reset();
        }
        if (skeleton && component.controller.empty()) {
            const std::string clipName = !component.clip.empty() ? component.clip : (clips.empty() ? std::string() : clips.front()->name());
            if (clipName.empty()) {
                error = "the model has no clip";
                skeleton.reset();
            } else {
                AnimLayerDesc layer;
                layer.name = "base";
                layer.states.push_back({.name = "play", .clip = clipName});
                layer.initialState = "play";
                desc.layers.push_back(std::move(layer));
            }
        }
        if (skeleton) {
            fresh.animator = Animator::create(skeleton, clips, desc, &error);
        }
        if (!fresh.animator) {
            STOK_LOG_WARN(AnimGlue, "entity {}: no animator: {}", static_cast<uint32_t>(entity), error);
            ++stats_.failed;
            fresh.failed = true;
        } else {
            ++stats_.created;
        }
        reg.emplace_or_replace<AnimBinding>(entity, std::move(fresh));
    }

    // 2. a binding without its Animator or MeshRenderer goes, with its pose
    std::vector<Entity> orphans;
    for (const Entity entity : reg.view<AnimBinding>()) {
        if (!reg.all_of<AnimatorComponent, MeshRenderer>(entity)) {
            orphans.push_back(entity);
        }
    }
    for (const Entity entity : orphans) {
        reg.remove<AnimBinding>(entity);
        reg.remove<SkinPose>(entity);
        reg.remove<AnimatorInput>(entity);
        reg.remove<RootMotion>(entity);
    }

    // a ragdoll whose entity, Animator or Ragdoll component is gone loses its bodies
    {
        std::vector<Entity> gone;
        for (const auto &entry : ragdolls_) {
            if (!reg.valid(entry.first) || !reg.all_of<Ragdoll, AnimBinding>(entry.first)) {
                gone.push_back(entry.first);
            }
        }
        for (const Entity entity : gone) {
            if (reg.valid(entity)) {
                if (Ragdoll *component = reg.try_get<Ragdoll>(entity)) {
                    component->active = false;
                }
            }
            dropRagdoll(entity);
        }
    }

    // 3. update
    stats_.animators = 0;
    for (auto [entity, component, binding] : reg.view<AnimatorComponent, AnimBinding>().each()) {
        if (!binding.animator) {
            continue;
        }
        ++stats_.animators;
        Animator &animator = *binding.animator;
        if (AnimatorInput *input = reg.try_get<AnimatorInput>(entity)) {
            for (const auto &[name, value] : input->values) {
                if (animator.setFloat(name, value) || animator.setBool(name, value != 0.0f)) {
                    ++stats_.inputsApplied;
                } else {
                    ++stats_.inputsRejected;
                    STOK_LOG_WARN(AnimGlue, "entity {}: no float or bool parameter '{}'", static_cast<uint32_t>(entity), name);
                }
            }
            for (const std::string &name : input->triggers) {
                if (animator.trigger(name)) {
                    ++stats_.inputsApplied;
                } else {
                    ++stats_.inputsRejected;
                    STOK_LOG_WARN(AnimGlue, "entity {}: no trigger '{}'", static_cast<uint32_t>(entity), name);
                }
            }
            input->values.clear();
            input->triggers.clear();
        }
        // the very first update only builds the pose at t = 0
        const float step = binding.primed ? std::clamp(static_cast<float>(dt) * component.speed, 0.0f, 1.0f) : 1e-6f;
        binding.primed = true;
        if (step > 0.0f) {
            animator.update(step);
        }
        Ragdoll *ragdoll = reg.try_get<Ragdoll>(entity);
        if (animator.usesRootMotion() && !(ragdoll != nullptr && ragdoll->active)) {
            stats_.rootApplied += applyRootMotion(reg, entity, animator) ? 1 : 0;
        }
        SkinPose &pose = reg.get_or_emplace<SkinPose>(entity);
        const size_t joints = animator.pose().size();
        if (!pose.matrices || pose.matrices->size() != joints) {
            pose.matrices = std::make_shared<std::vector<glm::mat4>>(joints);
        }
        const int64_t ik = ragdoll != nullptr && updateRagdoll(entity, *ragdoll, animator, *pose.matrices, static_cast<float>(dt))
                               ? -1
                               : applyIk(reg, entity, binding, groundProbe_, static_cast<float>(dt));
        if (ik < 0) {
            // the skin came from the ragdoll
        } else if (ik > 0) {
            stats_.ikSolves += ik;
            animator.skeleton().skinMatrices(binding.ikPose, *pose.matrices);
        } else {
            animator.skinMatrices(*pose.matrices);
        }
        const AnimatorStats &now = animator.stats();
        stats_.updates += now.updates - binding.last.updates;
        stats_.clipSamples += now.clipSamples - binding.last.clipSamples;
        stats_.jointsEvaluated += now.jointsEvaluated - binding.last.jointsEvaluated;
        stats_.transitions += now.transitions - binding.last.transitions;
        stats_.blendSpaces += now.blendSpaceEvals - binding.last.blendSpaceEvals;
        stats_.rootMotion += now.rootMotionSegments - binding.last.rootMotionSegments;
        binding.last = now;
        for (const AnimFiredEvent &fired : animator.events()) {
            ++stats_.eventsPublished;
            world_.events().publish(AnimationEventFired{entity, fired.name, fired.clip});
        }
    }
}

void AnimationRuntime::publishStats(FrameStats &out) const {
    out.setCounter("anim.updates", stats_.updates);
    out.setCounter("anim.clipSamples", stats_.clipSamples);
    out.setCounter("anim.jointsEvaluated", stats_.jointsEvaluated);
    out.setCounter("anim.events", stats_.eventsPublished);
    out.setCounter("anim.transitions", stats_.transitions);
    out.setCounter("anim.blendspaces", stats_.blendSpaces);
    out.setCounter("anim.rootmotion", stats_.rootMotion);
    out.setCounter("anim.ik.solves", stats_.ikSolves);
    out.setCounter("anim.ragdoll.active", static_cast<int64_t>(ragdolls_.size()));
    out.setCounter("anim.ragdoll.created", stats_.ragdollsCreated);
    out.setCounter("anim.ragdoll.failed", stats_.ragdollsFailed);
    out.setCounter("anim.ragdoll.poses", stats_.ragdollPoses);
    out.setCounter("anim.runtime.rootApplied", stats_.rootApplied);
    out.setCounter("anim.runtime.animators", stats_.animators);
    out.setCounter("anim.runtime.created", stats_.created);
    out.setCounter("anim.runtime.failed", stats_.failed);
    out.setCounter("anim.runtime.inputsApplied", stats_.inputsApplied);
    out.setCounter("anim.runtime.inputsRejected", stats_.inputsRejected);
}

} // namespace stok
