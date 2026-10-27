#include "stok/core/pak.hpp"
#include "stok/core/vfs.hpp"

#include <doctest/doctest.h>

#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

struct PakSandbox {
    fs::path root;
    explicit PakSandbox(const std::string &name) : root(fs::temp_directory_path() / "stok_tests" / "pak" / name) {
        std::error_code ec;
        fs::remove_all(root, ec);
        fs::create_directories(root);
    }
    fs::path pak() const { return root / "game.stokpak"; }
};

bool contains(const std::string &text, const std::string &part) {
    return text.find(part) != std::string::npos;
}

bool writeSample(const fs::path &path) {
    stok::PakWriter writer;
    std::string error;
    if (!writer.begin(path, &error)) {
        return false;
    }
    const std::string scene = "scene data";
    const std::string cooked = "cooked bytes 0123456789";
    return writer.add("project://scenes/main.scene", scene.data(), scene.size(), &error)
        && writer.add("project://scenes/sub/other.scene", "x", 1, &error)
        && writer.add("cache://cooked/a.stok", cooked.data(), cooked.size(), &error)
        && writer.add("engine://shaders/empty.bin", nullptr, 0, &error) && writer.finish(&error);
}

std::vector<char> slurp(const fs::path &path) {
    std::ifstream in(path, std::ios::binary);
    return std::vector<char>(std::istreambuf_iterator<char>(in), {});
}

void spit(const fs::path &path, const std::vector<char> &bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

} // namespace

TEST_CASE("Pak: a written archive reads back every entry") {
    PakSandbox box("roundtrip");
    REQUIRE(writeSample(box.pak()));
    std::string error;
    auto reader = stok::PakReader::open(box.pak(), &error);
    REQUIRE_MESSAGE(reader != nullptr, error);
    CHECK(reader->entryCount() == 4);
    CHECK(reader->schemes().size() == 3);
    bool hashFailed = false;
    auto data = reader->read("project", "scenes/main.scene", true, &hashFailed, &error);
    REQUIRE_MESSAGE(data.has_value(), error);
    CHECK(std::string(data->begin(), data->end()) == "scene data");
    CHECK_FALSE(hashFailed);
    auto empty = reader->read("engine", "shaders/empty.bin", true, &hashFailed, &error);
    REQUIRE(empty.has_value());
    CHECK(empty->empty());
    CHECK_FALSE(reader->read("project", "scenes/missing.scene", true, &hashFailed, &error).has_value());
    CHECK(reader->isDirectory("project", "scenes"));
    CHECK_FALSE(reader->isDirectory("project", "scenes/main.scene"));
    CHECK(reader->find("cache", "cooked/a.stok")->size == 23);
}

TEST_CASE("Pak: the vfs reads, lists and checks existence through a mounted archive") {
    PakSandbox box("vfsmount");
    REQUIRE(writeSample(box.pak()));
    stok::Vfs vfs;
    std::string error;
    REQUIRE_MESSAGE(vfs.mountArchive(box.pak(), 0, &error), error);
    CHECK(vfs.exists("project://scenes/main.scene"));
    CHECK(vfs.exists("project://scenes"));
    CHECK_FALSE(vfs.exists("project://scenes/nope.scene"));
    auto text = vfs.readText("project://scenes/main.scene", &error);
    REQUIRE_MESSAGE(text.has_value(), error);
    CHECK(*text == "scene data");
    auto list = vfs.listDirectory("project://scenes", &error);
    REQUIRE_MESSAGE(list.has_value(), error);
    REQUIRE(list->size() == 2);
    CHECK((*list)[0].name == "main.scene");
    CHECK_FALSE((*list)[0].isDirectory);
    CHECK((*list)[1].name == "sub");
    CHECK((*list)[1].isDirectory);
    CHECK_FALSE(vfs.resolveToDisk("project://scenes/main.scene", false, &error).has_value());
    CHECK(contains(error, "inside the archive"));
    const stok::VfsStats stats = vfs.stats();
    CHECK(stats.archiveMounts == 1);
    CHECK(stats.archiveReads == 1);
    CHECK(stats.archiveBytesRead == 10);
    CHECK_FALSE(vfs.mountArchive(box.pak(), 0, &error)); // the same archive twice
}

