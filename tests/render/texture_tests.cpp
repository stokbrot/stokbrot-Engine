// Textures, mip chains and samplers on the real GPU (Task 2.9): the upload keeps the colour space rules, the mip chain averages
// the texels, and the samplers differ the way they should. The shaders come from the build folder.
#include "importers/texture_importer.hpp"
#include "stok/asset/cooked_asset.hpp"
#include "stok/core/guid.hpp"
#include "stok/asset/texture_asset.hpp"
#include "stok/asset/texture_loader.hpp"
#include "stok/core/image.hpp"
#include "stok/core/vfs.hpp"
#include "stok/gpu/gpu_device.hpp"
#include "stok/render/renderer.hpp"
#include "stok/render/test_scene.hpp"

#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace stok;
// The renderer uploads two 1x1 fallback textures (white, flat normal) when it is created (Task 5.1).
constexpr uint64_t FALLBACK_UPLOADS = 2;
constexpr uint64_t FALLBACK_BYTES = 8;
constexpr uint64_t FALLBACK_TEXTURES = 2;

namespace fs = std::filesystem;

struct CleanRun {
    GpuValidationCounts validation = gpuValidationCounts();
    int64_t leaks = gpuLeakedResources();
    ~CleanRun() {
        const GpuValidationCounts now = gpuValidationCounts();
        CHECK_MESSAGE(now.errors == validation.errors, "validation errors during the test");
        CHECK_MESSAGE(now.warnings == validation.warnings, "validation warnings during the test");
        CHECK(gpuLeakedResources() == leaks);
    }
};

