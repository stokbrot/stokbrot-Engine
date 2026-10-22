#include "stok/anim/animator.hpp"

#include "stok/core/frame_stats.hpp"
#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"

#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <unordered_set>

namespace stok {

STOK_DECLARE_LOG_CATEGORY(AnimLog)

struct Animator::Impl {
    struct Param {
        std::string name;
        AnimParamType type = AnimParamType::Float;
        float value = 0.0f;
    };
    struct CondRt {
        size_t param = 0;
        AnimCompare compare = AnimCompare::Greater;
        float value = 0.0f;
    };
    struct StateRt {
        std::string name;
        const AnimationClip *clip = nullptr;
        float speed = 1.0f;
        bool loop = true;
    };
    struct TransRt {
        int from = -1; // -1 = any
        int to = 0;
        std::vector<CondRt> conditions;
        float duration = 0.0f;
        float exitTime = -1.0f;
    };
    struct Layer {
        std::string name;
        AnimLayerMode mode = AnimLayerMode::Override;
        float weight = 1.0f;
        AnimationMask mask;
        std::vector<StateRt> states;
        std::vector<TransRt> transitions;
        int current = 0;
        float time = 0.0f;
        bool includeStart = true; // the next advance of the current state reports events at its start time too
        int previous = -1;        // the state being faded out (when !frozen)
        float previousTime = 0.0f;
        bool previousIncludeStart = false;
        bool fading = false;
        bool frozen = false; // fade from `frozenPose` instead of a playing state
        float fade = 0.0f;
        float fadeSeconds = 0.0f;
        std::vector<JointTransform> frozenPose, pose, scratchB;
    };

    std::shared_ptr<const Skeleton> skeleton;
    std::vector<std::shared_ptr<const AnimationClip>> clips;
    std::vector<Param> params;
    std::vector<Layer> layers;
    std::vector<JointTransform> finalPose;
    std::vector<AnimFiredEvent> events;
    AnimatorStats stats;

    Param *findParam(std::string_view name) {
        for (Param &p : params) {
            if (p.name == name) {
                return &p;
            }
        }
        return nullptr;
    }
    const Param *findParam(std::string_view name) const { return const_cast<Impl *>(this)->findParam(name); }

    bool holds(const CondRt &c) const {
        const float v = params[c.param].value;
        switch (c.compare) {
        case AnimCompare::Greater: return v > c.value;
        case AnimCompare::Less: return v < c.value;
        case AnimCompare::GreaterEqual: return v >= c.value;
        case AnimCompare::LessEqual: return v <= c.value;
        case AnimCompare::Equal: return v == c.value;
        case AnimCompare::NotEqual: return v != c.value;
        case AnimCompare::IsTrue:
        case AnimCompare::Triggered: return v != 0.0f;
        case AnimCompare::IsFalse: return v == 0.0f;
        }
        return false;
    }

    void fire(const Layer &layer, const StateRt &state, float t0, float t1, bool includeStart) {
        state.clip->eventsBetween(t0, t1, includeStart, [&](const AnimationEvent &e) {
            events.push_back({e.name, layer.name, state.name, state.clip->name(), e.time});
            ++stats.eventsFired;
        });
    }

    // moves a playhead by dt * speed, reporting the events it passes; loops wrap, others hold the end
    void advance(const Layer &layer, const StateRt &state, float &time, bool &includeStart, float dt) {
        const float duration = state.clip->duration();
        float remaining = dt * state.speed;
        float t0 = time;
        bool first = includeStart;
        includeStart = false;
        if (!state.loop) {
            const float t1 = std::min(duration, t0 + remaining);
            fire(layer, state, t0, t1, first);
            time = t1;
            return;
        }
        for (int lap = 0; lap < 16; ++lap) {
            const float room = duration - t0;
            if (remaining < room) {
                fire(layer, state, t0, t0 + remaining, first);
                time = t0 + remaining;
                return;
            }
            fire(layer, state, t0, duration, first);
            remaining -= room;
            t0 = 0.0f;
            first = true; // an event at time 0 is passed again on every wrap
        }
        time = std::fmod(remaining, duration); // dt many laps long: the events of the extra laps are dropped
    }

