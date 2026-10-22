#pragma once

#include "stok/asset/asset_database.hpp"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace stok::editor {

// The file name of a virtual path ("project://assets/props/crate.png" -> "crate.png").
std::string assetFileName(std::string_view path);

// The records whose file name contains `text` (case-insensitive; empty = all) and, if `type` is given, that have this type, in the order they are in.
std::vector<const AssetRecord *> filterAssets(const std::vector<AssetRecord> &records, std::string_view text, std::optional<AssetType> type);

} // namespace stok::editor
