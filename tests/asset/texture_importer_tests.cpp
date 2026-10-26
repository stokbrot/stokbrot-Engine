#include "importers/texture_importer.hpp"
#include "stok/asset/texture_asset.hpp"
#include "stok/core/image.hpp"
#include "stok/core/vfs.hpp"
#include "stok/gpu/gpu_device.hpp"

#include <doctest/doctest.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

// The texture importer reads through the Vfs: each case writes its source images into its own temporary folder, mounted as project://.

namespace {

namespace fs = std::filesystem;
using stok::GpuFormat;
using stok::TextureAssetInfo;
using stok::TextureImportSettings;
using stok::TextureImportStats;
using stok::TextureKind;

struct Folder {
    fs::path path;
    stok::Vfs vfs;
    explicit Folder(const char *name) {
        path = fs::temp_directory_path() / (std::string("stok_tex_") + name);
        fs::remove_all(path);
        fs::create_directories(path);
        std::string error;
        REQUIRE_MESSAGE(vfs.mountFolder("project", path, 0, false, &error), error);
    }
    ~Folder() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

// A smooth, detailed test picture: gradients plus a few diagonal stripes.
stok::ImageRgba8 makePicture(uint32_t width, uint32_t height) {
    stok::ImageRgba8 image;
    image.width = width;
    image.height = height;
    image.pixels.resize(static_cast<size_t>(width) * height * 4);
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            uint8_t *p = image.pixels.data() + (static_cast<size_t>(y) * width + x) * 4;
            p[0] = static_cast<uint8_t>(255 * x / (width - 1 ? width - 1 : 1));
            p[1] = static_cast<uint8_t>(255 * y / (height - 1 ? height - 1 : 1));
            p[2] = static_cast<uint8_t>(((x + y) / 8) % 2 == 0 ? 200 : 60);
            p[3] = 255;
        }
    }
    return image;
}

void writeSource(const Folder &folder, const char *name, const stok::ImageRgba8 &image) {
    std::string error;
    REQUIRE_MESSAGE(stok::writePng(folder.path / name, image, &error), error);
}

struct Imported {
    TextureAssetInfo info;
    std::vector<uint8_t> chain;
    TextureImportStats stats;
};

Imported importOk(const Folder &folder, const char *name, const char *settingsJson) {
    TextureImportSettings settings;
    std::string error;
    REQUIRE_MESSAGE(TextureImportSettings::parse(settingsJson, &settings, &error), error);
    Imported out;
    REQUIRE_MESSAGE(stok::importTexture(folder.vfs, std::string("project://") + name, settings, true, &out.info, &out.chain, &out.stats, &error),
                    error);
    return out;
}

std::string importError(const Folder &folder, const char *name, const char *settingsJson) {
    TextureImportSettings settings;
    std::string error;
    if (!TextureImportSettings::parse(settingsJson, &settings, &error)) {
        return error;
    }
    Imported out;
    if (stok::importTexture(folder.vfs, std::string("project://") + name, settings, false, &out.info, &out.chain, &out.stats, &error)) {
        return std::string();
    }
    return error.empty() ? "<failed without a message>" : error;
}

bool contains(const std::string &text, const char *part) {
    return text.find(part) != std::string::npos;
}

} // namespace

TEST_CASE("Texture settings: defaults, every kind, and clear errors") {
    TextureImportSettings settings;
    std::string error;
    REQUIRE(TextureImportSettings::parse("", &settings, &error));
    CHECK_FALSE(settings.kind.has_value());
    CHECK(settings.mips);
    CHECK_FALSE(settings.highQuality);

    REQUIRE(TextureImportSettings::parse(R"({"kind":"normal","mips":false,"quality":"high"})", &settings, &error));
    REQUIRE(settings.kind.has_value());
    CHECK(*settings.kind == TextureKind::Normal);
    CHECK_FALSE(settings.mips);
    CHECK(settings.highQuality);

    CHECK(stok::textureKindFormat(TextureKind::Color) == GpuFormat::Bc7Srgb);
    CHECK(stok::textureKindFormat(TextureKind::Normal) == GpuFormat::Bc5Unorm);
    CHECK(stok::textureKindFormat(TextureKind::Mask) == GpuFormat::Bc4Unorm);
    CHECK(stok::textureKindFormat(TextureKind::Hdr) == GpuFormat::Bc6hUfloat);

    CHECK_FALSE(TextureImportSettings::parse(R"({"kind":"shiny"})", &settings, &error));
    CHECK(contains(error, "kind"));
    CHECK_FALSE(TextureImportSettings::parse(R"({"colour":"x"})", &settings, &error));
    CHECK(contains(error, "unknown texture setting 'colour'"));
    CHECK_FALSE(TextureImportSettings::parse(R"({"mips":1})", &settings, &error));
    CHECK_FALSE(TextureImportSettings::parse("[1,2]", &settings, &error));
}

