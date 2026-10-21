#pragma once

#include "stok/core/export.hpp"
#include "stok/scene/reflection.hpp"
#include "stok/scene/world.hpp"

#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

// Scene files (Task 4.5a, decision 028): a World saved to JSON and loaded back, driven only by the reflection registry.
//
//   { "format": "stok.scene", "version": 1,
//     "entities": [ { "id": "<guid>", "parent": "<guid>", "index": 0,
//                     "components": { "Name": { "value": "Crate" }, "Transform": { "position": [0, 1, 0], ... } } }, ... ] }
//
// Entities are sorted by id (GUID), components by name, and every field of a component is written, so saving the same world twice, or
// loading a file and saving it again, gives the same bytes. `parent` and `index` (the position among the parent's children) restore the
// hierarchy; an entity reference (an Entity field) is written as the GUID of the entity it points to (null = no entity); a Guid field is its
// 32 hex digits (null for the null GUID); an enum is its name; floats are written in their shortest round-trip form.
// Components the registry does not know are kept as raw text in UnknownComponents and written back unchanged (one warning per name on load),
// so a scene saved by a build that has more components (a game's own) survives a round trip through the plain player.
// The derived data (WorldTransform, tags like TransformDirty) is not saved; the transform systems recompute it.
// Errors name the file, the entity, the component and the field. Nothing is created when a file fails to load.

namespace stok {

class FrameStats;

inline constexpr const char *SCENE_FORMAT = "stok.scene";
inline constexpr int SCENE_VERSION = 1;

// Components in a file that this registry has no description for: name -> the component's JSON text.
struct UnknownComponents {
    std::map<std::string, std::string> byName;
};

struct SceneLoadOptions {
    // Give every loaded entity a new GUID (references inside the file follow); used when the same file is instantiated more than once.
    bool freshIds = false;
    // Loaded root entities (those without a parent in the file) become children of this entity, if it is not NULL_ENTITY.
    Entity parent = entt::null;
};

struct SceneLoadResult {
    std::vector<Entity> entities; // every created entity, in file order
    std::vector<Entity> roots;    // the ones without a parent in the file, in file order
    int unknownComponents = 0;
};

struct SceneStats {
    int64_t saves = 0, loads = 0, loadFailures = 0;
    int64_t entitiesSaved = 0, entitiesLoaded = 0;
};

// Gives an IdComponent to every entity that has none (random GUIDs). saveScene does this first.
STOK_API void ensureEntityIds(World &world);

// The scene as text; `world` may get IdComponents (ensureEntityIds). Entities for which `include` returns false are left out together
// with their subtrees (a runtime-only camera rig, say); null = all.
STOK_API std::string saveSceneToString(World &world, const TypeRegistry &registry, const std::function<bool(const World &, Entity)> &include = {});
// Writes the file atomically (temp file + rename), creating the folder. False and a message on failure.
STOK_API bool saveSceneToFile(World &world, const TypeRegistry &registry, const std::filesystem::path &path, std::string *error,
                              const std::function<bool(const World &, Entity)> &include = {});

// `source` names the text in error messages (a file name). On failure returns false, fills `error` and leaves the world untouched.
STOK_API bool loadSceneFromString(World &world, const TypeRegistry &registry, std::string_view text, std::string_view source,
                                  const SceneLoadOptions &options, SceneLoadResult *result, std::string *error);
STOK_API bool loadSceneFromFile(World &world, const TypeRegistry &registry, const std::filesystem::path &path, const SceneLoadOptions &options,
                                SceneLoadResult *result, std::string *error);

// Prefabs (Task 4.5b): a `.prefab` is a scene file with exactly one root entity. Saving writes `root` and its descendants (the root without a
// parent). Instantiating loads the file with fresh GUIDs (references inside it follow) as a new last-linked child of `parent` (NULL = a root
// entity) and returns the new root. A file with no or several roots fails and creates nothing.
STOK_API std::string savePrefabToString(World &world, const TypeRegistry &registry, Entity root);
STOK_API bool savePrefabToFile(World &world, const TypeRegistry &registry, Entity root, const std::filesystem::path &path, std::string *error);
STOK_API bool instantiatePrefabFromString(World &world, const TypeRegistry &registry, std::string_view text, std::string_view source, Entity parent,
                                          Entity *root, std::string *error);
STOK_API bool instantiatePrefabFromFile(World &world, const TypeRegistry &registry, const std::filesystem::path &path, Entity parent, Entity *root,
                                        std::string *error);

STOK_API SceneStats sceneSerializationStats();
STOK_API void publishSceneSerializationStats(FrameStats &out); // scene.file.saves, .loads, .load_failures, .entities_saved, .entities_loaded

} // namespace stok
