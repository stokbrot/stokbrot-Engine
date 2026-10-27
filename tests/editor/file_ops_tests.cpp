#include "file_ops.hpp"

#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>

using namespace stok::editor;
namespace fs = std::filesystem;

namespace {

fs::path scratchFolder(const char *name) {
    const fs::path folder = fs::temp_directory_path() / "stok_file_ops_tests" / name;
    fs::remove_all(folder);
    fs::create_directories(folder);
    return folder;
}

void touch(const fs::path &file) {
    std::ofstream(file) << "x";
}

} // namespace

TEST_CASE("renameAssetFiles moves the file and its meta and keeps the extension") {
    const fs::path folder = scratchFolder("rename");
    touch(folder / "old.png");
    touch(folder / "old.png.meta");
    fs::path renamed;
    std::string error;
    CHECK(renameAssetFiles(folder / "old.png", "fresh", &renamed, &error));
    CHECK(renamed == folder / "fresh.png");
    CHECK(fs::exists(folder / "fresh.png"));
    CHECK(fs::exists(folder / "fresh.png.meta"));
    CHECK_FALSE(fs::exists(folder / "old.png"));
    CHECK_FALSE(fs::exists(folder / "old.png.meta"));
}

TEST_CASE("renameAssetFiles refuses bad names and existing targets") {
    const fs::path folder = scratchFolder("refuse");
    touch(folder / "a.png");
    touch(folder / "b.png");
    std::string error;
    CHECK_FALSE(renameAssetFiles(folder / "a.png", "", nullptr, &error));
    CHECK_FALSE(renameAssetFiles(folder / "a.png", "sub/x", nullptr, &error));
    CHECK_FALSE(renameAssetFiles(folder / "a.png", "..", nullptr, &error));
    CHECK_FALSE(renameAssetFiles(folder / "a.png", "b", nullptr, &error));
    CHECK(error.find("exists") != std::string::npos);
    CHECK(fs::exists(folder / "a.png"));
}

TEST_CASE("moveToRecycleBin reports a missing file") {
    std::string error;
    CHECK_FALSE(moveToRecycleBin(fs::temp_directory_path() / "stok_no_such_file_424242", &error));
    CHECK_FALSE(error.empty());
}
