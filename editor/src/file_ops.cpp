#include "file_ops.hpp"

#include "stok/core/log.hpp"
#include "stok/core/profile.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <shellapi.h>
#endif

#include <system_error>

STOK_DECLARE_LOG_CATEGORY(Editor)

namespace stok::editor {

namespace fs = std::filesystem;

bool moveToRecycleBin(const fs::path &path, std::string *error) {
    STOK_PROFILE_ZONE("move to recycle bin");
    std::error_code ec;
    if (!fs::exists(path, ec)) {
        if (error) {
            *error = "The file does not exist: " + path.string();
        }
        return false;
    }
#ifdef _WIN32
    std::wstring from = fs::absolute(path, ec).make_preferred().wstring();
    from.push_back(L'\0'); // the API wants a list that ends with two nulls
    SHFILEOPSTRUCTW operation{};
    operation.wFunc = FO_DELETE;
    operation.pFrom = from.c_str();
    operation.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT;
    const int result = SHFileOperationW(&operation);
    if (result != 0 || operation.fAnyOperationsAborted) {
        if (error) {
            *error = "Windows could not move " + path.string() + " to the Recycle Bin (code " +
                     std::to_string(result) + ").";
        }
        return false;
    }
#else
    fs::remove_all(path, ec);
    if (ec) {
        if (error) {
            *error = "Cannot delete " + path.string() + ": " + ec.message();
        }
        return false;
    }
#endif
    STOK_LOG_INFO(Editor, "moved {} to the recycle bin", path.generic_string());
    return true;
}

bool renameAssetFiles(const fs::path &source, const std::string &newName, fs::path *renamed,
                      std::string *error) {
    const auto fail = [&](std::string text) {
        if (error) {
            *error = std::move(text);
        }
        return false;
    };
    if (newName.empty() || newName.find_first_of("/\\:") != std::string::npos ||
        newName.find("..") != std::string::npos) {
        return fail("The name must be a file name without a folder.");
    }
    const fs::path target = source.parent_path() / (newName + source.extension().string());
    std::error_code ec;
    if (target == source) {
        return fail("That is the current name.");
    }
    if (fs::exists(target, ec) || fs::exists(target.string() + ".meta", ec)) {
        return fail("A file with that name exists already.");
    }
    fs::rename(source, target, ec);
    if (ec) {
        return fail("Cannot rename: " + ec.message());
    }
    const fs::path meta = source.string() + ".meta";
    if (fs::exists(meta, ec)) {
        fs::rename(meta, target.string() + ".meta", ec);
        if (ec) {
            fs::rename(target, source, ec); // keep the pair together
            return fail("Cannot rename the .meta file: " + ec.message());
        }
    }
    if (renamed) {
        *renamed = target;
    }
    return true;
}

} // namespace stok::editor
