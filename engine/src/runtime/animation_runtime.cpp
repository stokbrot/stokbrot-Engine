#include "stok/runtime/animation_runtime.hpp"

#include "stok/anim/animator.hpp"
#include "stok/core/frame_stats.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"
#include "stok/runtime/model_animation.hpp"
#include "stok/scene/components.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <format>

STOK_DEFINE_LOG_CATEGORY(AnimGlue, "anim.runtime")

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

} // namespace

AnimationRuntime::AnimationRuntime(World &world, AssetManager &assets, Vfs &vfs) : world_(world), assets_(assets), vfs_(vfs) {}

AnimationRuntime::~AnimationRuntime() {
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
        if (animator.usesRootMotion()) {
            stats_.rootApplied += applyRootMotion(reg, entity, animator) ? 1 : 0;
        }
        SkinPose &pose = reg.get_or_emplace<SkinPose>(entity);
        const size_t joints = animator.pose().size();
        if (!pose.matrices || pose.matrices->size() != joints) {
            pose.matrices = std::make_shared<std::vector<glm::mat4>>(joints);
        }
        animator.skinMatrices(*pose.matrices);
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
    out.setCounter("anim.runtime.rootApplied", stats_.rootApplied);
    out.setCounter("anim.runtime.animators", stats_.animators);
    out.setCounter("anim.runtime.created", stats_.created);
    out.setCounter("anim.runtime.failed", stats_.failed);
    out.setCounter("anim.runtime.inputsApplied", stats_.inputsApplied);
    out.setCounter("anim.runtime.inputsRejected", stats_.inputsRejected);
}

} // namespace stok
