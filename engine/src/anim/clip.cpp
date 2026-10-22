#include "stok/anim/clip.hpp"

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>

namespace stok {

namespace {

bool finite(const glm::vec3 &v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }
bool finite(const glm::quat &q) { return std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z) && std::isfinite(q.w); }

template <class T> bool validChannel(const std::vector<float> &times, const std::vector<T> &values, float duration) {
    if (times.size() != values.size()) {
        return false;
    }
    float previous = -1.0f;
    for (size_t i = 0; i < times.size(); ++i) {
        if (!std::isfinite(times[i]) || times[i] <= previous || times[i] > duration || times[i] < 0.0f || !finite(values[i])) {
            return false;
        }
        previous = times[i];
    }
    return true;
}

// segment of `time` in `times`: index of the first key after it (clamped), and the blend factor from the key before
template <class T, class Mix> T sampleChannel(const std::vector<float> &times, const std::vector<T> &values, float time, const T &fallback, Mix mix) {
    if (times.empty()) {
        return fallback;
    }
    if (time <= times.front()) {
        return values.front();
    }
    if (time >= times.back()) {
        return values.back();
    }
    const size_t hi = static_cast<size_t>(std::upper_bound(times.begin(), times.end(), time) - times.begin());
    const size_t lo = hi - 1;
    return mix(values[lo], values[hi], (time - times[lo]) / (times[hi] - times[lo]));
}

} // namespace

std::optional<AnimationClip> AnimationClip::create(std::string name, float duration, std::vector<JointTrack> tracks, std::vector<AnimationEvent> events, size_t jointCount,
                                                   std::string *error) {
    auto fail = [&](const std::string &message) -> std::optional<AnimationClip> {
        if (error != nullptr) {
            *error = "clip \"" + name + "\": " + message;
        }
        return std::nullopt;
    };
    if (!std::isfinite(duration) || duration <= 0.0f) {
        return fail("duration must be finite and > 0");
    }
    std::vector<int32_t> trackOfJoint(jointCount, -1);
    for (size_t i = 0; i < tracks.size(); ++i) {
        JointTrack &t = tracks[i];
        if (t.joint >= jointCount) {
            return fail("a track targets joint " + std::to_string(t.joint) + " but the skeleton has " + std::to_string(jointCount));
        }
        if (trackOfJoint[t.joint] >= 0) {
            return fail("joint " + std::to_string(t.joint) + " has two tracks");
        }
        if (!validChannel(t.translationTimes, t.translations, duration) || !validChannel(t.rotationTimes, t.rotations, duration) || !validChannel(t.scaleTimes, t.scales, duration)) {
            return fail("a track of joint " + std::to_string(t.joint) + " has key times that are not increasing within [0, duration], mismatched counts or non-finite values");
        }
        for (glm::quat &q : t.rotations) {
            if (glm::length(q) < 1e-6f) {
                return fail("a rotation key of joint " + std::to_string(t.joint) + " is zero");
            }
            q = glm::normalize(q);
        }
        trackOfJoint[t.joint] = static_cast<int32_t>(i);
    }
    for (const AnimationEvent &e : events) {
        if (!std::isfinite(e.time) || e.time < 0.0f || e.time > duration || e.name.empty()) {
            return fail("event \"" + e.name + "\" has an empty name or a time outside [0, duration]");
        }
    }
    std::stable_sort(events.begin(), events.end(), [](const AnimationEvent &a, const AnimationEvent &b) { return a.time < b.time; });
    AnimationClip clip;
    clip.name_ = std::move(name);
    clip.duration_ = duration;
    clip.tracks_ = std::move(tracks);
    clip.trackOfJoint_ = std::move(trackOfJoint);
    clip.events_ = std::move(events);
    return clip;
}

size_t AnimationClip::keyCount() const {
    size_t n = 0;
    for (const JointTrack &t : tracks_) {
        n += t.translationTimes.size() + t.rotationTimes.size() + t.scaleTimes.size();
    }
    return n;
}

bool AnimationClip::sample(const Skeleton &skeleton, float time, std::span<JointTransform> out) const {
    if (out.size() != skeleton.jointCount() || skeleton.jointCount() != trackOfJoint_.size() || !std::isfinite(time)) {
        return false;
    }
    time = std::clamp(time, 0.0f, duration_);
    const std::span<const JointTransform> bind = skeleton.bindPose();
    for (size_t j = 0; j < out.size(); ++j) {
        out[j] = bind[j];
        if (trackOfJoint_[j] < 0) {
            continue;
        }
        const JointTrack &t = tracks_[static_cast<size_t>(trackOfJoint_[j])];
        out[j].translation = sampleChannel(t.translationTimes, t.translations, time, bind[j].translation, [](const glm::vec3 &a, const glm::vec3 &b, float f) { return glm::mix(a, b, f); });
        out[j].rotation = sampleChannel(t.rotationTimes, t.rotations, time, bind[j].rotation, [](const glm::quat &a, const glm::quat &b, float f) { return glm::normalize(glm::slerp(a, b, f)); });
        out[j].scale = sampleChannel(t.scaleTimes, t.scales, time, bind[j].scale, [](const glm::vec3 &a, const glm::vec3 &b, float f) { return glm::mix(a, b, f); });
    }
    return true;
}

void AnimationClip::eventsBetween(float t0, float t1, bool includeStart, const std::function<void(const AnimationEvent &)> &fn) const {
    for (const AnimationEvent &e : events_) {
        const bool after = includeStart ? e.time >= t0 : e.time > t0;
        if (after && e.time <= t1) {
            fn(e);
        }
    }
}

bool blendPoses(std::span<const JointTransform> a, std::span<const JointTransform> b, float t, std::span<JointTransform> out) {
    if (a.size() != b.size() || a.size() != out.size() || !std::isfinite(t)) {
        return false;
    }
    for (size_t i = 0; i < a.size(); ++i) {
        out[i] = blend(a[i], b[i], t);
    }
    return true;
}

bool applyLayer(const Skeleton &skeleton, std::span<JointTransform> base, std::span<const JointTransform> layer, AnimLayerMode mode, float weight, const AnimationMask &mask) {
    const size_t n = skeleton.jointCount();
    if (base.size() != n || layer.size() != n || !std::isfinite(weight) || (!mask.weights.empty() && mask.weights.size() != n)) {
        return false;
    }
    weight = std::clamp(weight, 0.0f, 1.0f);
    const std::span<const JointTransform> bind = skeleton.bindPose();
    for (size_t j = 0; j < n; ++j) {
        const float w = weight * (mask.weights.empty() ? 1.0f : std::clamp(mask.weights[j], 0.0f, 1.0f));
        if (w <= 0.0f) {
            continue;
        }
        if (mode == AnimLayerMode::Override) {
            base[j] = blend(base[j], layer[j], w);
        } else {
            const glm::quat delta = layer[j].rotation * glm::inverse(bind[j].rotation);
            base[j].translation += (layer[j].translation - bind[j].translation) * w;
            base[j].rotation = glm::normalize(glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), delta, w) * base[j].rotation);
            base[j].scale *= glm::mix(glm::vec3(1.0f), layer[j].scale / bind[j].scale, w);
        }
    }
    return true;
}

} // namespace stok
