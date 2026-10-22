// Task 5.7: sky and image-based lighting. The furnace test (a white sphere in a white environment is white at every roughness, for dielectrics and
// metals), the BRDF lookup table and the irradiance map against CPU integrals, the sky background against the CPU sky, an HDRI mapping, the
// Radiance decoder, and "recomputed only on change".
#include "stok/core/frame_stats.hpp"
#include "stok/core/vfs.hpp"
#include "stok/gpu/gpu_device.hpp"
#include "stok/render/camera.hpp"
#include "stok/render/renderer.hpp"
#include "stok/render/test_scene.hpp"

#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace stok;
namespace fs = std::filesystem;
using vec3 = glm::dvec3;

constexpr double PI = 3.14159265358979323846;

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
        path = fs::temp_directory_path() / ("stok_env_test_" + std::to_string(counter++) + "_" +
                                            std::to_string(fs::file_time_type::clock::now().time_since_epoch().count()));
        fs::create_directories(path);
    }
    ~TempDir() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

struct Rig {
    TempDir cache;
    Vfs vfs;
    std::unique_ptr<GpuDevice> device;
    std::unique_ptr<Renderer> renderer;
    Rig(uint32_t width, uint32_t height) {
        std::string error;
        REQUIRE_MESSAGE(vfs.mountFolder("engine", STOK_TEST_ENGINE_ASSETS, 0, false, &error), error);
        REQUIRE_MESSAGE(vfs.mountFolder("cache", cache.path, 0, true, &error), error);
        device = GpuDevice::create({}, &error);
        REQUIRE_MESSAGE(device != nullptr, error);
        renderer = Renderer::create(*device, {.width = width, .height = height, .vfs = &vfs}, &error);
        REQUIRE_MESSAGE(renderer != nullptr, error);
    }
    std::vector<float> hdr() {
        std::vector<float> rgba;
        std::string error;
        REQUIRE_MESSAGE(renderer->readLastHdrCapture(&rgba, &error), error);
        return rgba;
    }
    nlohmann::json stats() {
        FrameStats stats;
        renderer->reportStats(stats);
        const fs::path file = cache.path / "stats.json";
        std::string error;
        REQUIRE_MESSAGE(stats.writeJson(file, &error), error);
        std::ifstream in(file);
        return nlohmann::json::parse(in)["counters"];
    }
    std::vector<float> map(EnvironmentMap which, uint32_t mip, uint32_t *size) {
        std::vector<float> rgba;
        std::string error;
        REQUIRE_MESSAGE(renderer->readEnvironmentMap(which, mip, &rgba, size, &error), error);
        return rgba;
    }
};

// ---- the CPU references: shaders/lib/sky.slang and the texel directions of shaders/ibl.slang ----

vec3 skyRadiance(const vec3 &d, const vec3 &sun) {
    const vec3 zenith(0.18, 0.35, 0.75);
    const vec3 horizon(0.75, 0.82, 0.90);
    const vec3 ground(0.25, 0.22, 0.20);
    const double h = d.y;
    vec3 color = h >= 0.0 ? glm::mix(horizon, zenith, std::pow(std::clamp(h, 0.0, 1.0), 0.5)) : glm::mix(horizon, ground, std::pow(std::clamp(-h, 0.0, 1.0), 0.4));
    color += vec3(1.0, 0.85, 0.6) * 8.0 * std::pow(std::clamp(glm::dot(d, sun), 0.0, 1.0), 200.0);
    return color;
}

const vec3 DEFAULT_SUN = glm::normalize(vec3(0.4, 0.8, 0.3));

// the Vulkan cube map convention: face order +X -X +Y -Y +Z -Z, st in -1..1 with y pointing down the face
vec3 cubeDirection(uint32_t face, double sx, double sy) {
    switch (face) {
    case 0: return glm::normalize(vec3(1.0, -sy, -sx));
    case 1: return glm::normalize(vec3(-1.0, -sy, sx));
    case 2: return glm::normalize(vec3(sx, 1.0, sy));
    case 3: return glm::normalize(vec3(sx, -1.0, -sy));
    case 4: return glm::normalize(vec3(sx, -sy, 1.0));
    default: return glm::normalize(vec3(-sx, -sy, -1.0));
    }
}

vec3 texelDirection(uint32_t face, uint32_t x, uint32_t y, uint32_t size) {
    return cubeDirection(face, (x + 0.5) / size * 2.0 - 1.0, (y + 0.5) / size * 2.0 - 1.0);
}

