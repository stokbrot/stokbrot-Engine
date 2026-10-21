#include "stok/scene/transform.hpp"

#include "scene/scene_log.hpp"
#include "stok/core/profile.hpp"

namespace stok {

glm::mat4 toMatrix(const Transform &transform) {
    glm::mat4 m = glm::mat4_cast(transform.rotation);
    m[0] *= transform.scale.x;
    m[1] *= transform.scale.y;
    m[2] *= transform.scale.z;
    m[3] = glm::vec4(transform.position, 1.0f);
    return m;
}

Transform fromMatrix(const glm::mat4 &matrix) {
    Transform t;
    t.position = glm::vec3(matrix[3]);
    glm::vec3 axes[3] = {glm::vec3(matrix[0]), glm::vec3(matrix[1]), glm::vec3(matrix[2])};
    t.scale = {glm::length(axes[0]), glm::length(axes[1]), glm::length(axes[2])};
    for (int i = 0; i < 3; ++i) {
        if (t.scale[i] > 0.0f) {
            axes[i] /= t.scale[i];
        }
    }
    t.rotation = glm::normalize(glm::quat_cast(glm::mat3(axes[0], axes[1], axes[2])));
    return t;
}

glm::mat4 interpolateWorld(const WorldTransform &transform, float alpha) {
    if (transform.previous == transform.world || alpha >= 1.0f) {
        return transform.world;
    }
    if (alpha <= 0.0f) {
        return transform.previous;
    }
    const Transform a = fromMatrix(transform.previous);
    const Transform b = fromMatrix(transform.world);
    Transform t;
    t.position = glm::mix(a.position, b.position, alpha);
    t.scale = glm::mix(a.scale, b.scale, alpha);
    t.rotation = glm::slerp(a.rotation, b.rotation, alpha);
    return toMatrix(t);
}

Entity parentOf(const World &world, Entity entity) {
    const Hierarchy *h = world.registry().try_get<Hierarchy>(entity);
    return h ? h->parent : Entity{entt::null};
}

std::vector<Entity> childrenOf(const World &world, Entity entity) {
    std::vector<Entity> children;
    const Hierarchy *h = world.registry().try_get<Hierarchy>(entity);
    for (Entity c = h ? h->firstChild : Entity{entt::null}; c != entt::null; c = world.registry().get<Hierarchy>(c).nextSibling) {
        children.push_back(c);
    }
    return children;
}

bool isDescendantOf(const World &world, Entity entity, Entity ancestor) {
    for (Entity p = parentOf(world, entity); p != entt::null; p = parentOf(world, p)) {
        if (p == ancestor) {
            return true;
        }
    }
    return false;
}

bool setParent(World &world, Entity child, Entity parent, bool keepWorld) {
    entt::registry &reg = world.registry();
    if (!reg.valid(child) || (parent != entt::null && !reg.valid(parent))) {
        STOK_LOG_ERROR(Scene, "setParent: dead entity");
        return false;
    }
    if (parent == child || (parent != entt::null && isDescendantOf(world, parent, child))) {
        STOK_LOG_ERROR(Scene, "setParent: refused, it would make an entity its own ancestor");
        return false;
    }
    if (parentOf(world, child) == parent) {
        return true;
    }

    glm::mat4 childWorld{1.0f};
    if (keepWorld) {
        updateTransforms(world);
        if (const WorldTransform *wt = reg.try_get<WorldTransform>(child)) {
            childWorld = wt->world;
        }
    }

    // unlink from the old parent
    if (const Hierarchy *old = reg.try_get<Hierarchy>(child); old && old->parent != entt::null) {
        const Hierarchy h = *old;
        if (h.prevSibling != entt::null) {
            reg.get<Hierarchy>(h.prevSibling).nextSibling = h.nextSibling;
        } else {
            reg.get<Hierarchy>(h.parent).firstChild = h.nextSibling;
        }
        if (h.nextSibling != entt::null) {
            reg.get<Hierarchy>(h.nextSibling).prevSibling = h.prevSibling;
        }
    }

    // link as the first child of the new parent (components are added first: emplacing may move the storage)
    (void)reg.get_or_emplace<Hierarchy>(child);
    if (parent != entt::null) {
        (void)reg.get_or_emplace<Hierarchy>(parent);
    }
    Hierarchy &c = reg.get<Hierarchy>(child);
    c.parent = parent;
    c.prevSibling = entt::null;
    c.nextSibling = entt::null;
    if (parent != entt::null) {
        Hierarchy &p = reg.get<Hierarchy>(parent);
        c.nextSibling = p.firstChild;
        if (p.firstChild != entt::null) {
            reg.get<Hierarchy>(p.firstChild).prevSibling = child;
        }
        p.firstChild = child;
    }

    if (keepWorld) {
        glm::mat4 parentWorld{1.0f};
        if (parent != entt::null) {
            if (const WorldTransform *pw = reg.try_get<WorldTransform>(parent)) {
                parentWorld = pw->world;
            }
        }
        reg.emplace_or_replace<Transform>(child, fromMatrix(glm::inverse(parentWorld) * childWorld));
    }
    reg.emplace_or_replace<TransformDirty>(child);
    return true;
}

namespace {

// Recomputes `entity` from its parent's world matrix, then its children; returns how many were recomputed.
int64_t recomputeSubtree(entt::registry &reg, Entity entity, const glm::mat4 &parentWorld) {
    WorldTransform &wt = reg.get_or_emplace<WorldTransform>(entity);
    const Transform *local = reg.try_get<Transform>(entity);
    wt.applied = local ? *local : Transform{};
    wt.world = parentWorld * toMatrix(wt.applied);
    if (!wt.computed) {
        wt.previous = wt.world;
        wt.computed = true;
    }
    reg.remove<TransformDirty>(entity);
    const glm::mat4 world = wt.world; // children may add components and move the storage
    int64_t count = 1;
    if (const Hierarchy *h = reg.try_get<Hierarchy>(entity)) {
        for (Entity c = h->firstChild; c != entt::null; c = reg.get<Hierarchy>(c).nextSibling) {
            count += recomputeSubtree(reg, c, world);
        }
    }
    return count;
}

} // namespace

int64_t updateTransforms(World &world) {
    STOK_PROFILE_ZONE("updateTransforms");
    entt::registry &reg = world.registry();

    // new entities are dirty; changed local transforms become dirty
    std::vector<Entity> fresh;
    for (const Entity e : reg.view<Transform>(entt::exclude<WorldTransform>)) {
        fresh.push_back(e);
    }
    for (const Entity e : fresh) {
        reg.emplace<WorldTransform>(e);
        reg.emplace_or_replace<TransformDirty>(e);
    }
    std::vector<Entity> changed;
    for (auto [e, transform, wt] : reg.view<Transform, WorldTransform>(entt::exclude<Static, TransformDirty>).each()) {
        if (!(transform == wt.applied)) {
            changed.push_back(e);
        }
    }
    for (const Entity e : changed) {
        reg.emplace<TransformDirty>(e);
    }

    std::vector<Entity> dirty;
    for (const Entity e : reg.view<TransformDirty>()) {
        dirty.push_back(e);
    }
    int64_t updated = 0;
    for (const Entity e : dirty) {
        if (!reg.all_of<TransformDirty>(e)) {
            continue; // already recomputed as part of an ancestor's subtree
        }
        const Entity parent = parentOf(world, e);
        bool ancestorDirty = false;
        for (Entity p = parent; p != entt::null; p = parentOf(world, p)) {
            if (reg.all_of<TransformDirty>(p)) {
                ancestorDirty = true;
                break;
            }
        }
        if (ancestorDirty) {
            continue; // the ancestor's pass reaches it
        }
        glm::mat4 parentWorld{1.0f};
        if (parent != entt::null) {
            if (const WorldTransform *pw = reg.try_get<WorldTransform>(parent)) {
                parentWorld = pw->world;
            }
        }
        updated += recomputeSubtree(reg, e, parentWorld);
    }
    world.countTransformUpdates(updated);
    return updated;
}

void snapshotTransforms(World &world) {
    STOK_PROFILE_ZONE("snapshotTransforms");
    for (auto [e, wt] : world.registry().view<WorldTransform>(entt::exclude<Static>).each()) {
        wt.previous = wt.world;
    }
}

void registerTransformSystems(World &world) {
    world.addSystem(Stage::PreSimulation, "transform_snapshot", [](World &w, const StageContext &) { snapshotTransforms(w); });
    world.addSystem(Stage::PostSimulation, "transform_update", [](World &w, const StageContext &) { updateTransforms(w); });
    world.addSystem(Stage::Extraction, "transform_update_frame", [](World &w, const StageContext &) { updateTransforms(w); });
}

} // namespace stok
