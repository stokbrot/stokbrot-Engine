#include "stok/asset/asset_database.hpp"
#include "stok/asset/cooked_asset.hpp"
#include "stok/core/vfs.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
using stok::AssetType;
using stok::CookedHeader;
using stok::Guid;

bool contains(const std::string &text, const std::string &part) {
    return text.find(part) != std::string::npos;
}

CookedHeader headerFor(AssetType type, Guid guid, uint64_t sourceHash = 0x1122334455667788ull) {
    CookedHeader header;
    header.type = type;
    header.typeVersion = stok::cookedTypeVersion(type);
    header.importerVersion = stok::cookedImporterVersion(type);
    header.guid = guid;
    header.sourceHash = sourceHash;
    return header;
}

std::vector<uint8_t> bytesOf(size_t count) {
    std::vector<uint8_t> bytes(count);
    for (size_t i = 0; i < count; ++i) {
        bytes[i] = static_cast<uint8_t>(i * 31 + 7);
    }
    return bytes;
}

// Rejection message for `file`, or an empty string if it was accepted.
std::string rejection(const std::vector<uint8_t> &file) {
    std::string error;
    const auto cooked = stok::readCooked(file, &error);
    return cooked ? std::string() : (error.empty() ? "<rejected without a message>" : error);
}

const Guid GUID{0x0123456789abcdefull, 0xfedcba9876543210ull};

} // namespace

TEST_CASE("Cooked: header is 64 bytes, little-endian, payload follows at offset 64") {
    static_assert(stok::COOKED_HEADER_SIZE == 64);
    static_assert(stok::COOKED_HEADER_SIZE % stok::COOKED_PAYLOAD_ALIGNMENT == 0);
    const std::vector<uint8_t> payload = bytesOf(5);
    const auto file = stok::writeCooked(headerFor(AssetType::Texture, GUID), payload);
    REQUIRE(file.size() == 64 + 5);
    CHECK(std::memcmp(file.data(), "STOK", 4) == 0);
    CHECK(file[4] == 1);
    CHECK(file[5] == 0); // formatVersion 1
    CHECK(file[6] == 2);
    CHECK(file[7] == 0); // texture
    CHECK(file[16] == 0xef);
    CHECK(file[23] == 0x01); // guid.high little-endian
    CHECK(file[24] == 0x10);
    CHECK(file[31] == 0xfe); // guid.low little-endian
    CHECK(file[32] == 5);    // payload size
    CHECK(file[40] == 0x88);
    CHECK(file[47] == 0x11); // source hash
    CHECK(std::memcmp(file.data() + 64, payload.data(), 5) == 0);
    for (size_t i = 12; i < 16; ++i) {
        CHECK(file[i] == 0);
    }
    for (size_t i = 48; i < 64; ++i) {
        CHECK(file[i] == 0);
    }
}

TEST_CASE("Cooked: round trip for every asset type and payload size, payload stays 16-byte aligned") {
    for (const AssetType type : {AssetType::Model, AssetType::Texture, AssetType::Material}) {
        for (const size_t size : {size_t{0}, size_t{1}, size_t{15}, size_t{16}, size_t{17}, size_t{1000}, size_t{65536}}) {
            CAPTURE(stok::assetTypeName(type));
            CAPTURE(size);
            const std::vector<uint8_t> payload = bytesOf(size);
            const CookedHeader header = headerFor(type, GUID, 0xdeadbeefcafef00dull);
            const auto file = stok::writeCooked(header, payload);
            std::string error;
            const auto cooked = stok::readCooked(file, &error);
            REQUIRE_MESSAGE(cooked.has_value(), error);
            CHECK(cooked->header.type == type);
            CHECK(cooked->header.typeVersion == header.typeVersion);
            CHECK(cooked->header.importerVersion == header.importerVersion);
            CHECK(cooked->header.guid == GUID);
            CHECK(cooked->header.sourceHash == 0xdeadbeefcafef00dull);
            CHECK(cooked->header.payloadSize == size);
            REQUIRE(cooked->payload.size() == size);
            CHECK((cooked->payload.data() - file.data()) % static_cast<std::ptrdiff_t>(stok::COOKED_PAYLOAD_ALIGNMENT) == 0);
            CHECK(std::equal(cooked->payload.begin(), cooked->payload.end(), payload.begin()));
        }
    }
}