    bool transitionAllowed(const Layer &layer, const TransRt &t) const {
        if (t.to == layer.current || (t.from >= 0 && t.from != layer.current)) {
            return false;
        }
        if (t.exitTime >= 0.0f) {
            const StateRt &s = layer.states[static_cast<size_t>(layer.current)];
            if (layer.time / s.clip->duration() < t.exitTime) {
                return false;
            }
        }
        return std::all_of(t.conditions.begin(), t.conditions.end(), [&](const CondRt &c) { return holds(c); });
    }

    void startTransition(Layer &layer, const TransRt &t) {
        ++stats.transitions;
        if (t.duration <= 0.0f) {
            layer.fading = false;
        } else if (layer.fading) { // interrupted: fade on from what is on screen now
            layer.frozenPose = layer.pose;
            layer.frozen = true;
            layer.previous = -1;
            layer.fading = true;
        } else {
            layer.previous = layer.current;
            layer.previousTime = layer.time;
            layer.previousIncludeStart = false;
            layer.frozen = false;
            layer.fading = true;
        }
        layer.fade = 0.0f;
        layer.fadeSeconds = t.duration;
        layer.current = t.to;
        layer.time = 0.0f;
        layer.includeStart = true;
    }

    void updateLayer(Layer &layer, float dt) {
        for (const TransRt &t : layer.transitions) {
            if (transitionAllowed(layer, t)) {
                startTransition(layer, t);
                break;
            }
        }
        advance(layer, layer.states[static_cast<size_t>(layer.current)], layer.time, layer.includeStart, dt);
        if (layer.fading) {
            if (!layer.frozen) {
                advance(layer, layer.states[static_cast<size_t>(layer.previous)], layer.previousTime, layer.previousIncludeStart, dt);
            }
            layer.fade += dt / layer.fadeSeconds;
            if (layer.fade >= 1.0f) {
                layer.fading = false;
                layer.frozen = false;
                layer.previous = -1;
            }
        }
        const StateRt &now = layer.states[static_cast<size_t>(layer.current)];
        now.clip->sample(*skeleton, layer.time, layer.pose);
        ++stats.clipSamples;
        if (layer.fading) {
            if (layer.frozen) {
                blendPoses(layer.frozenPose, layer.pose, std::min(layer.fade, 1.0f), layer.pose);
            } else {
                const StateRt &before = layer.states[static_cast<size_t>(layer.previous)];
                before.clip->sample(*skeleton, layer.previousTime, layer.scratchB);
                ++stats.clipSamples;
                blendPoses(layer.scratchB, layer.pose, std::min(layer.fade, 1.0f), layer.pose);
            }
        }
        stats.jointsEvaluated += static_cast<int64_t>(layer.pose.size());
    }

