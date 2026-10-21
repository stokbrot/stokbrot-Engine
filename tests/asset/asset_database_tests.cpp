#include "stok/asset/asset_database.hpp"
#include "stok/core/vfs.hpp"

#include <doctest/doctest.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

// A fresh project folder per test case, mounted as project:// (writable).
struct Project {
    fs::path root;
    stok::Vfs vfs;

    explicit Project(const std::string &name) : root(fs::temp_directory_path() / "stok_tests" / "asset" / name) {
        std::error_code ec;
        fs::remove_all(root, ec);
        fs::create_directories(root);
        std::string error;
        REQUIRE_MESSAGE(vfs.mountFolder("project", root, 0, true, &error), error);
    }

    void write(const std::string &relative, const std::string &content) const {
        fs::create_directories((root / relative).parent_path());
        std::ofstream(root / relative, std::ios::binary) << content;
    }
    std::string read(const std::string &relative) const {
        std::ifstream file(root / relative, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(file), {});
    }
    bool exists(const std::string &relative) const { return fs::exists(root / relative); }
    void move(const std::string &from, const std::string &to) const {
        fs::create_directories((root / to).parent_path());
        fs::rename(root / from, root / to);
    }
    void copy(const std::string &from, const std::string &to) const {
        fs::create_directories((root / to).parent_path());
        fs::copy_file(root / from, root / to);
    }
};

const stok::AssetRecord *byPath(const stok::ScanReport &report, const std::string &path) {
    for (const stok::AssetRecord &asset : report.assets) {
        if (asset.path == path) {
            return &asset;
        }
    }
    return nullptr;
}

constexpr const char *ROOT = "project://assets";

std::string metaFor(const std::string &guid, const std::string &settings = "{}") {
    return R"({"metaVersion":1,"guid":")" + guid + R"(","importer":"texture","settings":)" + settings + "}";
}

} // namespace

TEST_CASE("AssetDb: types come from the extension, case-insensitively") {
    using stok::AssetType;
    CHECK(stok::assetTypeFromPath("a/b/crate.png") == AssetType::Texture);
    CHECK(stok::assetTypeFromPath("CRATE.JPG") == AssetType::Texture);
    CHECK(stok::assetTypeFromPath("x.hdr") == AssetType::Texture);
    CHECK(stok::assetTypeFromPath("scene.gltf") == AssetType::Model);
    CHECK(stok::assetTypeFromPath("scene.GLB") == AssetType::Model);
    CHECK(stok::assetTypeFromPath("stone.mat") == AssetType::Material);
    CHECK_FALSE(stok::assetTypeFromPath("notes.txt").has_value());
    CHECK_FALSE(stok::assetTypeFromPath("crate.png.meta").has_value());
    CHECK_FALSE(stok::assetTypeFromPath("noextension").has_value());
    CHECK_FALSE(stok::assetTypeFromPath("dir.png/file").has_value()); // the dot belongs to the folder
}

TEST_CASE("AssetDb: a missing or empty assets folder is an empty, clean database") {
    Project project("empty");
    stok::AssetDatabase database;
    const stok::ScanReport &missing = database.scan(project.vfs, ROOT, false);
    CHECK(missing.ok());
    CHECK(missing.assets.empty());
    CHECK(database.size() == 0);

    project.write("assets/readme.txt", "not an asset");
    const stok::ScanReport &empty = database.scan(project.vfs, ROOT, true);
    CHECK(empty.ok());
    CHECK(empty.assets.empty());
    CHECK(empty.sourceFiles == 0);
    CHECK_FALSE(project.exists("assets/readme.txt.meta"));
}