TEST_CASE("Cooked: a wrong magic is rejected with a message") {
    auto file = stok::writeCooked(headerFor(AssetType::Model, GUID), bytesOf(8));
    for (size_t i = 0; i < 4; ++i) {
        auto broken = file;
        broken[i] ^= 0x20;
        CHECK(contains(rejection(broken), "magic"));
    }
}

TEST_CASE("Cooked: a wrong format version is rejected and asks for a new cook") {
    const auto file = stok::writeCooked(headerFor(AssetType::Model, GUID), bytesOf(8));
    for (const uint16_t version : {uint16_t{0}, uint16_t{2}, uint16_t{255}, uint16_t{65535}}) {
        auto broken = file;
        broken[4] = static_cast<uint8_t>(version);
        broken[5] = static_cast<uint8_t>(version >> 8);
        const std::string message = rejection(broken);
        CAPTURE(version);
        CHECK(contains(message, "format version"));
        CHECK(contains(message, "cook the asset again"));
    }
}

TEST_CASE("Cooked: a wrong type version is rejected per type and names the type") {
    for (const AssetType type : {AssetType::Model, AssetType::Texture, AssetType::Material}) {
        CookedHeader header = headerFor(type, GUID);
        for (const uint16_t version : {uint16_t{0}, uint16_t(stok::cookedTypeVersion(type) + 1), uint16_t{65535}}) {
            header.typeVersion = version;
            const std::string message = rejection(stok::writeCooked(header, bytesOf(8)));
            CAPTURE(stok::assetTypeName(type));
            CAPTURE(version);
            CHECK(contains(message, "payload version"));
            CHECK(contains(message, stok::assetTypeName(type)));
        }
    }
}

TEST_CASE("Cooked: a model cooked before the lightmap UV section (payload version 2) asks for a new cook") {
    CookedHeader header = headerFor(AssetType::Model, GUID);
    CHECK(header.typeVersion == 3);
    header.typeVersion = 2;
    const std::string message = rejection(stok::writeCooked(header, bytesOf(8)));
    CHECK(contains(message, "payload version 2"));
    CHECK(contains(message, "cook the asset again"));
}

TEST_CASE("Cooked: unknown type, null GUID and non-zero reserved bytes are rejected") {
    const auto file = stok::writeCooked(headerFor(AssetType::Texture, GUID), bytesOf(8));
    for (const uint8_t code : {uint8_t{0}, uint8_t{4}, uint8_t{200}}) {
        auto broken = file;
        broken[6] = code;
        CHECK(contains(rejection(broken), "asset type"));
    }
    CHECK(contains(rejection(stok::writeCooked(headerFor(AssetType::Texture, Guid{}), bytesOf(8))), "null GUID"));
    for (size_t i = 12; i < 64; ++i) {
        if ((i >= 16 && i < 48) || i == 12) {
            continue; // guid, payload size and hash are real fields, byte 12 is the cook quality
        }
        auto broken = file;
        broken[i] = 1;
        CAPTURE(i);
        CHECK(contains(rejection(broken), "reserved"));
    }
}

TEST_CASE("Cooked: every truncation of a valid file is rejected, and so are extra bytes") {
    for (const size_t payloadSize : {size_t{0}, size_t{1}, size_t{100}}) {
        const auto file = stok::writeCooked(headerFor(AssetType::Material, GUID), bytesOf(payloadSize));
        REQUIRE(file.size() == 64 + payloadSize);
        for (size_t length = 0; length < file.size(); ++length) {
            const std::vector<uint8_t> cut(file.begin(), file.begin() + static_cast<std::ptrdiff_t>(length));
            CAPTURE(payloadSize);
            CAPTURE(length);
            const std::string message = rejection(cut);
            REQUIRE_FALSE(message.empty());
            CHECK(contains(message, length < 64 ? "shorter than" : "truncated"));
        }
        for (const size_t extra : {size_t{1}, size_t{16}}) {
            auto longer = file;
            longer.insert(longer.end(), extra, uint8_t{0});
            CHECK(contains(rejection(longer), "unexpected bytes"));
        }
    }
    // a header that claims a huge payload cannot make the reader read or allocate anything
    auto huge = stok::writeCooked(headerFor(AssetType::Model, GUID), bytesOf(4));
    for (size_t i = 32; i < 40; ++i) {
        huge[i] = 0xff;
    }
    CHECK(contains(rejection(huge), "truncated"));
}

