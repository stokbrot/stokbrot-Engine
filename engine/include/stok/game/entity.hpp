#pragma once

#include "stok/game/gameplay.hpp"
#include "stok/scene/components.hpp"

#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cmath>
#include <string>
#include <type_traits>
#include <string_view>
#include <utility>
#include <vector>

// game::Entity (decision 117): the handle a behaviour hook gets as `self`, and what game code uses for any other entity. A value (world pointer +
// entt id), cheap to copy, never owns anything. Every method is inline: the transform ones read and write the Transform component directly (no
// call into the engine library), the rest forward to the gameplay façade of stok/game/gameplay.hpp. world() gives the full stok::World.
// Positions and rotations are LOCAL (relative to the parent), like the façade's. Rotation: right-handed, Y up, forward is -Z, angles in degrees.

#if defined(_MSC_VER)
#define STOK_FORCE_INLINE __forceinline
#else
#define STOK_FORCE_INLINE inline __attribute__((always_inline))
#endif
// In front of a statement: inline every call in it (the hooks of a behaviour component are called from a tight loop, decision 117).
#if defined(_MSC_VER) && !defined(__clang__)
#define STOK_FORCE_INLINE_CALLS [[msvc::forceinline_calls]]
#else
#define STOK_FORCE_INLINE_CALLS
#endif

namespace stok::game {

class Entity {
  public:
    // The pool of Transform components. A behaviour loop (behaviour.hpp) looks it up once and hands it to every Entity it creates, so the
    // transform helpers below skip the registry's per-call pool lookup (a hash lookup the compiler cannot hoist out of the loop).
    using TransformPool = std::remove_reference_t<decltype(std::declval<entt::registry &>().storage<Transform>())>;

    Entity() = default;
    Entity(World &world, stok::Entity entity) : world_(&world), entity_(entity) {}
    Entity(World &world, stok::Entity entity, TransformPool *transforms) : world_(&world), entity_(entity), transforms_(transforms) {}
    Entity(World &world, EntityId id) : world_(&world), entity_(id == NO_ENTITY ? entt::null : static_cast<stok::Entity>(id)) {}

    // ---- identity
    STOK_FORCE_INLINE bool valid() const { return world_ != nullptr && entity_ != entt::null && world_->valid(entity_); }
    explicit operator bool() const { return valid(); }
    bool operator==(const Entity &other) const { return world_ == other.world_ && entity_ == other.entity_; }
    bool operator!=(const Entity &other) const { return !(*this == other); }
    STOK_FORCE_INLINE EntityId id() const { return entity_ == entt::null ? NO_ENTITY : static_cast<EntityId>(entity_); }
    STOK_FORCE_INLINE stok::Entity raw() const { return entity_; }
    World &world() const { return *world_; } // must not be called on a default-constructed Entity
    std::string name() const {
        const Name *n = tryGet<Name>();
        return n ? n->value : std::string();
    }
    void destroy() const {
        if (valid()) {
            world_->destroy(entity_);
        }
    }

    // ---- components (any component, also the engine's: MeshRenderer, Light, ...)
    template <class T>
    STOK_FORCE_INLINE bool has() const {
        return tryGet<T>() != nullptr;
    }
    template <class T>
    STOK_FORCE_INLINE T *tryGet() const {
        // No valid() first: the pool lookup already compares the entity's version, so a destroyed entity finds nothing (and this is the hot path).
        if constexpr (std::is_same_v<std::remove_const_t<T>, Transform>) {
            if (transforms_ != nullptr) {
                return entity_ != entt::null && transforms_->contains(entity_) ? &transforms_->get(entity_) : nullptr;
            }
        }
        return world_ != nullptr && entity_ != entt::null ? world_->registry().try_get<T>(entity_) : nullptr;
    }
    template <class T>
    STOK_FORCE_INLINE T &get() const { // the component must exist (STOK_ASSERT-free: same contract as entt)
        if constexpr (std::is_same_v<std::remove_const_t<T>, Transform>) {
            if (transforms_ != nullptr) {
                return transforms_->get(entity_);
            }
        }
        return world_->registry().get<T>(entity_);
    }
    template <class T, class... Args>
    STOK_FORCE_INLINE decltype(auto) add(Args &&...args) const { // T& (void for an empty component, as in entt)
        return world_->registry().emplace_or_replace<T>(entity_, std::forward<Args>(args)...);
    }
    template <class T>
    void remove() const {
        if (valid()) {
            world_->registry().remove<T>(entity_);
        }
    }