// E / pi of the sky for a normal: the cosine-weighted mean radiance, a fine grid in double precision
vec3 referenceIrradiance(const vec3 &n, const vec3 &sun) {
    const vec3 up = std::abs(n.y) < 0.999 ? vec3(0, 1, 0) : vec3(1, 0, 0);
    const vec3 t = glm::normalize(glm::cross(up, n));
    const vec3 b = glm::cross(n, t);
    constexpr int THETA = 192;
    constexpr int PHI = 384;
    vec3 sum(0.0);
    double weights = 0.0;
    for (int j = 0; j < THETA; ++j) {
        const double theta = (j + 0.5) / THETA * 0.5 * PI;
        const double w = std::cos(theta) * std::sin(theta);
        for (int i = 0; i < PHI; ++i) {
            const double phi = (i + 0.5) / PHI * 2.0 * PI;
            const vec3 l = t * (std::sin(theta) * std::cos(phi)) + b * (std::sin(theta) * std::sin(phi)) + n * std::cos(theta);
            sum += skyRadiance(l, sun) * w;
            weights += w;
        }
    }
    return sum / weights;
}

// the split-sum BRDF integral of shaders/ibl.slang csBrdf in double precision with many more samples
glm::dvec2 referenceBrdf(double nDotV, double roughness) {
    const double alpha = std::max(roughness * roughness, 0.002);
    const double a2 = alpha * alpha;
    const vec3 v(std::sqrt(1.0 - nDotV * nDotV), 0.0, nDotV);
    constexpr uint32_t SAMPLES = 8192;
    double scale = 0.0;
    double bias = 0.0;
    for (uint32_t k = 0; k < SAMPLES; ++k) {
        uint32_t bits = k;
        bits = (bits << 16u) | (bits >> 16u);
        bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
        bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
        bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
        bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
        const double xi1 = static_cast<double>(k) / SAMPLES;
        const double xi2 = static_cast<double>(bits) * 2.3283064365386963e-10;
        const double phi = 2.0 * PI * xi1;
        const double cosTheta = std::sqrt((1.0 - xi2) / (1.0 + (a2 - 1.0) * xi2));
        const double sinTheta = std::sqrt(std::max(1.0 - cosTheta * cosTheta, 0.0));
        const vec3 h(sinTheta * std::cos(phi), sinTheta * std::sin(phi), cosTheta);
        const vec3 l = 2.0 * glm::dot(v, h) * h - v;
        const double nDotL = std::clamp(l.z, 0.0, 1.0);
        const double nDotH = std::clamp(h.z, 0.0, 1.0);
        const double vDotH = std::clamp(glm::dot(v, h), 0.0, 1.0);
        if (nDotL > 0.0 && nDotH > 0.0) {
            const double gv = nDotL * std::sqrt(nDotV * nDotV * (1.0 - a2) + a2);
            const double gl = nDotV * std::sqrt(nDotL * nDotL * (1.0 - a2) + a2);
            const double visibility = 0.5 / std::max(gv + gl, 1e-5);
            const double gVis = 4.0 * visibility * nDotL * vDotH / nDotH;
            const double fc = std::pow(1.0 - vDotH, 5.0);
            scale += (1.0 - fc) * gVis;
            bias += fc * gVis;
        }
    }
    return {scale / SAMPLES, bias / SAMPLES};
}

// A camera at the origin (or `eye`) looking along `direction` with the given vertical field of view; a view with one tiny sphere far outside the
// frustum, so the frame is lit (the sky background is only drawn in lit views) and nothing else is in the picture.
struct SkyShot {
    Camera camera;
    glm::mat4 viewProjection;
};

SkyShot makeShot(const glm::vec3 &direction, float fovDegrees, float aspect) {
    SkyShot shot;
    shot.camera.position = {0.0f, 0.0f, 0.0f};
    shot.camera.target = direction;
    shot.camera.fovY = glm::radians(fovDegrees);
    shot.viewProjection = cameraViewProjection(shot.camera, aspect);
    return shot;
}

// the world direction through the middle of pixel (px, py)
vec3 pixelDirection(const glm::mat4 &viewProjection, const vec3 &eye, uint32_t px, uint32_t py, uint32_t width, uint32_t height) {
    const glm::dmat4 inverse = glm::inverse(glm::dmat4(viewProjection));
    const glm::dvec4 farPoint = inverse * glm::dvec4((px + 0.5) / width * 2.0 - 1.0, (py + 0.5) / height * 2.0 - 1.0, 1.0, 1.0);
    return glm::normalize(vec3(farPoint) / farPoint.w - eye);
}

} // namespace