TEST_CASE("AssetDb: without fix a missing meta is reported and nothing is written") {
    Project project("nofix");
    project.write("assets/crate.png", "png bytes");
    stok::AssetDatabase database;
    const stok::ScanReport &report = database.scan(project.vfs, ROOT, false);
    CHECK(report.ok());
    CHECK(report.assets.empty());
    REQUIRE(report.missingMetas.size() == 1);
    CHECK(report.missingMetas[0] == "project://assets/crate.png");
    CHECK(report.createdMetas.empty());
    CHECK_FALSE(project.exists("assets/crate.png.meta"));
}

TEST_CASE("AssetDb: fix creates a meta once and a second scan changes nothing") {
    Project project("fix");
    project.write("assets/crate.png", "png bytes");
    project.write("assets/props/barrel.gltf", "{}");
    project.write("assets/props/barrel.bin", "ignored: not an asset extension");
    stok::AssetDatabase database;

    const stok::ScanReport first = database.scan(project.vfs, ROOT, true);
    CHECK(first.ok());
    CHECK(first.createdMetas.size() == 2);
    REQUIRE(first.assets.size() == 2);
    const std::string crateMeta = project.read("assets/crate.png.meta");
    const std::string barrelMeta = project.read("assets/props/barrel.gltf.meta");
    CHECK_FALSE(crateMeta.empty());
    CHECK_FALSE(project.exists("assets/props/barrel.bin.meta"));

    const auto json = nlohmann::json::parse(crateMeta);
    CHECK(json["metaVersion"] == 1);
    CHECK(json["importer"] == "texture");
    CHECK(json["settings"].is_object());
    CHECK(stok::Guid::parse(json["guid"].get<std::string>()).has_value());

    const stok::ScanReport second = database.scan(project.vfs, ROOT, true);
    CHECK(second.ok());
    CHECK(second.createdMetas.empty());
    CHECK(project.read("assets/crate.png.meta") == crateMeta);
    CHECK(project.read("assets/props/barrel.gltf.meta") == barrelMeta);
    REQUIRE(second.assets.size() == 2);
    for (size_t i = 0; i < 2; ++i) {
        CHECK(second.assets[i].guid == first.assets[i].guid);
        CHECK(second.assets[i].path == first.assets[i].path);
        CHECK(second.assets[i].hash == first.assets[i].hash);
    }
    CHECK(first.assets[0].importer == "texture");
    CHECK(first.assets[1].importer == "model");
}

TEST_CASE("AssetDb: renaming or moving a source with its meta keeps the guid") {
    Project project("rename");
    project.write("assets/crate.png", "png bytes");
    stok::AssetDatabase database;
    const stok::ScanReport before = database.scan(project.vfs, ROOT, true);
    REQUIRE(before.assets.size() == 1);
    const stok::Guid guid = before.assets[0].guid;
    const uint64_t hash = before.assets[0].hash;

    project.move("assets/crate.png", "assets/props/old/wooden_crate.png");
    project.move("assets/crate.png.meta", "assets/props/old/wooden_crate.png.meta");
    const stok::ScanReport after = database.scan(project.vfs, ROOT, true);
    CHECK(after.ok());
    CHECK(after.createdMetas.empty());
    CHECK(after.orphanMetas.empty());
    REQUIRE(after.assets.size() == 1);
    CHECK(after.assets[0].guid == guid);
    CHECK(after.assets[0].path == "project://assets/props/old/wooden_crate.png");
    CHECK(after.assets[0].hash == hash); // same content and settings: the path is not part of the hash

    const stok::AssetRecord *byGuid = database.find(guid);
    REQUIRE(byGuid != nullptr);
    CHECK(byGuid->path == "project://assets/props/old/wooden_crate.png");
    CHECK(database.findByPath("project://assets/props/old/wooden_crate.png") == byGuid);
    CHECK(database.findByPath("project://assets/crate.png") == nullptr);
    CHECK(database.find(stok::Guid{1, 2}) == nullptr);
}

