#include "importers/material_importer.hpp"
#include "importers/model_importer.hpp"
#include "stok/core/guid.hpp"
#include "stok/asset/material_asset.hpp"
#include "stok/core/vfs.hpp"

#include <doctest/doctest.h>

#include <cmath>
#include <cstring>
#include <filesystem>
#include <limits>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
using stok::AlphaMode;
using stok::Guid;
using stok::MaterialData;
using stok::MaterialTexture;

bool contains(const std::string &text, const char *part) {
    return text.find(part) != std::string::npos;
}

MaterialData sample() {
    MaterialData material;
    material.shader = "mesh";
    material.baseColorFactor[0] = 0.25f;
    material.baseColorFactor[1] = 0.5f;
    material.baseColorFactor[2] = 0.75f;
    material.baseColorFactor[3] = 0.9f;
    material.emissiveFactor[0] = 0.1f;
    material.emissiveFactor[2] = 2.0f;
    material.metallicFactor = 0.3f;
    material.roughnessFactor = 0.8f;
    material.alphaMode = AlphaMode::Mask;
    material.alphaCutoff = 0.375f;
    material.doubleSided = true;
    material.textures[static_cast<size_t>(MaterialTexture::BaseColor)] = Guid{1, 2};
    material.textures[static_cast<size_t>(MaterialTexture::Normal)] = Guid{3, 4};
    material.textures[static_cast<size_t>(MaterialTexture::Emissive)] = Guid{0xfedcba9876543210ull, 0x0123456789abcdefull};
    return material;
}

std::string readError(const std::vector<uint8_t> &payload) {
    std::string error;
    const auto material = stok::readMaterialPayload(payload, &error);
    return material ? std::string() : (error.empty() ? "<rejected without a message>" : error);
}

} // namespace

TEST_CASE("Material: the payload round-trips and is deterministic") {
    const MaterialData material = sample();
    const std::vector<uint8_t> payload = stok::writeMaterialPayload(material);
    CHECK(payload.size() == stok::MATERIAL_PAYLOAD_BYTES);
    CHECK(payload == stok::writeMaterialPayload(material));
    std::string error;
    const auto parsed = stok::readMaterialPayload(payload, &error);
    REQUIRE_MESSAGE(parsed.has_value(), error);
    CHECK(*parsed == material);
    const auto defaults = stok::readMaterialPayload(stok::writeMaterialPayload(MaterialData{}), &error);
    REQUIRE_MESSAGE(defaults.has_value(), error);
    CHECK(*defaults == MaterialData{});
    // every alpha mode survives
    for (const AlphaMode mode : {AlphaMode::Opaque, AlphaMode::Mask, AlphaMode::Blend}) {
        MaterialData copy = material;
        copy.alphaMode = mode;
        const auto back = stok::readMaterialPayload(stok::writeMaterialPayload(copy), &error);
        REQUIRE_MESSAGE(back.has_value(), error);
        CHECK(back->alphaMode == mode);
    }
}

TEST_CASE("Material: damaged payloads are rejected with a reason") {
    const std::vector<uint8_t> good = stok::writeMaterialPayload(sample());
    std::string error;
    for (size_t size = 0; size < good.size(); ++size) { // every truncation
        const std::vector<uint8_t> cut(good.begin(), good.begin() + static_cast<std::ptrdiff_t>(size));
        CHECK_FALSE(stok::readMaterialPayload(cut, &error));
    }
    std::vector<uint8_t> longer = good;
    longer.push_back(0);
    CHECK(contains(readError(longer), "expected 192"));

    std::vector<uint8_t> bad = good;
    bad[0] = 0; // empty shader name
    CHECK(contains(readError(bad), "shader name"));
    bad = good;
    std::memset(bad.data(), 'x', 32); // no terminator
    CHECK(contains(readError(bad), "shader name"));
    bad = good;
    bad[10] = 'z'; // junk after the terminator
    CHECK(contains(readError(bad), "after the shader name"));
    bad = good;
    bad[72] = 3; // alpha mode
    CHECK(contains(readError(bad), "alpha mode"));
    bad = good;
    bad[76] = 2; // flag bit 1
    CHECK(contains(readError(bad), "flag"));
    bad = good;
    const float notANumber = std::numeric_limits<float>::quiet_NaN();
    std::memcpy(bad.data() + 32, &notANumber, 4);
    CHECK(contains(readError(bad), "finite"));
    bad = good;
    const float tooBig = 1.5f;
    std::memcpy(bad.data() + 60, &tooBig, 4);
    CHECK(contains(readError(bad), "cutoff"));
    bad = good;
    bad[170] = 1; // reserved
    CHECK(contains(readError(bad), "reserved"));
}