    void compose() {
        finalPose = layers.front().pose;
        for (size_t i = 1; i < layers.size(); ++i) {
            const Layer &layer = layers[i];
            applyLayer(*skeleton, finalPose, layer.pose, layer.mode, layer.weight, layer.mask);
        }
    }
};

Animator::Animator() = default;
Animator::~Animator() = default;

std::unique_ptr<Animator> Animator::create(std::shared_ptr<const Skeleton> skeleton, const std::vector<std::shared_ptr<const AnimationClip>> &clips, const AnimatorDesc &desc,
                                           std::string *error) {
    auto fail = [&](const std::string &message) -> std::unique_ptr<Animator> {
        if (error != nullptr) {
            *error = "animator: " + message;
        }
        return nullptr;
    };
    if (!skeleton) {
        return fail("no skeleton");
    }
    if (desc.layers.empty()) {
        return fail("needs at least one layer");
    }
    auto impl = std::make_unique<Impl>();
    impl->skeleton = std::move(skeleton);
    const size_t joints = impl->skeleton->jointCount();

    std::unordered_map<std::string, const AnimationClip *> clipByName;
    for (const auto &clip : clips) {
        if (!clip || clip->jointCount() != joints || !clipByName.emplace(clip->name(), clip.get()).second) {
            return fail("a clip is missing, built for another joint count or its name is used twice");
        }
        impl->clips.push_back(clip);
    }
    std::unordered_set<std::string> names;
    for (const AnimParamDesc &p : desc.parameters) {
        if (p.name.empty() || !names.insert(p.name).second || !std::isfinite(p.defaultValue)) {
            return fail("parameter \"" + p.name + "\" has an empty or duplicate name or a non-finite default");
        }
        impl->params.push_back({p.name, p.type, p.type == AnimParamType::Float ? p.defaultValue : (p.defaultValue != 0.0f ? 1.0f : 0.0f)});
    }
    names.clear();
    for (size_t li = 0; li < desc.layers.size(); ++li) {
        const AnimLayerDesc &ld = desc.layers[li];
        if (ld.name.empty() || !names.insert(ld.name).second) {
            return fail("layer " + std::to_string(li) + " has an empty or duplicate name");
        }
        if (li == 0 && (ld.mode != AnimLayerMode::Override || !ld.maskRoot.empty())) {
            return fail("layer 0 is the base: Override mode and no mask");
        }
        if (!std::isfinite(ld.weight) || ld.weight < 0.0f || ld.weight > 1.0f) {
            return fail("layer \"" + ld.name + "\": weight must be in [0, 1]");
        }
        if (ld.states.empty()) {
            return fail("layer \"" + ld.name + "\" has no states");
        }
        Impl::Layer layer;
        layer.name = ld.name;
        layer.mode = ld.mode;
        layer.weight = ld.weight;
        if (ld.maskRoot.empty()) {
            layer.mask = AnimationMask::all(*impl->skeleton);
        } else if (std::optional<AnimationMask> mask = AnimationMask::subtree(*impl->skeleton, ld.maskRoot)) {
            layer.mask = std::move(*mask);
        } else {
            return fail("layer \"" + ld.name + "\": unknown mask joint \"" + ld.maskRoot + "\"");
        }
        std::unordered_map<std::string, int> stateIndex;
        for (const AnimStateDesc &sd : ld.states) {
            const auto clip = clipByName.find(sd.clip);
            if (sd.name.empty() || stateIndex.count(sd.name) != 0 || clip == clipByName.end() || !std::isfinite(sd.speed) || sd.speed <= 0.0f) {
                return fail("layer \"" + ld.name + "\": state \"" + sd.name + "\" has an empty or duplicate name, an unknown clip \"" + sd.clip + "\" or a speed <= 0");
            }
            stateIndex[sd.name] = static_cast<int>(layer.states.size());
            layer.states.push_back({sd.name, clip->second, sd.speed, sd.loop});
        }
        const auto initial = stateIndex.find(ld.initialState.empty() ? ld.states.front().name : ld.initialState);
        if (initial == stateIndex.end()) {
            return fail("layer \"" + ld.name + "\": unknown initial state \"" + ld.initialState + "\"");
        }
        layer.current = initial->second;
        for (const AnimTransitionDesc &td : ld.transitions) {
            Impl::TransRt t;
            const auto to = stateIndex.find(td.to);
            const auto from = td.from.empty() ? stateIndex.end() : stateIndex.find(td.from);
            if (to == stateIndex.end() || (!td.from.empty() && from == stateIndex.end()) || !std::isfinite(td.duration) || td.duration < 0.0f || !std::isfinite(td.exitTime)) {
                return fail("layer \"" + ld.name + "\": transition \"" + td.from + "\" -> \"" + td.to + "\" names an unknown state or has a bad duration");
            }
            t.to = to->second;
            t.from = td.from.empty() ? -1 : from->second;
            t.duration = td.duration;
            t.exitTime = td.exitTime;
            for (const AnimCondition &cd : td.conditions) {
                size_t index = impl->params.size();
                for (size_t pi = 0; pi < impl->params.size(); ++pi) {
                    if (impl->params[pi].name == cd.parameter) {
                        index = pi;
                    }
                }
                const bool isFloatCompare = cd.compare <= AnimCompare::NotEqual;
                if (index == impl->params.size() || !std::isfinite(cd.value) ||
                    (isFloatCompare && impl->params[index].type != AnimParamType::Float) ||
                    ((cd.compare == AnimCompare::IsTrue || cd.compare == AnimCompare::IsFalse) && impl->params[index].type != AnimParamType::Bool) ||
                    (cd.compare == AnimCompare::Triggered && impl->params[index].type != AnimParamType::Trigger)) {
                    return fail("layer \"" + ld.name + "\": condition on \"" + cd.parameter + "\" names an unknown parameter or does not fit its type");
                }
                t.conditions.push_back({index, cd.compare, cd.value});
            }
            layer.transitions.push_back(std::move(t));
        }
        layer.frozenPose.resize(joints);
        layer.pose.resize(joints);
        layer.scratchB.resize(joints);
        impl->layers.push_back(std::move(layer));
    }
    impl->finalPose.resize(joints);

    auto animator = std::unique_ptr<Animator>(new Animator);
    animator->impl_ = std::move(impl);
    for (Impl::Layer &layer : animator->impl_->layers) { // a valid pose right away: every layer at the start of its first state
        layer.states[static_cast<size_t>(layer.current)].clip->sample(*animator->impl_->skeleton, 0.0f, layer.pose);
    }
    animator->impl_->compose();
    STOK_LOG_DEBUG(AnimLog, "animator created: {} joints, {} layers, {} parameters", joints, animator->impl_->layers.size(), animator->impl_->params.size());
    return animator;
}

bool Animator::setFloat(std::string_view name, float value) {
    Impl::Param *p = impl_->findParam(name);
    if (p == nullptr || p->type != AnimParamType::Float || !std::isfinite(value)) {
        return false;
    }
    p->value = value;
    return true;
}

bool Animator::setBool(std::string_view name, bool value) {
    Impl::Param *p = impl_->findParam(name);
    if (p == nullptr || p->type != AnimParamType::Bool) {
        return false;
    }
    p->value = value ? 1.0f : 0.0f;
    return true;
}

bool Animator::trigger(std::string_view name) {
    Impl::Param *p = impl_->findParam(name);
    if (p == nullptr || p->type != AnimParamType::Trigger) {
        return false;
    }
    p->value = 1.0f;
    return true;
}

float Animator::floatValue(std::string_view name) const {
    const Impl::Param *p = impl_->findParam(name);
    return p != nullptr ? p->value : 0.0f;
}

bool Animator::setLayerWeight(std::string_view layer, float weight) {
    if (!std::isfinite(weight)) {
        return false;
    }
    for (size_t i = 1; i < impl_->layers.size(); ++i) {
        if (impl_->layers[i].name == layer) {
            impl_->layers[i].weight = std::clamp(weight, 0.0f, 1.0f);
            return true;
        }
    }
    return false;
}

bool Animator::update(float dt) {
    STOK_PROFILE_ZONE("Animator::update");
    if (!std::isfinite(dt) || dt <= 0.0f || dt > 1.0f) {
        return false;
    }
    Impl &impl = *impl_;
    impl.events.clear();
    ++impl.stats.updates;
    for (Impl::Layer &layer : impl.layers) {
        impl.updateLayer(layer, dt);
    }
    impl.compose();
    for (Impl::Param &p : impl.params) {
        if (p.type == AnimParamType::Trigger) {
            p.value = 0.0f;
        }
    }
    return true;
}

std::span<const JointTransform> Animator::pose() const { return impl_->finalPose; }

bool Animator::skinMatrices(std::span<glm::mat4> out) const { return impl_->skeleton->skinMatrices(impl_->finalPose, out); }

std::span<const AnimFiredEvent> Animator::events() const { return impl_->events; }

size_t Animator::layerCount() const { return impl_->layers.size(); }

std::string Animator::currentState(size_t layer) const {
    return layer < impl_->layers.size() ? impl_->layers[layer].states[static_cast<size_t>(impl_->layers[layer].current)].name : std::string();
}

float Animator::stateTime(size_t layer) const { return layer < impl_->layers.size() ? impl_->layers[layer].time : 0.0f; }

bool Animator::transitioning(size_t layer) const { return layer < impl_->layers.size() && impl_->layers[layer].fading; }

float Animator::fadeProgress(size_t layer) const { return layer < impl_->layers.size() && impl_->layers[layer].fading ? std::min(impl_->layers[layer].fade, 1.0f) : 1.0f; }

const AnimatorStats &Animator::stats() const { return impl_->stats; }

void Animator::reportStats(FrameStats &frameStats) const {
    const AnimatorStats &s = impl_->stats;
    frameStats.setCounter("anim.updates", s.updates);
    frameStats.setCounter("anim.clipSamples", s.clipSamples);
    frameStats.setCounter("anim.jointsEvaluated", s.jointsEvaluated);
    frameStats.setCounter("anim.events", s.eventsFired);
    frameStats.setCounter("anim.transitions", s.transitions);
}

} // namespace stok