TEST_CASE("AssetDb: a deleted source leaves an orphan meta that is reported, not removed") {
    Project project("orphan");
    project.write("assets/a.png", "a");
    project.write("assets/b.png", "b");
    stok::AssetDatabase database;
    database.scan(project.vfs, ROOT, true);
    fs::remove(project.root / "assets/a.png");

    for (const bool fix : {false, true}) {
        const stok::ScanReport &report = database.scan(project.vfs, ROOT, fix);
        CHECK(report.ok()); // an orphan is a warning
        REQUIRE(report.orphanMetas.size() == 1);
        CHECK(report.orphanMetas[0] == "project://assets/a.png.meta");
        CHECK(report.assets.size() == 1);
        CHECK(project.exists("assets/a.png.meta"));
    }
}

TEST_CASE("AssetDb: a copied file with its meta is a duplicate guid and is never re-assigned") {
    Project project("duplicate");
    project.write("assets/crate.png", "png bytes");
    project.write("assets/other.png", "other");
    stok::AssetDatabase database;
    database.scan(project.vfs, ROOT, true);
    const std::string original = project.read("assets/crate.png.meta");
    project.copy("assets/crate.png", "assets/copy/crate2.png");
    project.copy("assets/crate.png.meta", "assets/copy/crate2.png.meta");

    for (const bool fix : {false, true}) {
        const stok::ScanReport &report = database.scan(project.vfs, ROOT, fix);
        CHECK_FALSE(report.ok());
        REQUIRE(report.duplicates.size() == 1);
        CHECK(report.duplicates[0].paths ==
              std::vector<std::string>{"project://assets/copy/crate2.png", "project://assets/crate.png"});
        CHECK(report.duplicates[0].guid.toString() == nlohmann::json::parse(original)["guid"].get<std::string>());
        CHECK(report.createdMetas.empty());
        REQUIRE(report.assets.size() == 1); // only other.png; the ambiguous guid belongs to neither copy
        CHECK(report.assets[0].path == "project://assets/other.png");
        CHECK(project.read("assets/crate.png.meta") == original);
        CHECK(project.read("assets/copy/crate2.png.meta") == original);
        CHECK(database.find(report.duplicates[0].guid) == nullptr);
    }
}

TEST_CASE("AssetDb: an invalid meta is reported and never overwritten, even with fix") {
    Project project("invalid");
    const std::string good = "11111111111111111111111111111111";
    struct Case {
        const char *name;
        std::string text;
        const char *message;
    };
    const std::vector<Case> cases = {
        {"not_json", "this is not json", "JSON"},
        {"not_object", "[1, 2]", "JSON"},
        {"no_version", R"({"guid":")" + good + R"(","importer":"texture","settings":{}})", "metaVersion"},
        {"future_version", R"({"metaVersion":2,"guid":")" + good + R"(","importer":"texture","settings":{}})", "unsupported metaVersion 2"},
        {"short_guid", R"({"metaVersion":1,"guid":"abc","importer":"texture","settings":{}})", "guid"},
        {"null_guid", metaFor("00000000000000000000000000000000"), "guid"},
        {"no_importer", R"({"metaVersion":1,"guid":")" + good + R"(","settings":{}})", "importer"},
        {"no_settings", R"({"metaVersion":1,"guid":")" + good + R"(","importer":"texture"})", "settings"},
        {"empty_file", "", "JSON"},
    };
    for (const Case &c : cases) {
        project.write(std::string("assets/") + c.name + ".png", "x");
        project.write(std::string("assets/") + c.name + ".png.meta", c.text);
    }
    project.write("assets/fine.png", "x");
    project.write("assets/fine.png.meta", metaFor("22222222222222222222222222222222"));

    stok::AssetDatabase database;
    const stok::ScanReport &report = database.scan(project.vfs, ROOT, true);
    CHECK_FALSE(report.ok());
    REQUIRE(report.invalidMetas.size() == cases.size());
    REQUIRE(report.assets.size() == 1);
    CHECK(report.assets[0].path == "project://assets/fine.png");
    CHECK(report.createdMetas.empty());
    for (const Case &c : cases) {
        const std::string meta = std::string("assets/") + c.name + ".png.meta";
        CHECK(project.read(meta) == c.text);
        const auto issue = std::find_if(report.invalidMetas.begin(), report.invalidMetas.end(),
                                        [&](const stok::ScanIssue &i) { return i.path == "project://" + meta; });
        REQUIRE(issue != report.invalidMetas.end());
        CHECK_MESSAGE(issue->message.find(c.message) != std::string::npos, c.name, ": ", issue->message);
    }
}