TEST_CASE("Environment: a Radiance file decodes, flat and run-length encoded, and broken files are refused") {
    const std::string header = "#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n";
    const auto bytesOf = [](const std::string &text, std::initializer_list<uint8_t> pixels) {
        std::vector<uint8_t> bytes;
        for (const char c : text) {
            bytes.push_back(static_cast<uint8_t>(c));
        }
        bytes.insert(bytes.end(), pixels.begin(), pixels.end());
        return bytes;
    };
    std::string error;
    HdrImage image;
    SUBCASE("flat pixels: mantissa * 2^(exponent - 136)") {
        // 2 x 1: (128, 64, 32, 129) = (1, 0.5, 0.25); (0, 0, 0, 0) = black
        const std::vector<uint8_t> file = bytesOf(header + "-Y 1 +X 2\n", {128, 64, 32, 129, 0, 0, 0, 0});
        REQUIRE_MESSAGE(decodeRadianceHdr(file, &image, &error), error);
        CHECK(image.width == 2);
        CHECK(image.height == 1);
        REQUIRE(image.rgb.size() == 6);
        CHECK(image.rgb[0] == doctest::Approx(1.0f));
        CHECK(image.rgb[1] == doctest::Approx(0.5f));
        CHECK(image.rgb[2] == doctest::Approx(0.25f));
        CHECK(image.rgb[3] == 0.0f);
    }
    SUBCASE("run-length encoded scanlines (width 8): one run per channel") {
        std::vector<uint8_t> pixels = {2, 2, 0, 8};
        for (const int value : {128, 64, 32, 129}) {
            pixels.push_back(136); // a run of 8
            pixels.push_back(static_cast<uint8_t>(value));
        }
        std::vector<uint8_t> file;
        for (const char c : header) {
            file.push_back(static_cast<uint8_t>(c));
        }
        const std::string resolution = "-Y 1 +X 8\n";
        for (const char c : resolution) {
            file.push_back(static_cast<uint8_t>(c));
        }
        file.insert(file.end(), pixels.begin(), pixels.end());
        REQUIRE_MESSAGE(decodeRadianceHdr(file, &image, &error), error);
        REQUIRE(image.rgb.size() == 24);
        for (size_t i = 0; i < 8; ++i) {
            CHECK(image.rgb[i * 3 + 0] == doctest::Approx(1.0f));
            CHECK(image.rgb[i * 3 + 1] == doctest::Approx(0.5f));
            CHECK(image.rgb[i * 3 + 2] == doctest::Approx(0.25f));
        }
    }
    SUBCASE("a literal run inside an encoded scanline") {
        std::vector<uint8_t> file;
        for (const char c : header) {
            file.push_back(static_cast<uint8_t>(c));
        }
        const std::string resolution = "-Y 1 +X 8\n";
        for (const char c : resolution) {
            file.push_back(static_cast<uint8_t>(c));
        }
        file.insert(file.end(), {2, 2, 0, 8});
        for (int channel = 0; channel < 4; ++channel) {
            file.push_back(8); // 8 literal values
            for (uint8_t i = 0; i < 8; ++i) {
                file.push_back(channel == 3 ? 136 : static_cast<uint8_t>(i * 16)); // exponent 136: the mantissa is the value
            }
        }
        REQUIRE_MESSAGE(decodeRadianceHdr(file, &image, &error), error);
        for (size_t i = 0; i < 8; ++i) {
            CHECK(image.rgb[i * 3] == doctest::Approx(static_cast<float>(i * 16)));
        }
    }
    SUBCASE("refused: wrong signature, truncated data, unsupported orientation, zero size") {
        CHECK_FALSE(decodeRadianceHdr(bytesOf("P6\n1 1\n255\n", {0, 0, 0}), &image, &error));
        CHECK_FALSE(error.empty());
        CHECK_FALSE(decodeRadianceHdr(bytesOf(header + "-Y 1 +X 2\n", {128, 64, 32, 129}), &image, &error));
        CHECK_FALSE(decodeRadianceHdr(bytesOf(header + "+Y 1 +X 1\n", {128, 64, 32, 129}), &image, &error));
        CHECK_FALSE(decodeRadianceHdr(bytesOf(header + "-Y 0 +X 1\n", {}), &image, &error));
    }
}