    // ---- hierarchy
    Entity parent() const {
        const Hierarchy *h = tryGet<Hierarchy>();
        return h && h->parent != entt::null ? Entity(*world_, h->parent) : Entity();
    }
    std::vector<Entity> children() const {
        std::vector<Entity> out;
        const Hierarchy *h = tryGet<Hierarchy>();
        for (stok::Entity c = h ? h->firstChild : static_cast<stok::Entity>(entt::null); c != entt::null;) {
            out.emplace_back(*world_, c);
            const Hierarchy *ch = world_->registry().try_get<Hierarchy>(c);
            c = ch ? ch->nextSibling : static_cast<stok::Entity>(entt::null);
        }
        return out;
    }

    // ---- physics (Task 13.3d; need the program's physics backend, a dead or non-physical entity gives false / nullopt)
    std::optional<CharacterInfo> characterState() const { return valid() ? ::stok::game::characterState(*world_, id()) : std::nullopt; }
    bool moveCharacter(const glm::vec3 &velocity) const { return valid() && ::stok::game::moveCharacter(*world_, id(), velocity); }
    bool teleport(const glm::vec3 &position) const { return valid() && ::stok::game::teleport(*world_, id(), position); }
    bool setVelocity(const glm::vec3 &velocity) const { return valid() && ::stok::game::setVelocity(*world_, id(), velocity); }
    std::optional<glm::vec3> velocity() const { return valid() ? ::stok::game::velocity(*world_, id()) : std::nullopt; }
    bool addImpulse(const glm::vec3 &impulse) const { return valid() && ::stok::game::addImpulse(*world_, id(), impulse); }
    bool addForce(const glm::vec3 &force) const { return valid() && ::stok::game::addForce(*world_, id(), force); }

    // ---- transform
    STOK_FORCE_INLINE glm::vec3 position() const {
        const Transform *t = tryGet<Transform>();
        return t ? t->position : glm::vec3(0.0f);
    }
    STOK_FORCE_INLINE void setPosition(const glm::vec3 &p) const {
        if (Transform *t = tryGet<Transform>()) {
            t->position = p;
        }
    }
    STOK_FORCE_INLINE void move(const glm::vec3 &delta) const {
        if (Transform *t = tryGet<Transform>()) {
            t->position += delta;
        }
    }
    STOK_FORCE_INLINE glm::quat rotation() const {
        const Transform *t = tryGet<Transform>();
        return t ? t->rotation : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
    }
    STOK_FORCE_INLINE void setRotation(const glm::quat &q) const {
        if (Transform *t = tryGet<Transform>()) {
            t->rotation = q;
        }
    }
    // Turns around one of the entity's own axes by `degrees` (local space, like Unity's Rotate).
    STOK_FORCE_INLINE void rotate(const glm::vec3 &axis, float degrees) const {
        if (Transform *t = tryGet<Transform>()) {
            // glm::angleAxis, the product and the normalisation written out: plain float math the optimiser folds when the axis is a constant
            // (rotateY), where the glm calls stay calls inside a big loop (measured in tests/game/behaviour_tests.cpp, decision 117).
            const float half = glm::radians(degrees) * 0.5f;
            const float s = std::sin(half);
            const float bw = std::cos(half), bx = axis.x * s, by = axis.y * s, bz = axis.z * s;
            const glm::quat a = t->rotation;
            float w = a.w * bw - a.x * bx - a.y * by - a.z * bz;
            float x = a.w * bx + a.x * bw + a.y * bz - a.z * by;
            float y = a.w * by - a.x * bz + a.y * bw + a.z * bx;
            float z = a.w * bz + a.x * by - a.y * bx + a.z * bw;
            const float lengthSquared = w * w + x * x + y * y + z * z;
            if (lengthSquared > 0.0f) {
                const float inverse = 1.0f / std::sqrt(lengthSquared);
                w *= inverse;
                x *= inverse;
                y *= inverse;
                z *= inverse;
            }
            t->rotation = glm::quat(w, x, y, z);
        }
    }
    STOK_FORCE_INLINE void rotateX(float degrees) const { rotate(glm::vec3(1.0f, 0.0f, 0.0f), degrees); }
    STOK_FORCE_INLINE void rotateY(float degrees) const { rotate(glm::vec3(0.0f, 1.0f, 0.0f), degrees); }
    STOK_FORCE_INLINE void rotateZ(float degrees) const { rotate(glm::vec3(0.0f, 0.0f, 1.0f), degrees); }
    // Faces `target` (a point), keeping the head up. Nothing if the entity is already there.
    void lookAt(const glm::vec3 &target) const {
        Transform *t = tryGet<Transform>();
        if (t == nullptr) {
            return;
        }
        const glm::vec3 d = target - t->position;
        const float length = glm::length(d);
        if (length < 1e-6f) {
            return;
        }
        const glm::vec3 dir = d / length;
        const glm::vec3 up = std::abs(dir.y) > 0.999f ? glm::vec3(0.0f, 0.0f, -1.0f) : glm::vec3(0.0f, 1.0f, 0.0f);
        t->rotation = glm::quatLookAtRH(dir, up);
    }
    STOK_FORCE_INLINE glm::vec3 forward() const { return rotation() * glm::vec3(0.0f, 0.0f, -1.0f); }
    STOK_FORCE_INLINE glm::vec3 right() const { return rotation() * glm::vec3(1.0f, 0.0f, 0.0f); }
    STOK_FORCE_INLINE glm::vec3 up() const { return rotation() * glm::vec3(0.0f, 1.0f, 0.0f); }
    STOK_FORCE_INLINE glm::vec3 scale() const {
        const Transform *t = tryGet<Transform>();
        return t ? t->scale : glm::vec3(1.0f);
    }
    STOK_FORCE_INLINE void setScale(const glm::vec3 &s) const {
        if (Transform *t = tryGet<Transform>()) {
            t->scale = s;
        }
    }
    STOK_FORCE_INLINE void setScale(float s) const { setScale(glm::vec3(s)); }
    float distanceTo(const Entity &other) const { return glm::distance(position(), other.position()); }
    float distanceTo(const glm::vec3 &point) const { return glm::distance(position(), point); }

