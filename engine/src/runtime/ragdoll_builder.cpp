#include "stok/runtime/ragdoll_builder.hpp"

#include "stok/core/profile.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>

namespace stok {

namespace {

constexpr float MIN_BONE = 0.02f;

bool contains(const std::string &name, std::initializer_list<const char *> parts) {
    for (const char *part : parts) {
        if (name.find(part) != std::string::npos) {
            return true;
        }
    }
    return false;
}

struct Limits {
    float swing;
    float twistMin;
    float twistMax;
};

Limits defaultLimits(std::string name) {
    std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (contains(name, {"forearm", "lowerarm", "calf", "shin", "knee", "lowerleg"})) {
        return {70.0f, -5.0f, 5.0f};
    }
    if (contains(name, {"spine", "neck", "head", "chest", "torso"})) {
        return {30.0f, -20.0f, 20.0f};
    }
    if (contains(name, {"arm", "shoulder", "clavicle", "thigh", "upleg", "hip", "leg"})) {
        return {60.0f, -30.0f, 30.0f};
    }
    return {45.0f, -30.0f, 30.0f};
}

// The shortest rotation from +Y to `direction` (unit length).
glm::quat fromY(const glm::vec3 &direction) {
    const glm::vec3 y(0.0f, 1.0f, 0.0f);
    const float d = glm::dot(y, direction);
    if (d > 0.999999f) {
        return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    }
    if (d < -0.999999f) {
        return glm::angleAxis(3.14159265358979f, glm::vec3(1.0f, 0.0f, 0.0f));
    }
    return glm::angleAxis(std::acos(d), glm::normalize(glm::cross(y, direction)));
}

glm::quat rotationOf(const glm::mat4 &m) {
    glm::mat3 r(m);
    for (int i = 0; i < 3; ++i) {
        const float len = glm::length(r[i]);
        r[i] = len > 1e-8f ? r[i] / len : r[i];
    }
    return glm::normalize(glm::quat_cast(r));
}

} // namespace

bool parseRagdollOverrides(const std::string &text, RagdollOverrides *out, std::string *error) {
    using nlohmann::json;
    try {
        const json root = json::parse(text);
        RagdollOverrides result;
        result.friction = root.value("friction", -1.0f);
        result.jointFriction = root.value("jointFriction", -1.0f);
        result.driveTorque = root.value("driveTorque", -1.0f);
        if (root.contains("joints")) {
            for (const auto &[name, value] : root.at("joints").items()) {
                RagdollJointOverride o;
                o.radius = value.value("radius", -1.0f);
                o.swing = value.value("swing", -1.0f);
                o.twistMin = value.value("twistMin", 1000.0f);
                o.twistMax = value.value("twistMax", 1000.0f);
                o.mass = value.value("mass", -1.0f);
                o.exclude = value.value("exclude", false);
                if (o.swing > 180.0f || (o.twistMin <= 180.0f && o.twistMin < -180.0f) || (o.twistMax <= 180.0f && o.twistMax < -180.0f)) {
                    *error = "joint '" + name + "': swing must be <= 180 and twist inside [-180, 180]";
                    return false;
                }
                result.joints[name] = o;
            }
        }
        *out = std::move(result);
        return true;
    } catch (const nlohmann::json::exception &e) {
        *error = e.what();
        return false;
    }
}

bool buildRagdoll(const Skeleton &skeleton, std::span<const glm::mat4> model, const glm::mat4 &entityWorld, const RagdollOverrides &overrides, RagdollBuild *out,
                  std::string *error) {
    STOK_PROFILE_ZONE("buildRagdoll");
    const size_t count = skeleton.jointCount();
    if (model.size() != count) {
        *error = "ragdoll: the pose has " + std::to_string(model.size()) + " joints, the skeleton " + std::to_string(count);
        return false;
    }
    std::vector<glm::mat4> world(count);
    std::vector<size_t> subtree(count, 1);
    for (size_t j = 0; j < count; ++j) {
        world[j] = entityWorld * model[j];
    }
    for (size_t j = count; j-- > 0;) {
        if (skeleton.parent(j) >= 0) {
            subtree[static_cast<size_t>(skeleton.parent(j))] += subtree[j];
        }
    }
    // main child: the one with the biggest subtree (the first on a tie)
    std::vector<int32_t> mainChild(count, -1);
    for (size_t j = 0; j < count; ++j) {
        const int32_t p = skeleton.parent(j);
        if (p >= 0 && (mainChild[static_cast<size_t>(p)] < 0 || subtree[j] > subtree[static_cast<size_t>(mainChild[static_cast<size_t>(p)])])) {
            mainChild[static_cast<size_t>(p)] = static_cast<int32_t>(j);
        }
    }

    RagdollBuild build;
    std::vector<int32_t> bodyOfJoint(count, -1);
    std::vector<int32_t> nearestBody(count, -1); // the body of this joint or of its nearest ancestor that has one
    for (size_t j = 0; j < count; ++j) {
        const int32_t parent = skeleton.parent(j);
        const int32_t inherited = parent >= 0 ? nearestBody[static_cast<size_t>(parent)] : -1;
        nearestBody[j] = inherited;
        if (mainChild[j] < 0) {
            continue;
        }
        const auto found = overrides.joints.find(skeleton.name(j));
        const RagdollJointOverride none;
        const RagdollJointOverride &o = found != overrides.joints.end() ? found->second : none;
        if (o.exclude) {
            continue;
        }
        const glm::vec3 a(world[j][3]);
        const glm::vec3 b(world[static_cast<size_t>(mainChild[j])][3]);
        const float length = glm::length(b - a);
        if (!std::isfinite(length) || length < MIN_BONE) {
            continue;
        }
        PhysicsRagdollBody body;
        body.parent = inherited < 0 && !build.desc.bodies.empty() ? 0 : inherited; // a second root hangs on the first body
        const glm::vec3 direction = (b - a) / length;
        body.rotation = fromY(direction);
        body.position = (a + b) * 0.5f;
        body.joint = a;
        body.radius = o.radius > 0.0f ? o.radius : std::clamp(0.2f * length, 0.03f, 0.12f);
        body.radius = std::min(body.radius, length * 0.5f);
        body.halfHeight = std::max(0.0f, length * 0.5f - body.radius);
        const Limits limits = defaultLimits(skeleton.name(j));
        body.swingDegrees = o.swing >= 0.0f ? o.swing : limits.swing;
        body.twistMinDegrees = o.twistMin <= 180.0f ? o.twistMin : limits.twistMin;
        body.twistMaxDegrees = o.twistMax <= 180.0f ? o.twistMax : limits.twistMax;
        if (body.twistMinDegrees > body.twistMaxDegrees) {
            *error = "ragdoll: joint '" + skeleton.name(j) + "': twistMin is above twistMax";
            return false;
        }
        body.mass = o.mass > 0.0f ? o.mass : 0.0f;
        const glm::quat jointRotation = rotationOf(world[j]);
        const int32_t index = static_cast<int32_t>(build.desc.bodies.size());
        build.desc.bodies.push_back(body);
        build.jointOfBody.push_back(j);
        build.restOffset.push_back(glm::normalize(glm::conjugate(body.rotation) * jointRotation));
        build.jointInBody.push_back(glm::conjugate(body.rotation) * (a - body.position));
        bodyOfJoint[j] = index;
        nearestBody[j] = index;
    }
    if (build.desc.bodies.empty()) {
        *error = "ragdoll: no joint has a bone of at least 2 cm";
        return false;
    }
    build.desc.bodies.front().parent = -1;
    if (overrides.friction >= 0.0f) {
        build.desc.friction = overrides.friction;
    }
    if (overrides.jointFriction >= 0.0f) {
        build.desc.jointFriction = overrides.jointFriction;
    }
    if (overrides.driveTorque >= 0.0f) {
        build.desc.driveTorque = overrides.driveTorque;
    }
    *out = std::move(build);
    return true;
}

} // namespace stok