TEST_CASE("AssetDb: the hash follows the source bytes and the settings, not the path") {
    Project project("hash");
    const std::string guid = "33333333333333333333333333333333";
    project.write("assets/a.png", "first version");
    project.write("assets/a.png.meta", metaFor(guid, R"({"kind":"color"})"));
    stok::AssetDatabase database;
    const uint64_t base = database.scan(project.vfs, ROOT, false).assets.at(0).hash;
    CHECK(base != 0);
    CHECK(database.scan(project.vfs, ROOT, false).assets.at(0).hash == base); // stable

    project.write("assets/a.png", "second version");
    const uint64_t changedSource = database.scan(project.vfs, ROOT, false).assets.at(0).hash;
    CHECK(changedSource != base);

    project.write("assets/a.png", "first version");
    project.write("assets/a.png.meta", metaFor(guid, R"({"kind":"normal"})"));
    const uint64_t changedSettings = database.scan(project.vfs, ROOT, false).assets.at(0).hash;
    CHECK(changedSettings != base);

    // key order and whitespace in the file do not matter; the settings are compared as data
    project.write("assets/a.png.meta", metaFor(guid, R"({ "kind" : "color" })"));
    CHECK(database.scan(project.vfs, ROOT, false).assets.at(0).hash == base);

    // the same bytes elsewhere hash the same, and the boundary between source and settings is not ambiguous
    project.write("assets/b.png", "first version");
    project.write("assets/b.png.meta", metaFor("44444444444444444444444444444444", R"({"kind":"color"})"));
    const stok::ScanReport &two = database.scan(project.vfs, ROOT, false);
    REQUIRE(two.assets.size() == 2);
    CHECK(two.assets[0].hash == two.assets[1].hash);
}

TEST_CASE("AssetDb: the JSON report parses and lists every category") {
    Project project("json");
    project.write("assets/ok.png", "ok");
    project.write("assets/ok.png.meta", metaFor("55555555555555555555555555555555"));
    project.write("assets/new.png", "new");
    project.write("assets/gone.png.meta", metaFor("66666666666666666666666666666666"));
    project.write("assets/broken.png", "b");
    project.write("assets/broken.png.meta", "{");
    stok::AssetDatabase database;
    const std::string text = database.scan(project.vfs, ROOT, false).toJson();
    const nlohmann::json json = nlohmann::json::parse(text);
    CHECK(json["schemaVersion"] == 1);
    CHECK(json["root"] == "project://assets");
    CHECK(json["fix"] == false);
    CHECK(json["ok"] == false);
    CHECK(json["stats"]["sourceFiles"] == 3);
    CHECK(json["stats"]["assets"] == 1);
    CHECK(json["stats"]["missingMetas"] == 1);
    CHECK(json["stats"]["orphanMetas"] == 1);
    CHECK(json["stats"]["invalidMetas"] == 1);
    REQUIRE(json["assets"].size() == 1);
    CHECK(json["assets"][0]["guid"] == "55555555555555555555555555555555");
    CHECK(json["assets"][0]["type"] == "texture");
    CHECK(json["assets"][0]["hash"].get<std::string>().size() == 16);
    CHECK(json["missingMetas"][0] == "project://assets/new.png");
    CHECK(json["orphanMetas"][0] == "project://assets/gone.png.meta");
    CHECK(json["invalidMetas"][0]["path"] == "project://assets/broken.png.meta");
}