TEST_CASE("Pak: a loose folder wins over an archive at equal priority and the listing merges both") {
    PakSandbox box("priority");
    REQUIRE(writeSample(box.pak()));
    fs::create_directories(box.root / "loose/scenes");
    std::ofstream(box.root / "loose/scenes/main.scene", std::ios::binary) << "patched";
    std::ofstream(box.root / "loose/scenes/extra.scene", std::ios::binary) << "extra";
    stok::Vfs vfs;
    std::string error;
    REQUIRE(vfs.mountArchive(box.pak(), 0, &error));
    REQUIRE(vfs.mountFolder("project", box.root / "loose", 0, false, &error));
    CHECK(*vfs.readText("project://scenes/main.scene", &error) == "patched");
    CHECK(*vfs.readText("project://scenes/sub/other.scene", &error) == "x"); // only in the archive
    auto list = vfs.listDirectory("project://scenes", &error);
    REQUIRE(list.has_value());
    CHECK(list->size() == 3); // extra.scene, main.scene, sub
}

TEST_CASE("Pak: a truncated or corrupt archive is refused with a reason") {
    PakSandbox box("corrupt");
    REQUIRE(writeSample(box.pak()));
    const std::vector<char> good = slurp(box.pak());
    std::string error;

    SUBCASE("missing file") {
        CHECK(stok::PakReader::open(box.root / "nothing.stokpak", &error) == nullptr);
        CHECK_FALSE(error.empty());
    }
    SUBCASE("truncated") {
        spit(box.pak(), std::vector<char>(good.begin(), good.end() - 10));
        CHECK(stok::PakReader::open(box.pak(), &error) == nullptr);
        CHECK_FALSE(error.empty());
    }
    SUBCASE("shorter than the header") {
        spit(box.pak(), std::vector<char>(good.begin(), good.begin() + 20));
        CHECK(stok::PakReader::open(box.pak(), &error) == nullptr);
    }
    SUBCASE("bad magic") {
        std::vector<char> bad = good;
        bad[0] = 'X';
        spit(box.pak(), bad);
        CHECK(stok::PakReader::open(box.pak(), &error) == nullptr);
        CHECK_FALSE(error.empty());
    }
    SUBCASE("a flipped bit in the index") {
        std::vector<char> bad = good;
        bad[bad.size() - 3] ^= 0x10;
        spit(box.pak(), bad);
        CHECK(stok::PakReader::open(box.pak(), &error) == nullptr);
        CHECK_FALSE(error.empty());
    }
}

TEST_CASE("Pak: damaged data is detected by its hash and counted") {
    PakSandbox box("badhash");
    REQUIRE(writeSample(box.pak()));
    std::string error;
    uint64_t offset = 0;
    {
        auto reader = stok::PakReader::open(box.pak(), &error);
        REQUIRE(reader != nullptr);
        offset = reader->find("project", "scenes/main.scene")->offset;
    }
    std::vector<char> bytes = slurp(box.pak());
    bytes[offset] ^= 0x01;
    spit(box.pak(), bytes);

    auto reader = stok::PakReader::open(box.pak(), &error); // the index is intact
    REQUIRE_MESSAGE(reader != nullptr, error);
    bool hashFailed = false;
    CHECK_FALSE(reader->read("project", "scenes/main.scene", true, &hashFailed, &error).has_value());
    CHECK(hashFailed);
    CHECK(contains(error, "hash"));
    CHECK(reader->read("project", "scenes/main.scene", false, &hashFailed, &error).has_value()); // unverified read allowed

    stok::Vfs vfs;
    REQUIRE(vfs.mountArchive(box.pak(), 0, &error));
    CHECK_FALSE(vfs.readFile("project://scenes/main.scene", &error).has_value());
    CHECK(vfs.stats().archiveHashFailures == 1);
}

TEST_CASE("Pak: the writer rejects bad paths and duplicates") {
    PakSandbox box("paths");
    stok::PakWriter writer;
    std::string error;
    REQUIRE(writer.begin(box.pak(), &error));
    CHECK_FALSE(writer.add("project://../escape", "x", 1, &error));
    CHECK_FALSE(writer.add("nowhere://a", "x", 1, &error));
    CHECK_FALSE(writer.add("not a virtual path", "x", 1, &error));
    CHECK(writer.add("project://a.txt", "x", 1, &error));
    CHECK_FALSE(writer.add("project://a.txt", "y", 1, &error)); // twice
    CHECK(writer.finish(&error));
    CHECK(fs::exists(box.pak()));
    CHECK_FALSE(fs::exists(box.pak().string() + ".tmp"));
}