TEST_CASE("Environment: furnace test - a white sphere in a white environment is white within 2 percent, every roughness, metallic 0 and 1") {
    CleanRun clean;
    constexpr uint32_t WIDTH = 400;
    constexpr uint32_t HEIGHT = 200;
    Rig rig(WIDTH, HEIGHT);
    std::string error;
    const MeshHandle mesh = rig.renderer->createMesh(makeUvSphere(0.5f, 96, 48), "furnace_sphere", &error);
    REQUIRE_MESSAGE(!mesh.isNull(), error);

    constexpr int ROUGHNESS_COUNT = 5;
    const float roughness[ROUGHNESS_COUNT] = {0.0f, 0.25f, 0.5f, 0.75f, 1.0f};
    std::vector<MeshDraw> draws;
    for (int metallic = 0; metallic < 2; ++metallic) {
        for (int i = 0; i < ROUGHNESS_COUNT; ++i) {
            MaterialDesc desc; // base colour white
            desc.metallic = static_cast<float>(metallic);
            desc.roughness = roughness[i];
            MeshDraw draw;
            draw.mesh = mesh;
            draw.material = rig.renderer->createMaterial(desc, "furnace_material", &error);
            REQUIRE_MESSAGE(!draw.material.isNull(), error);
            draw.model[12] = static_cast<float>(i - 2);
            draw.model[13] = metallic == 0 ? 0.55f : -0.55f;
            draws.push_back(draw);
        }
    }
    Camera camera;
    camera.fovY = glm::radians(30.0f);
    camera.position = {0.0f, 0.0f, 6.0f};
    camera.target = {0.0f, 0.0f, 0.0f};
    const glm::mat4 viewProjection = cameraViewProjection(camera, static_cast<float>(WIDTH) / HEIGHT);
    RenderView view{.clearColor = {0.0f, 0.0f, 0.0f, 1.0f}};
    std::copy(&viewProjection[0][0], &viewProjection[0][0] + 16, view.list.camera.viewProjection);
    std::copy(&camera.position[0], &camera.position[0] + 3, view.list.camera.position);
    view.list.draws = draws; // no lights, no ambient: all the light is the environment
    view.environment.mode = EnvironmentMode::Color;
    view.environment.showBackground = false;
    rig.renderer->renderFrame(view, true);
    const std::vector<float> hdr = rig.hdr();

    const glm::dmat4 inverse = glm::inverse(glm::dmat4(viewProjection));
    const vec3 eye(camera.position);
    auto project = [&](const vec3 &world) {
        const glm::dvec4 clip = glm::dmat4(viewProjection) * glm::dvec4(world, 1.0);
        return glm::dvec2((clip.x / clip.w * 0.5 + 0.5) * WIDTH, (clip.y / clip.w * 0.5 + 0.5) * HEIGHT);
    };
    static const glm::dvec2 OFFSETS[5] = {{0.0, 0.0}, {-0.5, 0.3}, {0.5, -0.3}, {0.3, 0.6}, {-0.3, -0.6}};
    double worst = 0.0;
    int samples = 0;
    for (size_t sphere = 0; sphere < draws.size(); ++sphere) {
        const vec3 center(draws[sphere].model[12], draws[sphere].model[13], 0.0);
        const glm::dvec2 centerPixel = project(center);
        const double radiusPixels = std::abs(project(center + vec3(0.5, 0.0, 0.0)).x - centerPixel.x);
        for (const glm::dvec2 &offset : OFFSETS) {
            const int px = static_cast<int>(std::floor(centerPixel.x + offset.x * radiusPixels * 0.8));
            const int py = static_cast<int>(std::floor(centerPixel.y + offset.y * radiusPixels * 0.8));
            const float *actual = &hdr[(static_cast<size_t>(py) * WIDTH + static_cast<size_t>(px)) * 4];
            for (int c = 0; c < 3; ++c) {
                const double difference = std::abs(actual[c] - 1.0);
                worst = std::max(worst, difference);
                CHECK_MESSAGE(difference < 0.02, "sphere " << sphere << " (metallic " << sphere / ROUGHNESS_COUNT << ", roughness " << roughness[sphere % ROUGHNESS_COUNT]
                                                           << ") pixel (" << px << ", " << py << ") channel " << c << ": " << actual[c]);
            }
            ++samples;
        }
    }
    CHECK(samples == 50);
    MESSAGE("largest deviation from 1 over " << samples << " pixels: " << worst);
    (void)inverse;
    (void)eye;
}

