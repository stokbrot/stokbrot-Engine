// Textures, mip chains and samplers on the real GPU (Task 2.9): the upload keeps the colour space rules, the mip chain averages
// the texels, and the samplers differ the way they should. The shaders come from the build folder.
#include "stok/core/vfs.hpp"
#include "stok/gpu/gpu_device.hpp"
#include "stok/render/renderer.hpp"
#include "stok/render/test_scene.hpp"

#include <doctest/doctest.h>

#include <atomic>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace stok;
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
        std::memcpy(view.viewProjection, identity, sizeof(identity));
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
    CHECK(scene.device->memoryStats().count[static_cast<int>(GpuMemoryTag::Texture)] == 1);
    // 16x16 with 5 levels: 16*16 + 8*8 + 4*4 + 2*2 + 1 = 341 texels of 4 bytes
    CHECK(scene.device->memoryStats().bytes[static_cast<int>(GpuMemoryTag::Texture)] >= 341 * 4);

    CHECK(renderer.destroyTexture(texture));
    CHECK_FALSE(renderer.destroyTexture(texture)); // stale
    CHECK_FALSE(renderer.destroyTexture({}));
    CHECK(renderer.textureCount() == 0);
    for (int i = 0; i < 3; ++i) { // the deletion queue frees the image once the frames in flight are done
        renderer.renderFrame({}, false);
    }
    CHECK(scene.device->memoryStats().count[static_cast<int>(GpuMemoryTag::Texture)] == 0);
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
    MeshData cube = makeColorCube();
    for (MeshVertex &vertex : cube.vertices) {
        vertex.color[0] = 4.0f;
        vertex.color[1] = 2.0f;
        vertex.color[2] = 0.25f;
    }
    const MeshHandle mesh = scene.renderer->createMesh(cube, "bright_cube", &error);
    REQUIRE_MESSAGE(!mesh.isNull(), error);

    MeshDraw draw;
    draw.mesh = mesh;
    const float identity[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    std::memcpy(draw.model, identity, sizeof(identity));
    RenderView view{.clearColor = {0.0f, 0.0f, 8.0f, 1.0f}}; // the clear colour is HDR too: blue 8.0
    makeTestCubeViewProjection(1.0f, view.viewProjection);
    view.meshes = std::span<const MeshDraw>(&draw, 1);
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