TEST_CASE("Cooked: the cooked path is cache://cooked/<guid>.stok and writeCookedFile uses it") {
    CHECK(stok::cookedPath(GUID) == "cache://cooked/0123456789abcdeffedcba9876543210.stok");

    const fs::path root = fs::temp_directory_path() / "stok_tests" / "asset" / "cooked_write";
    std::error_code ec;
    fs::remove_all(root, ec);
    stok::Vfs vfs;
    std::string error;
    REQUIRE_MESSAGE(vfs.mountFolder("cache", root, 0, true, &error), error);
    const std::vector<uint8_t> payload = bytesOf(100);
    REQUIRE_MESSAGE(stok::writeCookedFile(vfs, headerFor(AssetType::Texture, GUID), payload, &error), error);
    CHECK(fs::exists(root / "cooked" / "0123456789abcdeffedcba9876543210.stok"));
    const auto bytes = vfs.readFile(stok::cookedPath(GUID), &error);
    REQUIRE(bytes.has_value());
    const auto cooked = stok::readCooked(*bytes, &error);
    REQUIRE_MESSAGE(cooked.has_value(), error);
    CHECK(cooked->payload.size() == 100);
}

namespace {

// A project with one texture, plus a writable cache, for the needsCook matrix.
struct CookFixture {
    fs::path root;
    stok::Vfs vfs;
    stok::AssetDatabase database;
    Guid guid;

    explicit CookFixture(const char *folder) : root(fs::temp_directory_path() / "stok_tests" / "asset" / folder) { // one per test case: ctest runs them in parallel
        std::error_code ec;
        fs::remove_all(root, ec);
        fs::create_directories(root / "project" / "assets");
        std::string error;
        REQUIRE_MESSAGE(vfs.mountFolder("project", root / "project", 0, true, &error), error);
        REQUIRE_MESSAGE(vfs.mountFolder("cache", root / "cache", 0, true, &error), error);
        write("assets/a.png", "first version");
        writeMeta("{}");
        guid = scan().guid;
    }

    void write(const std::string &relative, const std::string &content) const {
        std::ofstream(root / "project" / relative, std::ios::binary) << content;
    }
    void writeMeta(const std::string &settings) const {
        write("assets/a.png.meta", R"({"metaVersion":1,"guid":"0123456789abcdeffedcba9876543210","importer":"texture","settings":)" + settings + "}");
    }
    stok::AssetRecord scan() {
        const stok::ScanReport &report = database.scan(vfs, "project://assets", false);
        REQUIRE(report.assets.size() == 1);
        return report.assets[0];
    }
    // Cooks the current record the way an importer will: header from the record, any payload.
    void cook(const stok::AssetRecord &record, int importerDelta = 0, int typeDelta = 0) {
        CookedHeader header = headerFor(record.type, record.guid, record.hash);
        header.importerVersion = static_cast<uint16_t>(header.importerVersion + importerDelta);
        header.typeVersion = static_cast<uint16_t>(header.typeVersion + typeDelta);
        std::string error;
        REQUIRE_MESSAGE(stok::writeCookedFile(vfs, header, bytesOf(64), &error), error);
    }
    bool needs(std::string *why) { return database.needsCook(vfs, guid, why); }
};

} // namespace