TEST_CASE("Guid::derive: stable, distinct for every input, never null") {
    const Guid parent{0x0123456789abcdefull, 0xfedcba9876543210ull};
    const Guid a = Guid::derive(parent, "material", 0);
    CHECK(a == Guid::derive(parent, "material", 0));
    CHECK_FALSE(a.isNull());
    CHECK_FALSE(a == Guid::derive(parent, "material", 1));
    CHECK_FALSE(a == Guid::derive(parent, "texture.color", 0));
    CHECK_FALSE(a == Guid::derive(Guid{parent.high, parent.low + 1}, "material", 0));
    CHECK_FALSE(a == parent);
    // pinned: the GUIDs of sub-assets are part of every cooked cache and every .mat that references them, so they must never change
    CHECK_MESSAGE(a.toString() == "9993df7034bc40241d495a69d6c47749", "derive(material, 0) is " << a.toString());
    CHECK(stok::modelMaterialGuid(parent, 3) == Guid::derive(parent, "material", 3));
    CHECK(stok::modelImageGuid(parent, "normal", 2) == Guid::derive(parent, "texture.normal", 2));
}

TEST_CASE("Material .mat: parse, canonical text round-trips, and errors name the key") {
    const MaterialData material = sample();
    const std::string text = stok::materialToJson(material);
    MaterialData parsed;
    std::string error;
    REQUIRE_MESSAGE(stok::parseMaterialJson(text, &parsed, &error), error);
    CHECK(parsed == material);
    CHECK(stok::materialToJson(parsed) == text);

    REQUIRE_MESSAGE(stok::parseMaterialJson("{}", &parsed, &error), error);
    CHECK(parsed == MaterialData{});
    REQUIRE_MESSAGE(stok::parseMaterialJson(R"({"alphaMode":"mask","alphaCutoff":0.25,"doubleSided":true,
                                                "textures":{"baseColor":"00112233445566778899aabbccddeeff"}})",
                                            &parsed, &error),
                    error);
    CHECK(parsed.alphaMode == AlphaMode::Mask);
    CHECK(parsed.alphaCutoff == 0.25f);
    CHECK(parsed.doubleSided);
    CHECK(parsed.textures[0].toString() == "00112233445566778899aabbccddeeff");

    CHECK_FALSE(stok::parseMaterialJson("not json", &parsed, &error));
    CHECK_FALSE(stok::parseMaterialJson("[]", &parsed, &error));
    CHECK_FALSE(stok::parseMaterialJson(R"({"colour":1})", &parsed, &error));
    CHECK(contains(error, "unknown material key 'colour'"));
    CHECK_FALSE(stok::parseMaterialJson(R"({"alphaMode":"cutout"})", &parsed, &error));
    CHECK(contains(error, "alphaMode"));
    CHECK_FALSE(stok::parseMaterialJson(R"({"alphaCutoff":2})", &parsed, &error));
    CHECK(contains(error, "alphaCutoff"));
    CHECK_FALSE(stok::parseMaterialJson(R"({"baseColorFactor":[1,1,1]})", &parsed, &error));
    CHECK(contains(error, "baseColorFactor"));
    CHECK_FALSE(stok::parseMaterialJson(R"({"doubleSided":"yes"})", &parsed, &error));
    CHECK_FALSE(stok::parseMaterialJson(R"({"shader":""})", &parsed, &error));
    CHECK_FALSE(stok::parseMaterialJson(R"({"textures":{"baseColor":"nope"}})", &parsed, &error));
    CHECK(contains(error, "baseColor"));
    CHECK_FALSE(stok::parseMaterialJson(R"({"textures":{"sheen":"00112233445566778899aabbccddeeff"}})", &parsed, &error));
    CHECK(contains(error, "unknown material texture slot 'sheen'"));
}