TEST_CASE("Environment: every map of a uniform environment holds that colour (environment mips, irradiance, every prefiltered roughness)") {
    CleanRun clean;
    Rig rig(64, 64);
    std::string error;
    const MeshHandle mesh = rig.renderer->createMesh(makeUvSphere(0.5f, 16, 8), "map_sphere", &error);
    REQUIRE_MESSAGE(!mesh.isNull(), error);
    MeshDraw draw;
    draw.mesh = mesh;
    draw.model[12] = 500.0f; // outside the frustum: the frame is lit, which is all that is needed to bake
    RenderView view;
    view.list.draws = std::span<const MeshDraw>(&draw, 1);
    view.environment.mode = EnvironmentMode::Color;
    view.environment.color[0] = 0.5f;
    view.environment.color[1] = 0.7f;
    view.environment.color[2] = 0.9f;
    rig.renderer->renderFrame(view, false);

    const auto expectUniform = [&](EnvironmentMap which, uint32_t mip, const char *name) {
        uint32_t size = 0;
        const std::vector<float> texels = rig.map(which, mip, &size);
        REQUIRE(texels.size() == static_cast<size_t>(size) * size * 6 * 4);
        double worst = 0.0;
        for (size_t i = 0; i < texels.size(); i += 4) {
            worst = std::max({worst, std::abs(texels[i] - 0.5), std::abs(texels[i + 1] - 0.7), std::abs(texels[i + 2] - 0.9)});
        }
        CHECK_MESSAGE(worst < 0.01, name << " mip " << mip << ": largest deviation " << worst);
    };
    for (uint32_t mip = 0; mip < 9; ++mip) {
        expectUniform(EnvironmentMap::Environment, mip, "environment");
    }
    expectUniform(EnvironmentMap::Irradiance, 0, "irradiance");
    for (uint32_t mip = 0; mip < 8; ++mip) {
        expectUniform(EnvironmentMap::Specular, mip, "specular");
    }
}

TEST_CASE("Environment: the BRDF lookup table matches a CPU integration of the same BRDF") {
    CleanRun clean;
    Rig rig(64, 64);
    std::string error;
    const MeshHandle mesh = rig.renderer->createMesh(makeUvSphere(0.5f, 16, 8), "lut_sphere", &error);
    REQUIRE_MESSAGE(!mesh.isNull(), error);
    MeshDraw draw;
    draw.mesh = mesh;
    draw.model[12] = 500.0f;
    RenderView view;
    view.list.draws = std::span<const MeshDraw>(&draw, 1);
    view.environment.mode = EnvironmentMode::Sky;
    rig.renderer->renderFrame(view, false);

    uint32_t size = 0;
    const std::vector<float> lut = rig.map(EnvironmentMap::BrdfLut, 0, &size);
    REQUIRE(size == 128);
    REQUIRE(lut.size() == 128u * 128u * 4u);
    double worst = 0.0;
    int compared = 0;
    for (const uint32_t y : {3u, 20u, 45u, 64u, 90u, 127u}) {
        for (const uint32_t x : {2u, 15u, 40u, 70u, 100u, 127u}) {
            const double nDotV = (x + 0.5) / size;
            const double roughness = (y + 0.5) / size;
            const glm::dvec2 expected = referenceBrdf(nDotV, roughness);
            const float *actual = &lut[(static_cast<size_t>(y) * size + x) * 4];
            worst = std::max({worst, std::abs(actual[0] - expected.x), std::abs(actual[1] - expected.y)});
            CHECK_MESSAGE(std::abs(actual[0] - expected.x) < 0.02, "scale at N.V " << nDotV << ", roughness " << roughness << ": GPU " << actual[0] << ", CPU " << expected.x);
            CHECK_MESSAGE(std::abs(actual[1] - expected.y) < 0.02, "bias at N.V " << nDotV << ", roughness " << roughness << ": GPU " << actual[1] << ", CPU " << expected.y);
            ++compared;
        }
    }
    CHECK(compared == 36);
    MESSAGE("largest absolute difference over " << compared << " texels: " << worst);
    // physical bounds: the scale and the bias are fractions of the light, and together at most all of it
    for (size_t i = 0; i < lut.size(); i += 4) {
        CHECK(lut[i] >= -1e-3f);
        CHECK(lut[i + 1] >= -1e-3f);
        CHECK(lut[i] + lut[i + 1] <= 1.02f);
    }
}