struct TempDir {
    fs::path path;
    TempDir() {
        static std::atomic<int> counter{0};
        path = fs::temp_directory_path() / ("stok_texture_test_" + std::to_string(counter++) + "_" +
                                            std::to_string(fs::file_time_type::clock::now().time_since_epoch().count()));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

struct Scene {
    TempDir cache;
    Vfs vfs;
    std::unique_ptr<GpuDevice> device;
    std::unique_ptr<Renderer> renderer;
    Scene(uint32_t width, uint32_t height) {
        std::string error;
        REQUIRE_MESSAGE(vfs.mountFolder("engine", STOK_TEST_ENGINE_ASSETS, 0, false, &error), error);
        REQUIRE_MESSAGE(vfs.mountFolder("cache", cache.path, 0, true, &error), error);
        device = GpuDevice::create({}, &error);
        REQUIRE_MESSAGE(device != nullptr, error);
        renderer = Renderer::create(*device, {.width = width, .height = height, .vfs = &vfs}, &error);
        REQUIRE_MESSAGE(renderer != nullptr, error);
    }

    // `texture` stretched over the whole target, with an identity camera (the quad is at depth 0.5 so the reversed-Z test passes)
    ImageRgba8 fullScreen(TextureHandle texture, SamplerKind sampler, float uvScale = 1.0f) {
        QuadDraw quad;
        quad.texture = texture;
        quad.sampler = sampler;
        quad.model[0] = quad.model[5] = 2.0f; // +-0.5 -> +-1
        quad.model[14] = 0.5f;
        quad.uvScale[0] = quad.uvScale[1] = uvScale;
        RenderView view{.clearColor = {0.0f, 0.0f, 0.0f, 1.0f}};
        const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        std::memcpy(view.list.camera.viewProjection, identity, sizeof(identity));
        view.quads = std::span<const QuadDraw>(&quad, 1);
        renderer->renderFrame(view, true);
        ImageRgba8 picture;
        std::string error;
        REQUIRE_MESSAGE(renderer->readLastCapture(&picture, &error), error);
        return picture;
    }
};

int srgbEncode(float linear) {
    const float v = linear <= 0.0031308f ? linear * 12.92f : 1.055f * std::pow(linear, 1.0f / 2.4f) - 0.055f;
    return static_cast<int>(std::lround(v * 255.0f));
}

TextureData gradient(GpuFormat format) {
    TextureData data;
    data.width = 256;
    data.height = 1;
    data.format = format;
    data.generateMips = false;
    for (uint32_t x = 0; x < 256; ++x) {
        data.pixels.insert(data.pixels.end(), {static_cast<uint8_t>(x), static_cast<uint8_t>(255 - x), static_cast<uint8_t>(x / 2), 255});
    }
    return data;
}

} // namespace

TEST_CASE("Texture: the mip chain has floor(log2(max side)) + 1 levels") {
    CHECK(GpuDevice::mipLevelCount(0, 0) == 0);
    CHECK(GpuDevice::mipLevelCount(1, 1) == 1);
    CHECK(GpuDevice::mipLevelCount(2, 1) == 2);
    CHECK(GpuDevice::mipLevelCount(256, 256) == 9);
    CHECK(GpuDevice::mipLevelCount(255, 3) == 8);
    CHECK(GpuDevice::mipLevelCount(1, 1024) == 11);
}

TEST_CASE("Texture: createTexture refuses bad input and counts live textures") {
    CleanRun clean;
    Scene scene(16, 16);
    Renderer &renderer = *scene.renderer;
    std::string error;

    TextureData data = makeCheckerTexture(4, 4);
    TextureData wrongSize = data;
    wrongSize.pixels.pop_back();
    TextureData zero = data;
    zero.width = 0;
    TextureData badFormat = data;
    badFormat.format = GpuFormat::Rgba16Float;
    for (const TextureData *bad : {&wrongSize, &zero, &badFormat}) {
        error.clear();
        CHECK(renderer.createTexture(*bad, "bad", &error).isNull());
        CHECK_FALSE(error.empty());
    }
    CHECK(renderer.textureCount() == 0);

    const TextureHandle texture = renderer.createTexture(data, "checker", &error);
    REQUIRE_MESSAGE(!texture.isNull(), error);
    CHECK(renderer.textureCount() == 1);
    CHECK(scene.device->memoryStats().count[static_cast<int>(GpuMemoryTag::Texture)] == 1 + FALLBACK_TEXTURES);
    // 16x16 with 5 levels: 16*16 + 8*8 + 4*4 + 2*2 + 1 = 341 texels of 4 bytes
    CHECK(scene.device->memoryStats().bytes[static_cast<int>(GpuMemoryTag::Texture)] >= 341 * 4);

    CHECK(renderer.destroyTexture(texture));
    CHECK_FALSE(renderer.destroyTexture(texture)); // stale
    CHECK_FALSE(renderer.destroyTexture({}));
    CHECK(renderer.textureCount() == 0);
    for (int i = 0; i < 3; ++i) { // the deletion queue frees the image once the frames in flight are done
        renderer.renderFrame({}, false);
    }
    CHECK(scene.device->memoryStats().count[static_cast<int>(GpuMemoryTag::Texture)] == FALLBACK_TEXTURES);
}

TEST_CASE("Texture: sRGB textures are decoded and data textures are not") {
    CleanRun clean;
    Scene scene(256, 4);
    std::string error;
    // an sRGB texture sampled in linear light and written to an sRGB target comes out as it went in
    const TextureHandle color = scene.renderer->createTexture(gradient(GpuFormat::Rgba8Srgb), "gradient_srgb", &error);
    REQUIRE_MESSAGE(!color.isNull(), error);
    const ImageRgba8 colorPicture = scene.fullScreen(color, SamplerKind::Nearest);
    for (uint32_t x = 0; x < 256; ++x) {
        CAPTURE(x);
        const uint8_t *p = colorPicture.pixel(x, 2);
        CHECK(std::abs(p[0] - static_cast<int>(x)) <= 1);
        CHECK(std::abs(p[1] - static_cast<int>(255 - x)) <= 1);
        CHECK(std::abs(p[2] - static_cast<int>(x / 2)) <= 1);
    }
    // a data texture holds linear values: the sRGB target encodes them, so they come out brighter
    const TextureHandle data = scene.renderer->createTexture(gradient(GpuFormat::Rgba8Unorm), "gradient_unorm", &error);
    REQUIRE_MESSAGE(!data.isNull(), error);
    const ImageRgba8 dataPicture = scene.fullScreen(data, SamplerKind::Nearest);
    for (uint32_t x = 0; x < 256; ++x) {
        CAPTURE(x);
        const uint8_t *p = dataPicture.pixel(x, 2);
        CHECK(std::abs(p[0] - srgbEncode(static_cast<float>(x) / 255.0f)) <= 1);
        CHECK(std::abs(p[1] - srgbEncode(static_cast<float>(255 - x) / 255.0f)) <= 1);
    }
}

TEST_CASE("Texture: mip levels average the texels and the samplers differ") {
    CleanRun clean;
    Scene scene(16, 16);
    std::string error;
    // a 1-texel black/white checker shown at 2.5 texels per pixel: with mips every pixel is the average (grey 0.5 -> 188 once the
    // sRGB target encodes it); without mips the pixels alias and are black, white or in between
    const TextureHandle checker = scene.renderer->createTexture(makeCheckerTexture(40, 1), "checker_1px", &error);
    REQUIRE_MESSAGE(!checker.isNull(), error);
    for (const SamplerKind kind : {SamplerKind::Trilinear, SamplerKind::Anisotropic}) {
        const ImageRgba8 picture = scene.fullScreen(checker, kind);
        for (uint32_t y = 0; y < 16; ++y) {
            for (uint32_t x = 0; x < 16; ++x) {
                CAPTURE(x);
                CAPTURE(y);
                CHECK(std::abs(picture.pixel(x, y)[0] - 188) <= 4);
            }
        }
    }
    int aliased = 0;
    const ImageRgba8 noMips = scene.fullScreen(checker, SamplerKind::LinearNoMips);
    for (uint32_t y = 0; y < 16; ++y) {
        for (uint32_t x = 0; x < 16; ++x) {
            aliased += std::abs(noMips.pixel(x, y)[0] - 188) > 12 ? 1 : 0;
        }
    }
    CHECK_MESSAGE(aliased >= 64, "without mipmaps the minified checker must alias, got ", aliased, " pixels off the average");
}

namespace {

TextureData solid(uint8_t r, uint8_t g, uint8_t b) {
    TextureData data;
    data.width = data.height = 1;
    data.format = GpuFormat::Rgba8Unorm;
    data.generateMips = false;
    data.pixels = {r, g, b, 255};
    return data;
}

} // namespace

TEST_CASE("Bindless: 8 textures in one descriptor array are picked by index") {
    CleanRun clean;
    Scene scene(16, 16);
    std::string error;
    TextureHandle textures[8];
    for (int i = 0; i < 8; ++i) {
        textures[i] = scene.renderer->createTexture(solid(static_cast<uint8_t>(i * 30), static_cast<uint8_t>(255 - i * 30), static_cast<uint8_t>(i * 7)),
                                                    "solid" + std::to_string(i), &error);
        REQUIRE_MESSAGE(!textures[i].isNull(), error);
    }
    for (const int i : {5, 2, 7, 0, 3, 6, 1, 4}) { // any order: the index decides, not the order of creation or drawing
        const ImageRgba8 picture = scene.fullScreen(textures[i], SamplerKind::Nearest);
        const uint8_t *p = picture.pixel(8, 8);
        CAPTURE(i);
        CHECK(std::abs(p[0] - srgbEncode(static_cast<float>(i * 30) / 255.0f)) <= 1);
        CHECK(std::abs(p[1] - srgbEncode(static_cast<float>(255 - i * 30) / 255.0f)) <= 1);
        CHECK(std::abs(p[2] - srgbEncode(static_cast<float>(i * 7) / 255.0f)) <= 1);
    }
}

TEST_CASE("Bindless: slots are reused after the frames in flight and the table has a limit") {
    CleanRun clean;
    Scene scene(16, 16);
    std::string error;
    // 600 create/destroy cycles with a frame in between never exceed the 256 slots because retired slots come back
    for (int i = 0; i < 600; ++i) {
        const uint8_t value = static_cast<uint8_t>(i % 200);
        const TextureHandle texture = scene.renderer->createTexture(solid(value, 0, 0), "cycle", &error);
        REQUIRE_MESSAGE(!texture.isNull(), error);
        const ImageRgba8 picture = scene.fullScreen(texture, SamplerKind::Nearest);
        if (i % 50 == 0) {
            CHECK(std::abs(picture.pixel(8, 8)[0] - srgbEncode(static_cast<float>(value) / 255.0f)) <= 1);
        }
        CHECK(scene.renderer->destroyTexture(texture));
    }
    // a full table refuses the next texture with a message
    for (int i = 0; i < 3; ++i) {
        scene.renderer->renderFrame({}, false); // the last retired slots come back after the frames in flight
    }
    std::vector<TextureHandle> all;
    for (int i = 0; i < 256; ++i) {
        const TextureHandle texture = scene.renderer->createTexture(solid(1, 2, 3), "fill", &error);
        REQUIRE_MESSAGE(!texture.isNull(), error);
        all.push_back(texture);
    }
    error.clear();
    CHECK(scene.renderer->createTexture(solid(1, 2, 3), "one too many", &error).isNull());
    CHECK_FALSE(error.empty());
    for (const TextureHandle texture : all) {
        CHECK(scene.renderer->destroyTexture(texture));
    }
}

TEST_CASE("HDR: values above 1.0 survive in the scene target until the blit clamps them") {
    CleanRun clean;
    Scene scene(32, 32);
    std::string error;
    const MeshHandle mesh = scene.renderer->createMesh(makeColorCube(), "bright_cube", &error);
    REQUIRE_MESSAGE(!mesh.isNull(), error);

    MaterialDesc brightMaterial;
    brightMaterial.baseColor[0] = 4.0f; // the colour is a factor
    brightMaterial.baseColor[1] = 2.0f;
    brightMaterial.baseColor[2] = 0.25f;
    MeshDraw draw;
    draw.mesh = mesh;
    draw.material = scene.renderer->createMaterial(brightMaterial, "bright", &error);
    REQUIRE_MESSAGE(!draw.material.isNull(), error);
    const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    std::memcpy(draw.model, identity, sizeof(identity));
    RenderView view{.clearColor = {0.0f, 0.0f, 8.0f, 1.0f}, .debugView = DebugView::BaseColor}; // the clear colour is HDR too: blue 8.0
    makeTestCubeViewProjection(1.0f, view.list.camera.viewProjection);
    view.list.draws = std::span<const MeshDraw>(&draw, 1);
    scene.renderer->renderFrame(view, true);

    std::vector<float> hdr;
    REQUIRE_MESSAGE(scene.renderer->readLastHdrCapture(&hdr, &error), error);
    REQUIRE(hdr.size() == 32u * 32u * 4u);
    ImageRgba8 ldr;
    REQUIRE_MESSAGE(scene.renderer->readLastCapture(&ldr, &error), error);

    auto texel = [&](uint32_t x, uint32_t y) { return &hdr[(static_cast<size_t>(y) * 32 + x) * 4]; };
    // corner: the clear colour, exactly as given
    CHECK(texel(0, 0)[0] == 0.0f);
    CHECK(texel(0, 0)[2] == 8.0f);
    CHECK(ldr.pixel(0, 0)[2] == 255); // the 8-bit target holds the clamped value
    // somewhere on the cube (found by the colour: the cube has red 4.0 or green 2.0 or blue 0.25 faces, each a flat colour)
    int bright = 0;
    for (uint32_t y = 0; y < 32; ++y) {
        for (uint32_t x = 0; x < 32; ++x) {
            const float *p = texel(x, y);
            if (p[0] == 4.0f) {
                ++bright;
                CHECK(p[1] == 2.0f);
                CHECK(p[2] == 0.25f);
                CHECK(ldr.pixel(x, y)[0] == 255);
                CHECK(ldr.pixel(x, y)[1] == 255);
                CHECK(std::abs(ldr.pixel(x, y)[2] - srgbEncode(0.25f)) <= 1);
            }
        }
    }
    CHECK_MESSAGE(bright > 100, "the cube must cover part of the picture, got ", bright, " pixels of value 4.0");
}

// ---- Block-compressed textures (Task 3.4a) ----

namespace {

void putU16(std::vector<uint8_t> &out, uint16_t value) {
    out.push_back(static_cast<uint8_t>(value & 0xFF));
    out.push_back(static_cast<uint8_t>(value >> 8));
}

// A BC1 block that decodes to one flat colour (RGB565 endpoint with 0 or full channels, all 16 indices 0 = colour0).
void putBc1Solid(std::vector<uint8_t> &out, uint16_t rgb565) {
    putU16(out, rgb565);
    putU16(out, 0);
    out.insert(out.end(), 4, 0);
}

// A BC4 block with red0 = 255, red1 = 0 and index 0 (255) or 1 (0) per texel: texel (x, y) of the block is 0 where (x + y) is odd and
// 255 where it is even, or the other way round with `invert`.
void putBc4Checker(std::vector<uint8_t> &out, bool invert) {
    uint64_t indices = 0;
    for (uint32_t i = 0; i < 16; ++i) {
        const bool odd = ((i % 4) + (i / 4)) % 2 == 1;
        const uint64_t index = (odd != invert) ? 1 : 0; // 1 = red1 = 0
        indices |= index << (3 * i);
    }
    out.push_back(255);
    out.push_back(0);
    for (int byte = 0; byte < 6; ++byte) {
        out.push_back(static_cast<uint8_t>((indices >> (8 * byte)) & 0xFF));
    }
}

TextureData bcChain(GpuFormat format, uint32_t width, uint32_t height, uint32_t levels) {
    TextureData data;
    data.width = width;
    data.height = height;
    data.format = format;
    data.mipLevels = levels;
    data.generateMips = false;
    data.pixels.assign(gpuImageChainBytes(format, width, height, levels), 0);
    return data;
}

} // namespace

TEST_CASE("BC: block sizes and chain sizes follow the block layout") {
    CHECK(gpuFormatIsCompressed(GpuFormat::Bc7Srgb));
    CHECK_FALSE(gpuFormatIsCompressed(GpuFormat::Rgba8Srgb));
    CHECK(gpuFormatBlockWidth(GpuFormat::Bc1Unorm) == 4);
    CHECK(gpuFormatBlockWidth(GpuFormat::Rgba16Float) == 1);
    CHECK(gpuFormatBlockBytes(GpuFormat::Bc1Unorm) == 8);
    CHECK(gpuFormatBlockBytes(GpuFormat::Bc1Srgb) == 8);
    CHECK(gpuFormatBlockBytes(GpuFormat::Bc4Unorm) == 8);
    for (const GpuFormat format : {GpuFormat::Bc3Unorm, GpuFormat::Bc3Srgb, GpuFormat::Bc5Unorm, GpuFormat::Bc6hUfloat, GpuFormat::Bc7Unorm,
                                   GpuFormat::Bc7Srgb}) {
        CHECK(gpuFormatBlockBytes(format) == 16);
    }
    CHECK(gpuFormatBlockBytes(GpuFormat::Rgba8Unorm) == 4);
    CHECK(gpuFormatBytesPerPixel(GpuFormat::Bc7Unorm) == 0);
    // whole blocks per level: a 1x1 level still takes a block
    CHECK(gpuImageLevelBytes(GpuFormat::Bc1Unorm, 8, 8) == 32);
    CHECK(gpuImageLevelBytes(GpuFormat::Bc1Unorm, 2, 2) == 8);
    CHECK(gpuImageLevelBytes(GpuFormat::Bc1Unorm, 1, 1) == 8);
    CHECK(gpuImageLevelBytes(GpuFormat::Bc7Unorm, 5, 9) == 2 * 3 * 16);
    CHECK(gpuImageLevelBytes(GpuFormat::Bc7Unorm, 0, 4) == 0);
    CHECK(gpuImageLevelBytes(GpuFormat::Rgba8Unorm, 3, 5) == 60);
    CHECK(gpuImageChainBytes(GpuFormat::Bc1Unorm, 8, 8, 4) == 32 + 8 + 8 + 8);
    CHECK(gpuImageChainBytes(GpuFormat::Bc7Unorm, 16, 16, 5) == 16 * 16 + 16 * 4 + 16 + 16 + 16);
    CHECK(gpuImageChainBytes(GpuFormat::Rgba8Unorm, 16, 16, 5) == 341 * 4);
}

TEST_CASE("BC: invalid sizes, mip counts and data are refused before Vulkan") {
    CleanRun clean;
    Scene scene(16, 16);
    std::string error;
    const TextureData good = bcChain(GpuFormat::Bc1Unorm, 8, 8, 4);

    TextureData notMultiple = bcChain(GpuFormat::Bc1Unorm, 6, 8, 1);
    TextureData noChain = good;
    noChain.mipLevels = 0;
    TextureData tooManyLevels = good;
    tooManyLevels.mipLevels = 5; // 8x8 has 4
    tooManyLevels.pixels.assign(gpuImageChainBytes(GpuFormat::Bc1Unorm, 8, 8, 5), 0);
    TextureData shortData = good;
    shortData.pixels.pop_back();
    TextureData longData = good;
    longData.pixels.push_back(0);
    TextureData zeroWidth = good;
    zeroWidth.width = 0;
    for (const TextureData *bad : {&notMultiple, &noChain, &tooManyLevels, &shortData, &longData, &zeroWidth}) {
        error.clear();
        CHECK(scene.renderer->createTexture(*bad, "bad_bc", &error).isNull());
        CHECK_FALSE(error.empty());
    }
    CHECK(scene.renderer->textureCount() == 0);

    // the GPU layer refuses the same things itself
    GpuImageDesc desc;
    desc.width = 6;
    desc.height = 8;
    desc.format = GpuFormat::Bc1Unorm;
    desc.usage = GpuImageUsage::Sampled | GpuImageUsage::TransferDst;
    desc.name = "bc_bad_size";
    error.clear();
    CHECK(scene.device->createImage(desc, &error).isNull());
    CHECK_FALSE(error.empty());

    desc.width = 8;
    desc.name = "bc_image";
    const GpuImageHandle image = scene.device->createImage(desc, &error);
    REQUIRE_MESSAGE(!image.isNull(), error);
    const std::vector<uint8_t> bytes(gpuImageChainBytes(GpuFormat::Bc1Unorm, 8, 8, 1), 0);
    error.clear();
    CHECK_FALSE(scene.device->uploadToImage(image, bytes.data(), bytes.size(), false, &error)); // compressed: use uploadMipChain
    CHECK_FALSE(error.empty());
    error.clear();
    CHECK_FALSE(scene.device->uploadMipChain(image, bytes.data(), bytes.size() - 1, &error));
    CHECK_FALSE(error.empty());
    CHECK(scene.device->uploadMipChain(image, bytes.data(), bytes.size(), &error));
    scene.device->destroyImage(image);

    // a good texture is accepted
    const TextureHandle texture = scene.renderer->createTexture(good, "good_bc", &error);
    CHECK_MESSAGE(!texture.isNull(), error);
    CHECK(scene.renderer->destroyTexture(texture));
}

TEST_CASE("BC1: hand-built blocks sample back as exactly the colours they hold") {
    CleanRun clean;
    Scene scene(8, 8);
    std::string error;
    // 8x8 = 2x2 blocks: yellow, cyan / white, black (RGB565 with full or empty channels decodes exactly), then 3 more levels (magenta)
    TextureData data;
    data.width = data.height = 8;
    data.format = GpuFormat::Bc1Unorm;
    data.mipLevels = 4;
    data.generateMips = false;
    putBc1Solid(data.pixels, 0xFFE0); // yellow
    putBc1Solid(data.pixels, 0x07FF); // cyan
    putBc1Solid(data.pixels, 0xFFFF); // white
    putBc1Solid(data.pixels, 0x0000); // black
    for (int level = 1; level < 4; ++level) {
        putBc1Solid(data.pixels, 0xF81F); // magenta
    }
    REQUIRE(data.pixels.size() == gpuImageChainBytes(GpuFormat::Bc1Unorm, 8, 8, 4));
    const TextureHandle texture = scene.renderer->createTexture(data, "bc1_blocks", &error);
    REQUIRE_MESSAGE(!texture.isNull(), error);
    CHECK(scene.device->memoryStats().bytes[static_cast<int>(GpuMemoryTag::Texture)] >= 56);

    const ImageRgba8 picture = scene.fullScreen(texture, SamplerKind::Nearest);
    const uint8_t expected[2][2][3] = {{{255, 255, 0}, {0, 255, 255}}, {{255, 255, 255}, {0, 0, 0}}};
    for (uint32_t y = 0; y < 8; ++y) {
        for (uint32_t x = 0; x < 8; ++x) {
            CAPTURE(x);
            CAPTURE(y);
            const uint8_t *p = picture.pixel(x, y);
            const uint8_t *want = expected[(7 - y) / 4][x / 4]; // fullScreen uses the identity camera, whose clip y points down: the picture is upside down
            CHECK(p[0] == want[0]);
            CHECK(p[1] == want[1]);
            CHECK(p[2] == want[2]);
        }
    }
    CHECK(scene.renderer->destroyTexture(texture));
}

TEST_CASE("BC4: a hand-built checker keeps its texel addressing through the block layout") {
    CleanRun clean;
    Scene scene(8, 4);
    std::string error;
    TextureData data;
    data.width = 8;
    data.height = 4;
    data.format = GpuFormat::Bc4Unorm;
    data.mipLevels = 4; // 8x4, 4x2, 2x1, 1x1
    data.generateMips = false;
    putBc4Checker(data.pixels, false);
    putBc4Checker(data.pixels, true);
    for (int level = 1; level < 4; ++level) {
        putBc4Checker(data.pixels, false);
    }
    REQUIRE(data.pixels.size() == gpuImageChainBytes(GpuFormat::Bc4Unorm, 8, 4, 4));
    const TextureHandle texture = scene.renderer->createTexture(data, "bc4_checker", &error);
    REQUIRE_MESSAGE(!texture.isNull(), error);

    const ImageRgba8 picture = scene.fullScreen(texture, SamplerKind::Nearest);
    for (uint32_t y = 0; y < 4; ++y) {
        for (uint32_t x = 0; x < 8; ++x) {
            CAPTURE(x);
            CAPTURE(y);
            const bool odd = ((x % 4) + (3 - y)) % 2 == 1; // the identity camera shows the texture upside down
            const bool inverted = x >= 4;
            const int red = (odd != inverted) ? 0 : 255;
            const uint8_t *p = picture.pixel(x, y);
            CHECK(p[0] == red);
            CHECK(p[1] == 0); // BC4 is one channel: green and blue read 0
            CHECK(p[2] == 0);
        }
    }
    CHECK(scene.renderer->destroyTexture(texture));
}

TEST_CASE("Cooked texture: a PNG goes through the importer, the cooked file and the GPU and comes back within tolerance") {
    CleanRun clean;
    Scene scene(64, 64);
    std::string error;

    // the source: a 64x64 colour picture written as PNG into a project folder
    TempDir project;
    ImageRgba8 source;
    source.width = source.height = 64;
    source.pixels.resize(64 * 64 * 4);
    for (uint32_t y = 0; y < 64; ++y) {
        for (uint32_t x = 0; x < 64; ++x) {
            uint8_t *p = source.pixels.data() + (static_cast<size_t>(y) * 64 + x) * 4;
            p[0] = static_cast<uint8_t>(x * 4);
            p[1] = static_cast<uint8_t>(y * 4);
            p[2] = ((x / 8 + y / 8) % 2 == 0) ? 220 : 40;
            p[3] = 255;
        }
    }
    REQUIRE_MESSAGE(writePng(project.path / "picture.png", source, &error), error);
    REQUIRE_MESSAGE(scene.vfs.mountFolder("project", project.path, 0, false, &error), error);

    // import -> payload -> cooked file in cache://cooked
    TextureImportSettings settings;
    TextureAssetInfo info;
    std::vector<uint8_t> chain;
    TextureImportStats stats;
    REQUIRE_MESSAGE(importTexture(scene.vfs, "project://picture.png", settings, true, &info, &chain, &stats, &error), error);
    const Guid guid = *Guid::parse("00112233445566778899aabbccddeeff");
    const std::vector<uint8_t> payload = writeTexturePayload(info, chain);
    CookedHeader header;
    header.type = AssetType::Texture;
    header.typeVersion = cookedTypeVersion(AssetType::Texture);
    header.importerVersion = cookedImporterVersion(AssetType::Texture);
    header.guid = guid;
    REQUIRE_MESSAGE(writeCookedFile(scene.vfs, header, payload, &error), error);

    // load it back like the player does and upload it
    TextureData data;
    REQUIRE_MESSAGE(loadCookedTexture(scene.vfs, guid, &data, &error), error);
    CHECK(data.format == GpuFormat::Bc7Srgb);
    CHECK(data.mipLevels == 7);
    CHECK_FALSE(data.generateMips);
    const TextureHandle texture = scene.renderer->createTexture(data, "cooked_picture", &error);
    REQUIRE_MESSAGE(!texture.isNull(), error);

    // a wrong GUID or a wrong asset type is refused with a message
    CHECK_FALSE(loadCookedTexture(scene.vfs, *Guid::parse("ffeeddccbbaa99887766554433221100"), &data, &error));
    CHECK_FALSE(error.empty());

    // a 64x64 target shows level 0 texel for texel (the identity camera turns the picture upside down)
    const ImageRgba8 picture = scene.fullScreen(texture, SamplerKind::Nearest);
    REQUIRE(picture.width == 64);
    REQUIRE(picture.height == 64);
    int worst = 0;
    double sum = 0.0;
    for (uint32_t y = 0; y < 64; ++y) {
        for (uint32_t x = 0; x < 64; ++x) {
            const uint8_t *got = picture.pixel(x, y);
            const uint8_t *want = source.pixel(x, 63 - y);
            for (int c = 0; c < 3; ++c) {
                const int difference = std::abs(int(got[c]) - int(want[c]));
                worst = std::max(worst, difference);
                sum += difference;
            }
        }
    }
    const double mean = sum / (64.0 * 64.0 * 3.0);
    std::printf("cooked BC7 texture on the GPU vs the source PNG: max channel difference %d, mean %.3f (importer's own decode-back: max %.0f)\n", worst, mean,
                stats.maxError);
    CHECK_MESSAGE(worst <= 16, "max channel difference " << worst);
    CHECK_MESSAGE(mean < 3.0, "mean channel difference " << mean);
    CHECK(scene.renderer->destroyTexture(texture));
}