TEST_CASE("Material import: glTF materials become sub-assets with GUIDs derived from the model GUID") {
    stok::Vfs vfs;
    std::string error;
    REQUIRE_MESSAGE(vfs.mountFolder("project", fs::path(STOK_TEST_ASSETS_DIR), 0, false, &error), error);
    const Guid model{0x1111222233334444ull, 0x5555666677778888ull};

    stok::ModelData data;
    stok::ModelMaterials materials;
    REQUIRE_MESSAGE(stok::importModel(vfs, "project://models/cutout.glb", {}, &data, nullptr, &error, &materials, model), error);
    REQUIRE(materials.materials.size() == 2);
    const MaterialData &ring = materials.materials[0];
    CHECK(ring.alphaMode == AlphaMode::Mask);
    CHECK(ring.alphaCutoff == 0.5f);
    CHECK(ring.doubleSided);
    const Guid imageGuid = stok::modelImageGuid(model, "color", 0);
    CHECK(ring.textures[static_cast<size_t>(MaterialTexture::BaseColor)] == imageGuid);
    CHECK(ring.textures[static_cast<size_t>(MaterialTexture::Normal)].isNull());
    const MaterialData &backdrop = materials.materials[1];
    CHECK(backdrop.alphaMode == AlphaMode::Opaque);
    CHECK_FALSE(backdrop.doubleSided);
    CHECK(backdrop.baseColorFactor[2] == doctest::Approx(0.8f));
    CHECK(backdrop.textures[static_cast<size_t>(MaterialTexture::BaseColor)].isNull());

    REQUIRE(materials.images.size() == 1); // read from the .glb's buffer view
    CHECK(materials.images[0].guid == imageGuid);
    CHECK(materials.images[0].kind == stok::TextureKind::Color);
    REQUIRE(materials.images[0].bytes.size() > 8);
    CHECK(std::memcmp(materials.images[0].bytes.data(), "\x89PNG", 4) == 0);

    // re-importing gives the same GUIDs and the same materials; another model GUID gives other ones
    stok::ModelMaterials again;
    REQUIRE_MESSAGE(stok::importModel(vfs, "project://models/cutout.glb", {}, &data, nullptr, &error, &again, model), error);
    REQUIRE(again.materials.size() == 2);
    CHECK(again.materials[0] == ring);
    CHECK(again.materials[1] == backdrop);
    CHECK(again.images[0].guid == imageGuid);
    CHECK(again.images[0].bytes == materials.images[0].bytes);
    stok::ModelMaterials other;
    REQUIRE_MESSAGE(stok::importModel(vfs, "project://models/cutout.glb", {}, &data, nullptr, &error, &other, Guid{9, 9}), error);
    CHECK_FALSE(other.images[0].guid == imageGuid);

    // a model without materials in the glTF (the grid) gives none; the submesh slots still index the glTF list
    stok::ModelMaterials none;
    REQUIRE_MESSAGE(stok::importModel(vfs, "project://models/grid.glb", {}, &data, nullptr, &error, &none, model), error);
    CHECK(none.materials.empty());
    CHECK(none.images.empty());
    REQUIRE_MESSAGE(stok::importModel(vfs, "project://models/cutout.glb", {}, &data, nullptr, &error), error); // the parameters stay optional
    CHECK(data.submeshes.size() == 2);
    CHECK(data.submeshes[0].materialSlot == 0);
    CHECK(data.submeshes[1].materialSlot == 1);
}
