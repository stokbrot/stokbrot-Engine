#pragma once

#include "stok/core/export.hpp"
#include "stok/scene/components.hpp"

#include <vector>

// Transforms and hierarchy (Task 4.2).
//
//   Entity parent = world.create(), child = world.create();
//   world.registry().emplace<Transform>(parent, Transform{.position = {1, 0, 0}});
//   world.registry().emplace<Transform>(child, Transform{.position = {0, 2, 0}});
//   setParent(world, child, parent);            // keepWorld = false: the child's local transform stays as it is
//   registerTransformSystems(world);            // once, before other systems of the same stages
//   // every tick and frame the systems recompute only what changed: the child's world position is now (1, 2, 0)
//
// Change detection: the update compares every non-static Transform with the one its WorldTransform was computed from, so writing
// `transform.position = ...` is enough, nothing has to be marked. Dirty entities are recomputed top-down together with their whole
// subtree; entities whose local transform and ancestors did not change are not touched.

namespace stok {

// Makes `child` a child of `parent` (NULL_ENTITY: a root). Refuses (returns false) a cycle (parent is the child or one of its
// descendants) and dead entities. keepWorld: the local transform is changed so the world transform stays; this first brings the
// world matrices up to date. A new child becomes the FIRST child of its parent.
STOK_API bool setParent(World &world, Entity child, Entity parent, bool keepWorld = false);

STOK_API Entity parentOf(const World &world, Entity entity);                       // NULL_ENTITY for roots
STOK_API std::vector<Entity> childrenOf(const World &world, Entity entity);        // first child first
STOK_API bool isDescendantOf(const World &world, Entity entity, Entity ancestor);  // entity is below ancestor (not equal)

// Recomputes the world matrices of everything that changed and returns how many were recomputed. Entities with a Transform
// but no WorldTransform get one. Counts into `scene.transforms.updated`.
STOK_API int64_t updateTransforms(World &world);

// previous = world for every non-static entity, so the motion of the next tick can be interpolated.
STOK_API void snapshotTransforms(World &world);

// Adds the systems: PreSimulation "transform_snapshot", PostSimulation "transform_update" and Extraction "transform_update_frame"
// (the last one catches what Presentation systems moved; register it before the system that builds the render list).
STOK_API void registerTransformSystems(World &world);

// The world matrix `alpha` of the way from `previous` (0) to `world` (1): position and scale lerp, rotation slerps. Exactly `previous` at
// 0, exactly `world` at 1 and whenever the entity did not move in the tick.
STOK_API glm::mat4 interpolateWorld(const WorldTransform &transform, float alpha);

// Composes position, rotation and scale into a matrix, and splits a matrix back (no shear, positive determinant assumed).
STOK_API glm::mat4 toMatrix(const Transform &transform);
STOK_API Transform fromMatrix(const glm::mat4 &matrix);

} // namespace stok