TEST_CASE("Environment: the sky cube and the irradiance map match the CPU sky") {
    CleanRun clean;
    Rig rig(64, 64);
    std::string error;
    const MeshHandle mesh = rig.renderer->createMesh(makeUvSphere(0.5f, 16, 8), "sky_sphere", &error);
    REQUIRE_MESSAGE(!mesh.isNull(), error);
    MeshDraw draw;
    draw.mesh = mesh;
    draw.model[12] = 500.0f;
    RenderView view;
    view.list.draws = std::span<const MeshDraw>(&draw, 1);
    view.environment.mode = EnvironmentMode::Sky; // the default sun
    rig.renderer->renderFrame(view, false);

    uint32_t size = 0;
    const std::vector<float> cube = rig.map(EnvironmentMap::Environment, 0, &size);
    REQUIRE(size == 256);
    double worstSky = 0.0;
    int skySamples = 0;
    for (uint32_t face = 0; face < 6; ++face) {
        for (const uint32_t y : {4u, 70u, 128u, 200u, 251u}) {
            for (const uint32_t x : {3u, 90u, 129u, 180u, 252u}) {
                const vec3 d = texelDirection(face, x, y, size);
                const vec3 expected = skyRadiance(d, DEFAULT_SUN);
                const float *actual = &cube[((static_cast<size_t>(face) * size + y) * size + x) * 4];
                for (int c = 0; c < 3; ++c) {
                    const double difference = std::abs(actual[c] - expected[c]) / std::max(expected[c], 0.05);
                    worstSky = std::max(worstSky, difference);
                    CHECK_MESSAGE(difference < 0.01, "face " << face << " texel (" << x << ", " << y << ") channel " << c << ": GPU " << actual[c] << ", CPU " << expected[c]);
                }
                ++skySamples;
            }
        }
    }
    MESSAGE("environment cube: largest relative difference over " << skySamples << " texels: " << worstSky);

    uint32_t irradianceSize = 0;
    const std::vector<float> irradiance = rig.map(EnvironmentMap::Irradiance, 0, &irradianceSize);
    REQUIRE(irradianceSize == 32);
    double worstIrradiance = 0.0;
    int irradianceSamples = 0;
    for (uint32_t face = 0; face < 6; ++face) {
        for (const auto &texel : {std::pair<uint32_t, uint32_t>{16, 16}, {5, 9}, {27, 20}}) {
            const vec3 n = texelDirection(face, texel.first, texel.second, irradianceSize);
            const vec3 expected = referenceIrradiance(n, DEFAULT_SUN);
            const float *actual = &irradiance[((static_cast<size_t>(face) * irradianceSize + texel.second) * irradianceSize + texel.first) * 4];
            for (int c = 0; c < 3; ++c) {
                const double difference = std::abs(actual[c] - expected[c]) / expected[c];
                worstIrradiance = std::max(worstIrradiance, difference);
                CHECK_MESSAGE(difference < 0.03, "irradiance face " << face << " texel (" << texel.first << ", " << texel.second << ") channel " << c << ": GPU "
                                                                    << actual[c] << ", CPU " << expected[c]);
            }
            ++irradianceSamples;
        }
    }
    MESSAGE("irradiance: largest relative difference over " << irradianceSamples << " texels: " << worstIrradiance);

    // the prefiltered mip 0 is the sky itself (roughness 0)
    uint32_t specularSize = 0;
    const std::vector<float> specular = rig.map(EnvironmentMap::Specular, 0, &specularSize);
    REQUIRE(specularSize == 128);
    for (uint32_t face = 0; face < 6; ++face) {
        const uint32_t x = 31;
        const uint32_t y = 77;
        const vec3 expected = skyRadiance(texelDirection(face, x, y, specularSize), DEFAULT_SUN);
        const float *actual = &specular[((static_cast<size_t>(face) * specularSize + y) * specularSize + x) * 4];
        for (int c = 0; c < 3; ++c) {
            CHECK_MESSAGE(std::abs(actual[c] - expected[c]) / std::max(expected[c], 0.05) < 0.02, "specular mip 0 face " << face << " channel " << c);
        }
    }
}