TEST_CASE("Texture import: color becomes BC7 sRGB with a full mip chain and a small decode-back error") {
    Folder folder("color");
    writeSource(folder, "picture.png", makePicture(64, 64));
    const Imported result = importOk(folder, "picture.png", "{}");
    CHECK(result.info.format == GpuFormat::Bc7Srgb);
    CHECK(result.info.width == 64);
    CHECK(result.info.height == 64);
    CHECK(result.info.mipLevels == 7); // 64 .. 1
    CHECK(result.chain.size() == stok::gpuImageChainBytes(result.info.format, 64, 64, 7));
    REQUIRE(result.stats.measured);
    CHECK_MESSAGE(result.stats.psnrDb > 35.0, "psnr " << result.stats.psnrDb << " dB, max error " << result.stats.maxError);
    CHECK_MESSAGE(result.stats.maxError < 40.0, "max error " << result.stats.maxError);
    std::printf("color BC7 64x64: PSNR %.2f dB, max error %.0f/255\n", result.stats.psnrDb, result.stats.maxError);
}

TEST_CASE("Texture import: maxSize shrinks a large picture before the mips and leaves a small one alone") {
    Folder folder("maxsize");
    writeSource(folder, "big.png", makePicture(256, 128));
    TextureImportSettings settings;
    settings.maxSize = 64;
    settings.threads = 1;
    std::string error;
    Imported big;
    REQUIRE_MESSAGE(stok::importTexture(folder.vfs, "project://big.png", settings, false, &big.info, &big.chain, &big.stats, &error), error);
    CHECK(big.info.width == 64); // 256 -> 64
    CHECK(big.info.height == 32);
    CHECK(big.info.mipLevels == 7);
    CHECK(big.chain.size() == stok::gpuImageChainBytes(big.info.format, 64, 32, 7));
    const Imported full = importOk(folder, "big.png", "{}");
    CHECK(full.info.width == 256);
    CHECK(full.chain.size() > 4 * big.chain.size());

    settings.maxSize = 512; // larger than the picture: unchanged
    Imported same;
    REQUIRE_MESSAGE(stok::importTexture(folder.vfs, "project://big.png", settings, false, &same.info, &same.chain, &same.stats, &error), error);
    CHECK(same.info.width == 256);
    CHECK(same.chain == full.chain);
}

TEST_CASE("Texture import: normal is BC5 and mask is BC4, both decode back close to the source") {
    Folder folder("kinds");
    writeSource(folder, "picture.png", makePicture(64, 32));
    const Imported normal = importOk(folder, "picture.png", R"({"kind":"normal"})");
    CHECK(normal.info.format == GpuFormat::Bc5Unorm);
    CHECK(normal.info.mipLevels == 7);
    REQUIRE(normal.stats.measured);
    CHECK_MESSAGE(normal.stats.psnrDb > 40.0, "psnr " << normal.stats.psnrDb);
    const Imported mask = importOk(folder, "picture.png", R"({"kind":"mask"})");
    CHECK(mask.info.format == GpuFormat::Bc4Unorm);
    REQUIRE(mask.stats.measured);
    CHECK_MESSAGE(mask.stats.psnrDb > 40.0, "psnr " << mask.stats.psnrDb);
    CHECK(mask.chain.size() < normal.chain.size()); // 8 bytes per block against 16
    std::printf("normal BC5: PSNR %.2f dB, max error %.0f; mask BC4: PSNR %.2f dB, max error %.0f\n", normal.stats.psnrDb,
                normal.stats.maxError, mask.stats.psnrDb, mask.stats.maxError);
}

TEST_CASE("Texture import: sizes that are not a multiple of 4 are resized up, mips can be turned off") {
    Folder folder("sizes");
    writeSource(folder, "odd.png", makePicture(30, 22));
    const Imported odd = importOk(folder, "odd.png", "{}");
    CHECK(odd.stats.sourceWidth == 30);
    CHECK(odd.stats.sourceHeight == 22);
    CHECK(odd.info.width == 32);
    CHECK(odd.info.height == 24);
    CHECK(odd.info.mipLevels == stok::GpuDevice::mipLevelCount(32, 24));
    CHECK(odd.chain.size() == stok::gpuImageChainBytes(odd.info.format, 32, 24, odd.info.mipLevels));
    const Imported flat = importOk(folder, "odd.png", R"({"mips":false})");
    CHECK(flat.info.mipLevels == 1);
    CHECK(flat.chain.size() == stok::gpuImageLevelBytes(flat.info.format, 32, 24));
}

TEST_CASE("Texture import: deterministic, and the payload round-trips through the reader") {
    Folder folder("determinism");
    writeSource(folder, "picture.png", makePicture(48, 48));
    const Imported a = importOk(folder, "picture.png", "{}");
    const Imported b = importOk(folder, "picture.png", "{}");
    CHECK(a.chain == b.chain);
    const std::vector<uint8_t> payload = stok::writeTexturePayload(a.info, a.chain);
    CHECK(payload.size() == stok::TEXTURE_PAYLOAD_HEADER_SIZE + a.chain.size());
    CHECK(payload == stok::writeTexturePayload(b.info, b.chain));
    std::string error;
    const auto parsed = stok::readTexturePayload(payload, &error);
    REQUIRE_MESSAGE(parsed.has_value(), error);
    CHECK(parsed->info.format == GpuFormat::Bc7Srgb);
    CHECK(parsed->info.width == 48);
    CHECK(parsed->info.height == 48);
    CHECK(parsed->info.mipLevels == a.info.mipLevels);
    CHECK(parsed->chain.size() == a.chain.size());
    CHECK(std::memcmp(parsed->chain.data(), a.chain.data(), a.chain.size()) == 0);
}

