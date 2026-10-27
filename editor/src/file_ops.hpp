#pragma once

#include <filesystem>
#include <string>

namespace stok::editor {

// Moves a file to the Windows Recycle Bin, so a delete from the editor can be undone in Explorer. Other
// platforms have no bin here: the file is removed. False and a message in `error` on failure.
bool moveToRecycleBin(const std::filesystem::path &path, std::string *error);

// Renames an asset source file inside its folder together with its ".meta" (the GUID stays, so every
// reference keeps working). `newName` is a bare file name: no folder, and the extension stays. The
// new name is returned in `renamed` (the path of the source) on success.
bool renameAssetFiles(const std::filesystem::path &source, const std::string &newName,
                      std::filesystem::path *renamed, std::string *error);

} // namespace stok::editor
