#include "stok/anim/ik.hpp"

#include "stok/core/profile.hpp"

#include <glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <vector>

namespace stok {

namespace {

// The shortest rotation from u to v.
glm::quat fromTo(glm::vec3 u, glm::vec3 v) {
    const float lu = glm::length(u);
    const float lv = glm::length(v);
    if (lu < 1e-9f || lv < 1e-9f) {
        return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    }
    u /= lu;
    v /= lv;
    const float d = glm::dot(u, v);
    if (d < -0.99999f) {
        glm::vec3 axis = glm::cross(u, std::abs(u.x) < 0.9f ? glm::vec3(1, 0, 0) : glm::vec3(0, 1, 0));
        axis = glm::normalize(axis);
        return glm::angleAxis(3.14159265f, axis);
    }
    const glm::vec3 c = glm::cross(u, v);
    return glm::normalize(glm::quat(1.0f + d, c.x, c.y, c.z));
}

glm::quat rotationOf(const glm::mat4 &m) {
    glm::mat3 r(m);
    for (int i = 0; i < 3; ++i) {
        const float l = glm::length(r[i]);
        if (l > 1e-9f) {
            r[i] /= l;
        }
    }
    return glm::normalize(glm::quat_cast(r));
}

std::vector<glm::mat4> &modelScratch() {
    thread_local std::vector<glm::mat4> scratch;
    return scratch;
}

// Fills the scratch with the model matrices of `pose`.
std::vector<glm::mat4> &modelOf(const Skeleton &skeleton, std::span<const JointTransform> pose) {
    auto &model = modelScratch();
    model.resize(skeleton.jointCount());
    skeleton.localToModel(pose, model);
    return model;
}

// Sets the joint's local rotation so that its model rotation becomes `modelRotation`.
void setModelRotation(const Skeleton &skeleton, std::span<JointTransform> pose, const std::vector<glm::mat4> &model, size_t joint,
                      const glm::quat &modelRotation) {
    const int32_t parent = skeleton.parent(joint);
    const glm::quat parentRotation = parent < 0 ? glm::quat(1.0f, 0.0f, 0.0f, 0.0f) : rotationOf(model[static_cast<size_t>(parent)]);
    pose[joint].rotation = glm::normalize(glm::inverse(parentRotation) * modelRotation);
}

bool validChain(const Skeleton &skeleton, std::span<const JointTransform> pose, size_t root, size_t mid, size_t end) {
    const size_t n = skeleton.jointCount();
    return pose.size() == n && root < n && mid < n && end < n && skeleton.parent(mid) == static_cast<int32_t>(root) &&
           skeleton.parent(end) == static_cast<int32_t>(mid);
}

} // namespace

TwoBoneSolution solveTwoBone(const glm::vec3 &root, const glm::vec3 &mid, const glm::vec3 &end, const glm::vec3 &target, const glm::vec3 &pole) {
    TwoBoneSolution out;
    const float a = glm::length(mid - root);
    const float b = glm::length(end - mid);
    if (a < 1e-6f || b < 1e-6f) {
        return out;
    }
    out.valid = true;
    glm::vec3 toTarget = target - root;
    float dist = glm::length(toTarget);
    glm::vec3 dir = dist > 1e-6f ? toTarget / dist : glm::normalize(end - root);
    const float reachMax = a + b;
    const float reachMin = std::abs(a - b);
    out.reached = dist <= reachMax + 1e-5f && dist >= reachMin - 1e-5f;
    const float d = std::clamp(dist, reachMin + 1e-5f, reachMax - 1e-5f * reachMax);

    // the bend direction: the pole's side of the root-target line, else where the joint already points
    auto perpendicular = [&](const glm::vec3 &v) { return v - dir * glm::dot(v, dir); };
    glm::vec3 bend = perpendicular(pole - root);
    if (glm::length(bend) < 1e-6f) {
        bend = perpendicular(mid - root);
    }
    if (glm::length(bend) < 1e-6f) {
        bend = glm::cross(dir, std::abs(dir.x) < 0.9f ? glm::vec3(1, 0, 0) : glm::vec3(0, 1, 0));
    }
    bend = glm::normalize(bend);

    const float cosA = std::clamp((a * a + d * d - b * b) / (2.0f * a * d), -1.0f, 1.0f);
    const float sinA = std::sqrt(std::max(0.0f, 1.0f - cosA * cosA));
    out.mid = root + a * (cosA * dir + sinA * bend);
    out.end = root + dir * d;
    out.rootDelta = fromTo(mid - root, out.mid - root);
    const glm::vec3 endAfterRoot = root + out.rootDelta * (end - root);
    out.midDelta = fromTo(endAfterRoot - out.mid, out.end - out.mid);
    return out;
}

bool applyTwoBone(const Skeleton &skeleton, std::span<JointTransform> pose, size_t root, size_t mid, size_t end, const glm::vec3 &target,
                  const glm::vec3 &pole, float weight, bool *reached) {
    STOK_PROFILE_ZONE("anim.ik.twobone");
    if (!validChain(skeleton, pose, root, mid, end)) {
        return false;
    }
    auto &model = modelOf(skeleton, pose);
    const glm::vec3 pRoot(model[root][3]);
    const glm::vec3 pMid(model[mid][3]);
    const glm::vec3 pEnd(model[end][3]);
    const glm::vec3 goal = glm::mix(pEnd, target, std::clamp(weight, 0.0f, 1.0f));
    const TwoBoneSolution solution = solveTwoBone(pRoot, pMid, pEnd, goal, pole);
    if (reached != nullptr) {
        *reached = solution.reached;
    }
    if (!solution.valid) {
        return false;
    }
    setModelRotation(skeleton, pose, model, root, solution.rootDelta * rotationOf(model[root]));
    auto &after = modelOf(skeleton, pose); // the mid joint follows the root's turn
    setModelRotation(skeleton, pose, after, mid, solution.midDelta * rotationOf(after[mid]));
    return true;
}

bool applyLookAt(const Skeleton &skeleton, std::span<JointTransform> pose, std::span<const size_t> chain, const glm::vec3 &forward,
                 const glm::vec3 &target, float weight, float maxAngle) {
    STOK_PROFILE_ZONE("anim.ik.lookat");
    if (chain.empty() || pose.size() != skeleton.jointCount() || glm::length(forward) < 1e-6f) {
        return false;
    }
    for (const size_t joint : chain) {
        if (joint >= skeleton.jointCount()) {
            return false;
        }
    }
    const float w = std::clamp(weight, 0.0f, 1.0f);
    const glm::vec3 axis = glm::normalize(forward);
    for (size_t i = 0; i < chain.size(); ++i) {
        const size_t joint = chain[i];
        auto &model = modelOf(skeleton, pose);
        const glm::quat rotation = rotationOf(model[joint]);
        const glm::vec3 position(model[joint][3]);
        const glm::vec3 want = target - position;
        if (glm::length(want) < 1e-6f) {
            continue;
        }
        glm::quat delta = fromTo(rotation * axis, want);
        const float share = w / static_cast<float>(chain.size() - i);
        delta = glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), delta, share);
        const float angle = 2.0f * std::acos(std::clamp(std::abs(delta.w), 0.0f, 1.0f));
        if (angle > maxAngle && angle > 1e-6f) {
            delta = glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), delta, maxAngle / angle);
        }
        setModelRotation(skeleton, pose, model, joint, delta * rotation);
    }
    return true;
}