TEST_CASE("Texture payload: damaged files are rejected with a reason") {
    Folder folder("payload");
    writeSource(folder, "picture.png", makePicture(16, 16));
    const Imported good = importOk(folder, "picture.png", "{}");
    const std::vector<uint8_t> payload = stok::writeTexturePayload(good.info, good.chain);
    std::string error;

    CHECK_FALSE(stok::readTexturePayload(std::span<const uint8_t>(payload.data(), 10), &error));
    CHECK(contains(error, "shorter"));

    std::vector<uint8_t> bad = payload;
    bad[12] = 0; // format code 0
    CHECK_FALSE(stok::readTexturePayload(bad, &error));
    CHECK(contains(error, "format code"));

    bad = payload;
    bad[40] = 1; // reserved byte
    CHECK_FALSE(stok::readTexturePayload(bad, &error));
    CHECK(contains(error, "reserved"));

    bad = payload;
    bad[0] = 18; // width 18: not a multiple of 4
    CHECK_FALSE(stok::readTexturePayload(bad, &error));
    CHECK(contains(error, "multiple of 4"));

    bad = payload;
    bad[8] = 30; // too many levels for 16x16
    CHECK_FALSE(stok::readTexturePayload(bad, &error));
    CHECK(contains(error, "mip levels"));

    bad = payload;
    bad.pop_back();
    CHECK_FALSE(stok::readTexturePayload(bad, &error));
    CHECK(contains(error, "bytes of texels"));
}

TEST_CASE("Texture import: Radiance hdr becomes BC6H, and only the hdr kind accepts it") {
    Folder folder("hdr");
    {
        // an 8x8 flat (uncompressed) RGBE file: the pixels ramp from dark to 4.0
        std::ofstream out(folder.path / "sky.hdr", std::ios::binary);
        out << "#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y 8 +X 8\n";
        for (int i = 0; i < 64; ++i) {
            const uint8_t mantissa = static_cast<uint8_t>(128 + i);
            const uint8_t texel[4] = {mantissa, static_cast<uint8_t>(mantissa / 2), 64, 130}; // exponent 130: x 4 / 256 * mantissa
            out.write(reinterpret_cast<const char *>(texel), 4);
        }
    }
    const Imported hdr = importOk(folder, "sky.hdr", "{}");
    CHECK(hdr.stats.kind == TextureKind::Hdr);
    CHECK(hdr.info.format == GpuFormat::Bc6hUfloat);
    CHECK(hdr.info.width == 8);
    CHECK(hdr.info.height == 8);
    CHECK(hdr.info.mipLevels == 4);
    CHECK(hdr.chain.size() == stok::gpuImageChainBytes(GpuFormat::Bc6hUfloat, 8, 8, 4));
    REQUIRE(hdr.stats.measured);
    CHECK_MESSAGE(hdr.stats.maxError < 0.25, "max error " << hdr.stats.maxError);
    CHECK(contains(importError(folder, "sky.hdr", R"({"kind":"color"})"), "needs the texture kind"));
}

TEST_CASE("Texture import: unreadable and undecodable sources fail with the path in the message") {
    Folder folder("errors");
    {
        std::ofstream out(folder.path / "broken.png", std::ios::binary);
        out << "this is not a png";
    }
    const std::string broken = importError(folder, "broken.png", "{}");
    CHECK(contains(broken, "broken.png"));
    CHECK(contains(broken, "cannot decode"));
    const std::string missing = importError(folder, "missing.png", "{}");
    CHECK_FALSE(missing.empty());
    CHECK(contains(importError(folder, "broken.png", R"({"kind":"shiny"})"), "kind"));
}

TEST_CASE("Texture import: one 2048x2048 BC7 texture, cook time reported (slow)" * doctest::test_suite("slow")) {
    Folder folder("big");
    writeSource(folder, "big.png", makePicture(2048, 2048));
    const Imported result = importOk(folder, "big.png", "{}");
    CHECK(result.info.format == GpuFormat::Bc7Srgb);
    CHECK(result.info.mipLevels == 12);
    CHECK(result.chain.size() == stok::gpuImageChainBytes(result.info.format, 2048, 2048, 12));
    CHECK_MESSAGE(result.stats.psnrDb > 35.0, "psnr " << result.stats.psnrDb);
    std::printf("2048x2048 BC7 import: total %.0f ms (decode %.0f, mips %.0f, compress %.0f), %llu bytes, PSNR %.2f dB, max error %.0f\n",
                result.stats.importMs, result.stats.decodeMs, result.stats.mipMs, result.stats.compressMs,
                static_cast<unsigned long long>(result.stats.chainBytes), result.stats.psnrDb, result.stats.maxError);
}
