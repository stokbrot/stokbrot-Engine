#pragma once

#include "stok/core/export.hpp"

#include <string>
#include <string_view>

// Prefab instances and overrides (Task 13.5, decision 128). The root of an instance of a prefab file carries `PrefabInstance`
// (`source` = the virtual path of the .prefab, e.g. "project://assets/crate.prefab"). The text functions below work on prefab text
// (the format of savePrefabToString) and need no world.

namespace stok {

struct PrefabInstance {
    std::string source;
};

// `instance` is the text of an instance (savePrefabToString of its root) and `oldPrefab` the prefab it was made from. The result is
// `newPrefab` with the overrides of the instance on top: every field of every component that differs from `oldPrefab` at the same place in
// the hierarchy (the same child-index path), components the instance added or removed, and the root Transform and Name. Children the
// instance added are not kept. Empty text (reason in `error`) if one of the texts is not a prefab.
STOK_API std::string mergePrefabOverrides(std::string_view oldPrefab, std::string_view newPrefab, std::string_view instance, std::string *error);

// The prefab text with the root `PrefabInstance` set to `source`, or removed when `source` is empty.
STOK_API std::string setPrefabInstanceSource(std::string_view prefabText, std::string_view source, std::string *error);

// How many fields of `instance` differ from `oldPrefab` (what mergePrefabOverrides would keep); -1 for bad text.
STOK_API int countPrefabOverrides(std::string_view oldPrefab, std::string_view instance);

} // namespace stok