int applyFootIK(const Skeleton &skeleton, std::span<JointTransform> pose, const FootIKConfig &config, FootIKState &state,
                const glm::mat4 &modelToWorld, const GroundProbe &probe, float dt) {
    STOK_PROFILE_ZONE("anim.ik.foot");
    const size_t n = skeleton.jointCount();
    if (!probe || pose.size() != n || config.pelvis >= n) {
        return 0;
    }
    for (const auto &leg : config.legs) {
        if (!validChain(skeleton, pose, leg[0], leg[1], leg[2])) {
            return 0;
        }
    }
    const float w = std::clamp(config.weight, 0.0f, 1.0f);
    const float follow = 1.0f - std::exp(-std::max(dt, 0.0f) * config.smooth);
    const glm::mat4 worldToModel = glm::inverse(modelToWorld);
    const float originY = modelToWorld[3][1];

    // 1. the ground under each ankle of the animated pose
    float raw[2] = {0.0f, 0.0f};
    glm::vec3 normals[2] = {{0, 1, 0}, {0, 1, 0}};
    bool grounded[2] = {false, false};
    {
        auto &model = modelOf(skeleton, pose);
        for (int i = 0; i < 2; ++i) {
            const glm::vec3 ankle = glm::vec3(modelToWorld * glm::vec4(glm::vec3(model[config.legs[i][2]][3]), 1.0f));
            const glm::vec3 origin(ankle.x, originY + config.rayUp, ankle.z);
            glm::vec3 position(0.0f);
            glm::vec3 normal(0.0f, 1.0f, 0.0f);
            if (probe(origin, config.rayUp + config.maxDrop, position, normal)) {
                grounded[i] = true;
                normals[i] = normal;
                raw[i] = std::clamp(position.y - originY, -config.maxDrop, config.maxRaise);
            }
        }
    }
    for (int i = 0; i < 2; ++i) {
        state.foot[i] += (raw[i] * w - state.foot[i]) * follow;
    }
    const float pelvisGoal = std::min({0.0f, raw[0], raw[1]}) * w;
    state.pelvis += (pelvisGoal - state.pelvis) * follow;

    // 2. the legs' goals before the pelvis moves: the animated ankle plus its offset
    glm::vec3 goals[2];
    {
        auto &model = modelOf(skeleton, pose);
        for (int i = 0; i < 2; ++i) {
            const glm::vec3 ankle = glm::vec3(modelToWorld * glm::vec4(glm::vec3(model[config.legs[i][2]][3]), 1.0f));
            goals[i] = glm::vec3(worldToModel * glm::vec4(ankle + glm::vec3(0.0f, state.foot[i], 0.0f), 1.0f));
        }
    }

    // 3. the pelvis down (a world Y move in its parent's space)
    {
        auto &model = modelOf(skeleton, pose);
        const int32_t parent = skeleton.parent(config.pelvis);
        glm::vec3 move = glm::mat3(worldToModel) * glm::vec3(0.0f, state.pelvis, 0.0f);
        if (parent >= 0) {
            move = glm::inverse(glm::mat3(model[static_cast<size_t>(parent)])) * move;
        }
        pose[config.pelvis].translation += move;
    }

    // 4. the legs onto their goals; the knee keeps the side it bends to
    int solves = 0;
    for (int i = 0; i < 2; ++i) {
        const auto &leg = config.legs[i];
        const glm::vec3 pole(modelOf(skeleton, pose)[leg[1]][3]);
        bool reached = false;
        if (applyTwoBone(skeleton, pose, leg[0], leg[1], leg[2], goals[i], pole, 1.0f, &reached)) {
            ++solves;
        }
        if (config.alignFeet && grounded[i] && w > 0.0f) {
            auto &model = modelOf(skeleton, pose);
            const glm::vec3 up = glm::normalize(glm::mat3(worldToModel) * glm::vec3(0.0f, 1.0f, 0.0f));
            const glm::vec3 normal = glm::normalize(glm::mat3(worldToModel) * normals[i]);
            const glm::quat delta = glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), fromTo(up, normal), w);
            setModelRotation(skeleton, pose, model, leg[2], delta * rotationOf(model[leg[2]]));
        }
    }
    return solves;
}

} // namespace stok