TEST_CASE("Environment: the sky behind the meshes shows the sky along each pixel's ray (all six cube faces)") {
    CleanRun clean;
    constexpr uint32_t WIDTH = 96;
    constexpr uint32_t HEIGHT = 64;
    Rig rig(WIDTH, HEIGHT);
    std::string error;
    const MeshHandle mesh = rig.renderer->createMesh(makeUvSphere(0.5f, 16, 8), "background_sphere", &error);
    REQUIRE_MESSAGE(!mesh.isNull(), error);
    MeshDraw draw;
    draw.mesh = mesh;
    draw.model[12] = 500.0f;
    int total = 0;
    const glm::vec3 directions[] = {{1, 0.7f, 0}, {-1, 0.7f, 0}, {0, 0.7f, 1}, {0, 0.7f, -1}, {1, -0.8f, 0.2f}, {-0.3f, -0.8f, -1}, {0.2f, 1, 0.1f}, {0.1f, -1, 0.3f}};
    for (const glm::vec3 &direction : directions) {
        const SkyShot shot = makeShot(direction, 40.0f, static_cast<float>(WIDTH) / HEIGHT);
        RenderView view;
        std::copy(&shot.viewProjection[0][0], &shot.viewProjection[0][0] + 16, view.list.camera.viewProjection);
        view.list.draws = std::span<const MeshDraw>(&draw, 1);
        view.environment.mode = EnvironmentMode::Sky;
        rig.renderer->renderFrame(view, true);
        const std::vector<float> hdr = rig.hdr();
        int compared = 0;
        for (const uint32_t py : {8u, 24u, 40u, 56u}) {
            for (const uint32_t px : {10u, 30u, 48u, 70u, 88u}) {
                const vec3 d = pixelDirection(shot.viewProjection, vec3(0.0), px, py, WIDTH, HEIGHT);
                if (std::abs(d.y) < 0.12 || glm::dot(d, DEFAULT_SUN) > 0.85) {
                    continue; // the horizon has a kink and the sun lobe is narrow: bilinear sampling of the cube is not exact there
                }
                const vec3 expected = skyRadiance(d, DEFAULT_SUN);
                const float *actual = &hdr[(static_cast<size_t>(py) * WIDTH + px) * 4];
                for (int c = 0; c < 3; ++c) {
                    CHECK_MESSAGE(std::abs(actual[c] - expected[c]) / expected[c] < 0.02, "looking along (" << direction.x << ", " << direction.y << ", " << direction.z << ") pixel ("
                                                                                       << px << ", " << py << ") channel " << c << ": GPU " << actual[c] << ", CPU " << expected[c]);
                }
                ++compared;
            }
        }
        CHECK_MESSAGE(compared >= 6, "looking along (" << direction.x << ", " << direction.y << ", " << direction.z << ") compared only " << compared << " pixels");
        total += compared;
    }
    MESSAGE("compared " << total << " pixels");
}