TEST_CASE("Cooked: needsCook says stale or up to date for every case in the matrix") {
    CookFixture f("needs_cook_0");
    REQUIRE(f.guid == GUID);
    std::string why;

    CHECK(f.needs(&why));
    CHECK(contains(why, "not cooked"));

    f.cook(f.scan());
    CHECK_FALSE(f.needs(&why));
    CHECK(why == "up to date");
    CHECK_FALSE(f.needs(nullptr)); // the reason is optional

    // the source changes, then is cooked again
    f.write("assets/a.png", "second version");
    f.scan();
    CHECK(f.needs(&why));
    CHECK(contains(why, "source or settings"));
    f.cook(f.scan());
    CHECK_FALSE(f.needs(&why));

    // the settings change
    f.writeMeta(R"({"kind":"normal"})");
    f.scan();
    CHECK(f.needs(&why));
    CHECK(contains(why, "source or settings"));
    f.cook(f.scan());
    CHECK_FALSE(f.needs(&why));

    // an importer from another version (older or newer) wrote the file
    for (const int delta : {-1, 1}) {
        f.cook(f.scan(), delta);
        CHECK(f.needs(&why));
        CHECK(contains(why, "importer version"));
    }
    f.cook(f.scan());
    CHECK_FALSE(f.needs(&why));

    // an old or new payload layout is rejected by the reader, which makes the file stale
    for (const int delta : {-1, 1}) {
        f.cook(f.scan(), 0, delta);
        CHECK(f.needs(&why));
        CHECK(contains(why, "cooked file is invalid"));
        CHECK(contains(why, "payload version"));
    }

    // the file is for another asset type
    CookedHeader wrongType = headerFor(AssetType::Model, f.guid, f.scan().hash);
    std::string error;
    REQUIRE(stok::writeCookedFile(f.vfs, wrongType, bytesOf(8), &error));
    CHECK(f.needs(&why));
    CHECK(contains(why, "cooked as model"));

    // a file under the right name but with another GUID inside
    CookedHeader wrongGuid = headerFor(AssetType::Texture, Guid{1, 2}, f.scan().hash);
    const std::vector<uint8_t> foreign = stok::writeCooked(wrongGuid, bytesOf(8));
    REQUIRE(f.vfs.writeFile(stok::cookedPath(f.guid), std::string_view(reinterpret_cast<const char *>(foreign.data()), foreign.size()), &error));
    CHECK(f.needs(&why));
    CHECK(contains(why, "belongs to guid"));

    // garbage and truncated files
    REQUIRE(f.vfs.writeFile(stok::cookedPath(f.guid), "not a cooked file at all, but longer than a header would need to be........", &error));
    CHECK(f.needs(&why));
    CHECK(contains(why, "magic"));
    f.cook(f.scan());
    const std::vector<uint8_t> good = stok::writeCooked(headerFor(AssetType::Texture, f.guid, f.scan().hash), bytesOf(64));
    REQUIRE(f.vfs.writeFile(stok::cookedPath(f.guid), std::string_view(reinterpret_cast<const char *>(good.data()), good.size() - 1), &error));
    CHECK(f.needs(&why));
    CHECK(contains(why, "truncated"));

    // a GUID the database does not know has nothing to cook
    CHECK_FALSE(f.database.needsCook(f.vfs, Guid{9, 9}, &why));
    CHECK(contains(why, "unknown guid"));
}

TEST_CASE("Cooked: the quality byte round-trips and a fast cook is stale only for a full cook") {
    // byte 12 of the header; files written before it existed have 0 there = full
    CookedHeader fast = headerFor(AssetType::Texture, GUID);
    fast.quality = stok::COOK_QUALITY_FAST;
    const auto file = stok::writeCooked(fast, bytesOf(16));
    CHECK(file[12] == stok::COOK_QUALITY_FAST);
    const auto parsed = stok::readCooked(file, nullptr);
    REQUIRE(parsed.has_value());
    CHECK(parsed->header.quality == stok::COOK_QUALITY_FAST);
    CHECK(stok::readCooked(stok::writeCooked(headerFor(AssetType::Texture, GUID), bytesOf(16)), nullptr)->header.quality == stok::COOK_QUALITY_FULL);
    // bytes 13..15 are still reserved zero
    std::vector<uint8_t> dirty = file;
    dirty[13] = 1;
    CHECK_FALSE(rejection(dirty).empty());

    CookFixture f("needs_cook_quality");
    std::string why;
    CookedHeader header = headerFor(AssetType::Texture, f.guid, f.scan().hash);
    header.quality = stok::COOK_QUALITY_FAST;
    std::string error;
    REQUIRE_MESSAGE(stok::writeCookedFile(f.vfs, header, bytesOf(64), &error), error);
    CHECK_FALSE(f.database.needsCook(f.vfs, f.guid, &why)); // the editor and the asset browser accept it
    CHECK_FALSE(f.database.needsCook(f.vfs, f.guid, &why, true));
    CHECK(f.database.needsCook(f.vfs, f.guid, &why, false)); // a full cook replaces it
    CHECK(contains(why, "fast"));
    f.cook(f.scan()); // full
    CHECK_FALSE(f.database.needsCook(f.vfs, f.guid, &why, false));
}

TEST_CASE("Cooked: needsCook counts its answers and a new scan resets the counters") {
    CookFixture f("needs_cook_1");
    const stok::AssetRecord record = f.scan(); // a scan resets the counters, so do it first
    f.needs(nullptr);                 // stale: not cooked
    f.cook(record);
    f.needs(nullptr);                 // up to date
    f.needs(nullptr);                 // up to date
    const auto stats = f.database.cookCheckStats();
    CHECK(stats.checked == 3);
    CHECK(stats.stale == 1);
    CHECK(stats.upToDate == 2);
    f.scan();
    CHECK(f.database.cookCheckStats().checked == 0);
}
