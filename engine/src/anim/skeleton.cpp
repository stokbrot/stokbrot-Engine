#include "stok/anim/skeleton.hpp"

#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <unordered_set>

namespace stok {

STOK_DEFINE_LOG_CATEGORY(AnimLog, "anim")

namespace {

bool finite(const glm::vec3 &v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }
bool finite(const glm::quat &q) { return std::isfinite(q.x) && std::isfinite(q.y) && std::isfinite(q.z) && std::isfinite(q.w); }

} // namespace

glm::mat4 toMatrix(const JointTransform &t) { return glm::translate(glm::mat4(1.0f), t.translation) * glm::mat4_cast(t.rotation) * glm::scale(glm::mat4(1.0f), t.scale); }

JointTransform blend(const JointTransform &a, const JointTransform &b, float t) {
    JointTransform out;
    out.translation = glm::mix(a.translation, b.translation, t);
    out.rotation = glm::normalize(glm::slerp(a.rotation, b.rotation, t));
    out.scale = glm::mix(a.scale, b.scale, t);
    return out;
}

std::optional<Skeleton> Skeleton::create(std::vector<std::string> names, std::vector<int32_t> parents, std::vector<JointTransform> bindPose, std::string *error) {
    auto fail = [&](const std::string &message) -> std::optional<Skeleton> {
        if (error != nullptr) {
            *error = message;
        }
        return std::nullopt;
    };
    const size_t n = names.size();
    if (n == 0 || n > MAX_JOINTS) {
        return fail("skeleton: needs 1 to " + std::to_string(MAX_JOINTS) + " joints, got " + std::to_string(n));
    }
    if (parents.size() != n || bindPose.size() != n) {
        return fail("skeleton: names, parents and bindPose must have the same size");
    }
    std::unordered_set<std::string> seen;
    for (size_t i = 0; i < n; ++i) {
        if (names[i].empty() || !seen.insert(names[i]).second) {
            return fail("skeleton: joint " + std::to_string(i) + " has an empty or duplicate name \"" + names[i] + "\"");
        }
        if (parents[i] < -1 || parents[i] >= static_cast<int32_t>(i)) {
            return fail("skeleton: the parent of joint \"" + names[i] + "\" must be -1 or an earlier joint");
        }
        JointTransform &t = bindPose[i];
        if (!finite(t.translation) || !finite(t.rotation) || !finite(t.scale) || glm::length(t.rotation) < 1e-6f || t.scale.x == 0.0f || t.scale.y == 0.0f || t.scale.z == 0.0f) {
            return fail("skeleton: the bind pose of joint \"" + names[i] + "\" is not finite or has a zero scale or rotation");
        }
        t.rotation = glm::normalize(t.rotation);
    }
    Skeleton s;
    s.names_ = std::move(names);
    s.parents_ = std::move(parents);
    s.bindPose_ = std::move(bindPose);
    s.inverseBind_.resize(n);
    std::vector<glm::mat4> model(n);
    for (size_t i = 0; i < n; ++i) {
        const glm::mat4 local = toMatrix(s.bindPose_[i]);
        model[i] = s.parents_[i] < 0 ? local : model[static_cast<size_t>(s.parents_[i])] * local;
        s.inverseBind_[i] = glm::inverse(model[i]);
    }
    return s;
}

std::optional<size_t> Skeleton::jointIndex(std::string_view name) const {
    for (size_t i = 0; i < names_.size(); ++i) {
        if (names_[i] == name) {
            return i;
        }
    }
    return std::nullopt;
}

bool Skeleton::isInSubtree(size_t joint, size_t root) const {
    if (joint >= names_.size() || root >= names_.size()) {
        return false;
    }
    for (int32_t j = static_cast<int32_t>(joint); j >= 0; j = parents_[static_cast<size_t>(j)]) {
        if (static_cast<size_t>(j) == root) {
            return true;
        }
    }
    return false;
}

bool Skeleton::localToModel(std::span<const JointTransform> local, std::span<glm::mat4> model) const {
    if (local.size() != names_.size() || model.size() != names_.size()) {
        return false;
    }
    for (size_t i = 0; i < names_.size(); ++i) {
        const glm::mat4 m = toMatrix(local[i]);
        model[i] = parents_[i] < 0 ? m : model[static_cast<size_t>(parents_[i])] * m;
    }
    return true;
}

bool Skeleton::skinMatrices(std::span<const JointTransform> local, std::span<glm::mat4> out) const {
    if (!localToModel(local, out)) {
        return false;
    }
    for (size_t i = 0; i < names_.size(); ++i) {
        out[i] = out[i] * inverseBind_[i];
    }
    return true;
}

AnimationMask AnimationMask::all(const Skeleton &skeleton, float weight) { return {std::vector<float>(skeleton.jointCount(), weight)}; }

std::optional<AnimationMask> AnimationMask::subtree(const Skeleton &skeleton, std::string_view root, float weight) {
    const std::optional<size_t> r = skeleton.jointIndex(root);
    if (!r) {
        return std::nullopt;
    }
    AnimationMask mask{std::vector<float>(skeleton.jointCount(), 0.0f)};
    for (size_t i = 0; i < skeleton.jointCount(); ++i) {
        if (skeleton.isInSubtree(i, *r)) {
            mask.weights[i] = weight;
        }
    }
    return mask;
}

} // namespace stok
