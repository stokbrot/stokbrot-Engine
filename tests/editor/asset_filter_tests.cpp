// The Assets panel's filtering (Task 6.6): by part of the file name, ignoring case, and by type. No window and no GPU.
#include "asset_filter.hpp"

#include <doctest/doctest.h>

namespace {

using namespace stok;
using namespace stok::editor;

std::vector<AssetRecord> sampleRecords() {
    std::vector<AssetRecord> records(4);
    records[0].path = "project://assets/props/Crate.gltf";
    records[0].type = AssetType::Model;
    records[1].path = "project://assets/props/crate_albedo.png";
    records[1].type = AssetType::Texture;
    records[2].path = "project://assets/ground.png";
    records[2].type = AssetType::Texture;
    records[3].path = "project://assets/wood.mat";
    records[3].type = AssetType::Material;
    return records;
}

} // namespace

TEST_CASE("Asset filter: the file name of a virtual path") {
    CHECK(assetFileName("project://assets/props/crate.png") == "crate.png");
    CHECK(assetFileName("crate.png") == "crate.png");
    CHECK(assetFileName("project://assets/") == "");
}

TEST_CASE("Asset filter: text matches the file name only, ignoring case") {
    const std::vector<AssetRecord> records = sampleRecords();
    CHECK(filterAssets(records, "", std::nullopt).size() == 4);
    const auto crates = filterAssets(records, "CRATE", std::nullopt);
    REQUIRE(crates.size() == 2);
    CHECK(crates[0] == &records[0]); // the order of the records is kept
    CHECK(crates[1] == &records[1]);
    CHECK(filterAssets(records, "props", std::nullopt).empty()); // a folder name is not the file name
    CHECK(filterAssets(records, "nothing", std::nullopt).empty());
}

TEST_CASE("Asset filter: the type narrows the text") {
    const std::vector<AssetRecord> records = sampleRecords();
    CHECK(filterAssets(records, "", AssetType::Texture).size() == 2);
    CHECK(filterAssets(records, "", AssetType::Material).size() == 1);
    const auto both = filterAssets(records, "crate", AssetType::Texture);
    REQUIRE(both.size() == 1);
    CHECK(both[0] == &records[1]);
}