    // ---- the world around it (façade shortcuts; anything else: ::stok::game::xyz(world(), ...))
    Entity find(std::string_view entityName) const { return Entity(*world_, ::stok::game::find(*world_, entityName)); }
    Entity spawn(std::string_view entityName, const glm::vec3 &at) const { return Entity(*world_, ::stok::game::spawn(*world_, entityName, at)); }
    // Sends a game event to `target`: its behaviours' event(self, name) hook and handlers registered with onEvent run at once.
    void send(const std::string &eventName, const Entity &target) const { ::stok::game::emit(*world_, eventName, target.id()); }
    // The same event with this entity as subject.
    void emit(const std::string &eventName) const { ::stok::game::emit(*world_, eventName, id()); }
    bool down(std::string_view action) const { return ::stok::game::actionDown(*world_, action); }
    bool pressed(std::string_view action) const { return ::stok::game::actionPressed(*world_, action); }
    bool released(std::string_view action) const { return ::stok::game::actionReleased(*world_, action); }
    float axis(std::string_view action) const { return ::stok::game::actionAxis(*world_, action); }
    glm::vec2 axis2(std::string_view action) const { return ::stok::game::actionAxis2(*world_, action); }
    // Timers: the callback runs once after / every `seconds` of game time. Cancelled by a code reload (start() runs again and sets them up again).
    TimerId after(double seconds, std::function<void()> callback) const { return ::stok::game::after(*world_, seconds, std::move(callback)); }
    TimerId every(double seconds, std::function<void()> callback) const { return ::stok::game::every(*world_, seconds, std::move(callback)); }
    void playSound(std::string_view soundName) const { ::stok::game::playSound(*world_, soundName, position()); }
    std::optional<RayHit> raycast(const glm::vec3 &direction, float maxDistance) const {
        return ::stok::game::raycast(*world_, position(), direction, maxDistance, id());
    }
    double time() const { return ::stok::game::time(*world_); }

  private:
    World *world_ = nullptr;
    stok::Entity entity_ = entt::null;
    TransformPool *transforms_ = nullptr;
};

} // namespace stok::game