TEST_CASE("Environment: an equirectangular HDRI is mapped with +Y up, the middle column along +X and columns growing towards +Z") {
    CleanRun clean;
    constexpr uint32_t WIDTH = 96;
    constexpr uint32_t HEIGHT = 64;
    Rig rig(WIDTH, HEIGHT);
    std::string error;
    const MeshHandle mesh = rig.renderer->createMesh(makeUvSphere(0.5f, 16, 8), "hdri_sphere", &error);
    REQUIRE_MESSAGE(!mesh.isNull(), error);
    MeshDraw draw;
    draw.mesh = mesh;
    draw.model[12] = 500.0f;
    // red grows with the column, green with the row, blue is constant: every direction has a known colour
    auto image = std::make_shared<HdrImage>();
    image->width = 128;
    image->height = 64;
    image->rgb.resize(128 * 64 * 3);
    for (uint32_t y = 0; y < image->height; ++y) {
        for (uint32_t x = 0; x < image->width; ++x) {
            float *texel = &image->rgb[(static_cast<size_t>(y) * image->width + x) * 3];
            texel[0] = (x + 0.5f) / image->width;
            texel[1] = (y + 0.5f) / image->height;
            texel[2] = 0.25f;
        }
    }
    int compared = 0;
    const glm::vec3 directions[] = {{1, 0.4f, 0.2f}, {0.2f, 0.4f, 1}, {-1, -0.3f, 0.3f}, {0.3f, -0.5f, -1}};
    for (const glm::vec3 &direction : directions) {
        const SkyShot shot = makeShot(direction, 30.0f, static_cast<float>(WIDTH) / HEIGHT);
        RenderView view;
        std::copy(&shot.viewProjection[0][0], &shot.viewProjection[0][0] + 16, view.list.camera.viewProjection);
        view.list.draws = std::span<const MeshDraw>(&draw, 1);
        view.environment.mode = EnvironmentMode::Hdri;
        view.environment.hdri = image;
        rig.renderer->renderFrame(view, true);
        const std::vector<float> hdr = rig.hdr();
        for (const uint32_t py : {16u, 32u, 48u}) {
            for (const uint32_t px : {20u, 48u, 76u}) {
                const vec3 d = pixelDirection(shot.viewProjection, vec3(0.0), px, py, WIDTH, HEIGHT);
                const double u = std::atan2(d.z, d.x) / (2.0 * PI) + 0.5;
                const double v = std::acos(std::clamp(d.y, -1.0, 1.0)) / PI;
                if (u < 0.08 || u > 0.92 || v < 0.1 || v > 0.9) {
                    continue; // the seam and the poles
                }
                const float *actual = &hdr[(static_cast<size_t>(py) * WIDTH + px) * 4];
                CHECK_MESSAGE(std::abs(actual[0] - u) < 0.02, "red (u) at pixel (" << px << ", " << py << "): GPU " << actual[0] << ", expected " << u);
                CHECK_MESSAGE(std::abs(actual[1] - v) < 0.02, "green (v) at pixel (" << px << ", " << py << "): GPU " << actual[1] << ", expected " << v);
                CHECK_MESSAGE(std::abs(actual[2] - 0.25) < 0.01, "blue at pixel (" << px << ", " << py << "): GPU " << actual[2]);
                ++compared;
            }
        }
    }
    CHECK(compared >= 20);
    CHECK(rig.stats()["render.ibl.recomputes"].get<int64_t>() == 1);
}

TEST_CASE("Environment: the maps are recomputed only when the sky, the colour or the HDRI changes") {
    CleanRun clean;
    Rig rig(64, 64);
    std::string error;
    const MeshHandle mesh = rig.renderer->createMesh(makeUvSphere(0.5f, 16, 8), "recompute_sphere", &error);
    REQUIRE_MESSAGE(!mesh.isNull(), error);
    MeshDraw draw;
    draw.mesh = mesh;
    draw.model[12] = 500.0f;
    RenderView view;
    view.list.draws = std::span<const MeshDraw>(&draw, 1);
    const auto recomputes = [&] { return rig.stats()["render.ibl.recomputes"].get<int64_t>(); };
    const auto frames = [&](int count) {
        for (int i = 0; i < count; ++i) {
            rig.renderer->renderFrame(view, false);
        }
    };

    CHECK(recomputes() == 0); // nothing is baked before a lit frame needs it
    frames(1);
    CHECK_MESSAGE(recomputes() == 1, "the first lit frame bakes the (black) maps even with the environment off, so the shader can always bind them");
    frames(3);
    CHECK(recomputes() == 1);
    view.environment.mode = EnvironmentMode::Sky;
    frames(3);
    CHECK_MESSAGE(recomputes() == 2, "switching to the sky");
    view.environment.intensity = 2.0f;
    view.environment.showBackground = false;
    frames(2);
    CHECK_MESSAGE(recomputes() == 2, "intensity and the background flag are not baked");
    view.environment.sunDirection[0] = -0.5f;
    frames(2);
    CHECK_MESSAGE(recomputes() == 3, "a different sun");
    for (float &component : view.environment.sunDirection) {
        component *= 10.0f; // the same direction, just longer: normalised before it is compared
    }
    frames(1);
    CHECK(recomputes() == 3);
    view.environment.mode = EnvironmentMode::Color;
    frames(2);
    CHECK_MESSAGE(recomputes() == 4, "a uniform colour");
    view.environment.sunDirection[1] = -1.0f; // not used by a colour
    frames(1);
    CHECK(recomputes() == 4);
    view.environment.mode = EnvironmentMode::Sky;
    frames(1);
    CHECK_MESSAGE(recomputes() == 5, "back to the sky");
    const nlohmann::json counters = rig.stats();
    CHECK(counters["render.ibl.active"].get<int64_t>() == 1);
    CHECK(counters["render.ibl.bytes"].get<int64_t>() > 1000000);
}
