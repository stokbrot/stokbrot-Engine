#include "stok/runtime/model_animation.hpp"

#include "stok/core/profile.hpp"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

namespace stok {

namespace {

std::vector<glm::vec3> vec3s(const std::vector<float> &flat) {
    std::vector<glm::vec3> out(flat.size() / 3);
    for (size_t i = 0; i < out.size(); ++i) {
        out[i] = glm::vec3(flat[i * 3], flat[i * 3 + 1], flat[i * 3 + 2]);
    }
    return out;
}

std::vector<glm::quat> quats(const std::vector<float> &flat) {
    std::vector<glm::quat> out(flat.size() / 4);
    for (size_t i = 0; i < out.size(); ++i) {
        out[i] = glm::quat(flat[i * 4 + 3], flat[i * 4], flat[i * 4 + 1], flat[i * 4 + 2]); // stored x y z w, glm takes w first
    }
    return out;
}

} // namespace

std::shared_ptr<const Skeleton> makeSkeleton(const ModelData &model, std::string *error) {
    STOK_PROFILE_ZONE("makeSkeleton");
    if (!model.skinned()) {
        if (error != nullptr) {
            *error = "the model has no skin";
        }
        return nullptr;
    }
    std::vector<std::string> names;
    std::vector<int32_t> parents;
    std::vector<JointTransform> bind;
    for (const ModelJoint &j : model.joints) {
        names.push_back(j.name);
        parents.push_back(j.parent);
        JointTransform t;
        t.translation = glm::vec3(j.translation[0], j.translation[1], j.translation[2]);
        t.rotation = glm::quat(j.rotation[3], j.rotation[0], j.rotation[1], j.rotation[2]);
        t.scale = glm::vec3(j.scale[0], j.scale[1], j.scale[2]);
        bind.push_back(t);
    }
    std::optional<Skeleton> skeleton = Skeleton::create(std::move(names), std::move(parents), std::move(bind), error);
    if (!skeleton) {
        return nullptr;
    }
    return std::make_shared<const Skeleton>(std::move(*skeleton));
}

bool makeClips(const ModelData &model, const Skeleton &skeleton, std::vector<std::shared_ptr<const AnimationClip>> *out, std::string *error, const ClipEvents *events) {
    STOK_PROFILE_ZONE("makeClips");
    std::vector<std::shared_ptr<const AnimationClip>> clips;
    for (const ModelClip &source : model.clips) {
        std::vector<JointTrack> tracks;
        for (const ModelClipTrack &t : source.tracks) {
            JointTrack track;
            track.joint = t.joint;
            track.translationTimes = t.translationTimes;
            track.translations = vec3s(t.translations);
            track.rotationTimes = t.rotationTimes;
            track.rotations = quats(t.rotations);
            track.scaleTimes = t.scaleTimes;
            track.scales = vec3s(t.scales);
            tracks.push_back(std::move(track));
        }
        std::optional<AnimationClip> clip = AnimationClip::create(source.name, source.duration, std::move(tracks),
                                                          events && events->contains(source.name) ? events->at(source.name) : std::vector<AnimationEvent>(),
                                                          skeleton.jointCount(), error);
        if (!clip) {
            return false;
        }
        clips.push_back(std::make_shared<const AnimationClip>(std::move(*clip)));
    }
    *out = std::move(clips);
    return true;
}

} // namespace stok
